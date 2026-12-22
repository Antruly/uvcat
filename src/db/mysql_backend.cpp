/**
 * MySQL 后端 —— 基于 libuvcpp 的 uvcpp_db_client。
 *
 * 注意：libuvcpp 的 DB 客户端是**同步**的（libmysqlclient 本身是阻塞 API）。
 * 本类保持同步语义；Web 层负责通过 uvcpp_work 把它挪到工作线程，
 * 绝不能在事件循环线程上直接调用 query()。
 */
#include "uvcat/db/session.h"
#include "uvcat/db/sql_split.h"
#include "uvcat/compat.h"
#include "column_meta.h"

#include <cstdlib>

#include <uvcpp/uvcpp_config.h>

#if UVCPP_DB_ENABLE
#include <db/uvcpp_db.h>
#include <db/uvcpp_db_table.h>
#include <db/uvcpp_db_params.h>
#include <db/uvcpp_db_value.h>
#include <db/uvcpp_db_stream.h>
#include <db/uvcpp_db_status.h>
#endif

#include <cctype>
#include <chrono>
#include <cstdio>

namespace uvcat {

#if UVCPP_DB_ENABLE

namespace {

bool is_ok_status(const uvcpp::uvcpp_db_status& st) {
  return st == uvcpp::uvcpp_db_status::OK;
}

/// 判断是否为会返回结果集的语句（SELECT / SHOW / DESC / EXPLAIN / WITH / TABLE）
/// 其余（INSERT/UPDATE/DELETE/DDL）走 execute 才能拿到准确的影响行数。
bool is_result_statement(const std::string& sql) {
  // 统一的「跳过空白与注释再取首个词」：之前只有 MySQL 跳注释，其余后端把
  // `/* x */ SELECT` 当 DML。见 sql_split.h。
  const std::string kw = first_sql_keyword(sql);
  return kw == "SELECT" || kw == "SHOW" || kw == "DESC" || kw == "DESCRIBE" ||
         kw == "EXPLAIN" || kw == "WITH" || kw == "TABLE" || kw == "VALUES" ||
         kw == "CALL";
}

void fill_from_table(const uvcpp::uvcpp_db_table& table, ResultSet& rs) {
  rs.ok = true;
  db_column::fill_columns(table, rs);
  rs.rows.reserve(table.row_count());
  for (const auto& row : table.rows()) {
    std::vector<std::string> out;
    out.reserve(row.cells().size());
    for (const auto& cell : row.cells()) {
      // NULL 用 \N 标记，与空串区分
      // NULL 与空串必须可区分
      out.push_back(cell.is_null() ? std::string("\\N") : cell.to_text());
    }
    rs.rows.push_back(std::move(out));
  }
  const int64_t ar = table.affected_rows();
  rs.affected_rows = ar > 0 ? static_cast<uint64_t>(ar) : 0;
}

}  // namespace

class MysqlSession final : public DbSession {
 public:
  bool open(const ConnectionSpec& spec) override {
    db_name_ = spec.database;
    cancel_spec_ = spec;
    if (spec.kind != DbKind::MySQL && spec.kind != DbKind::MariaDB) {
      error_ = "MysqlSession handles mysql/mariadb";
      return false;
    }
    // 未显式指定 SSL 模式（或选择 prefer）时自动适配：
    // 先尝试不加密连接；若服务器拒绝/握手失败，再回退到强制 TLS 但不校验证书。
    // 仅在未提供 CA/证书/私钥时启用，避免忽略用户明确提供的证书配置。
    // MariaDB Connector/C 3.4 在启用 DEFAULT_SSL_VERIFY_SERVER_CERT 的构建
    // （Windows 发布包使用该构建）中，认证握手阶段只要 tls_allow_invalid_server_cert
    // 为 0 就会把 use_ssl 强制置 1，导致 sslmode=disable（option 38=0）
    // 仍然发起 TLS 并在不支持 TLS 的服务器上报
    // “SSL is required, but the server does not support it”。
    // 设置该标准环境变量让库默认允许无效证书（关闭默认 verify-peer）；
    // 显式 verify-ca/verify-identity 时 libuvcpp 会调用 option 21=1 重新开启校验。
#if defined(_WIN32)
    _putenv_s("MARIADB_TLS_DISABLE_PEER_VERIFICATION", "1");
#else
    setenv("MARIADB_TLS_DISABLE_PEER_VERIFICATION", "1", 1);
#endif
    std::string mode = spec.ssl_mode;
    for (char& c : mode)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool adaptive =
        (mode.empty() || mode == "prefer" || mode == "preferred") &&
        spec.ssl_ca.empty() && spec.ssl_cert.empty() && spec.ssl_key.empty();
    if (adaptive) {
      ConnectionSpec plain = spec;
      plain.ssl_mode = "disable";
      auto st = client_.open(plain.to_dsn());
      if (!is_ok_status(st)) {
        const std::string first_err = client_.last_error();
        std::string low = first_err;
        for (char& c : low)
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        // 只有服务器明确要求 TLS/SSL（如 require_secure_transport=ON、
        // insecure transport prohibited）时才回退到 TLS；普通认证失败/
        // 连接超时直接返回原错误，避免把服务器不支持 SSL 误判并再次尝试。
        const bool need_tls =
            low.find("ssl") != std::string::npos ||
            low.find("tls") != std::string::npos ||
            low.find("secure") != std::string::npos ||
            low.find("encrypt") != std::string::npos ||
            low.find("3159") != std::string::npos;
        if (!need_tls) {
          error_ = first_err.empty() ? "open failed" : first_err;
          client_.close();
          return false;
        }
        client_.close();
        ConnectionSpec tls = spec;
        tls.ssl_mode = "require";
        st = client_.open(tls.to_dsn());
        if (!is_ok_status(st)) {
          error_ = client_.last_error().empty() ? first_err : client_.last_error();
          client_.close();
          return false;
        }
        cancel_spec_.ssl_mode = "require";
      } else {
        cancel_spec_.ssl_mode = "disable";
      }
    } else {
      const std::string dsn = spec.to_dsn();
      auto st = client_.open(dsn);
      if (!is_ok_status(st)) {
        error_ = client_.last_error().empty() ? "open failed" : client_.last_error();
        client_.close();
        return false;
      }
    }
    open_ = true;
    error_.clear();

    // 缓存服务器侧会话 id（用于取消查询）。必须在执行长查询前取。
    {
      uvcpp::uvcpp_db_table t;
      if (is_ok_status(client_.query("SELECT CONNECTION_ID()", &t)) && t.row_count()) {
        try { session_id_ = std::stoull(t.rows()[0][0].to_text()); } catch (...) {}
      }
    }

    // libuvcpp 的 DSN 不支持 charset 参数，显式设置连接字符集。
    // 不设置时 MySQL 用 latin1，中文读出来是 mojibake。
    charset_ = spec.charset;
    if (!spec.charset.empty()) {
      uvcpp::uvcpp_db_table ignored;
      auto cs = client_.query("SET NAMES " + spec.charset, &ignored);
      if (!is_ok_status(cs)) {
        error_ = "SET NAMES failed: " + client_.last_error();
        client_.close();
        open_ = false;
        return false;
      }
    }
    return true;
  }

  void close() override {
    if (open_) {
      std::string tx_err;
      if (tx_.rollback_if_open([this](TxOp op, std::string* err) {
            return exec_tx(op, err);
          }, &tx_err)) {
        std::fprintf(stderr,
                     "uvcat: session closed with an open transaction, "
                     "rolled back (connection %s)\n",
                     backend().c_str());
      }
      client_.close();
      open_ = false;
      tx_.reset();
    }
  }

  bool is_open() const override { return open_; }

  bool ping() override {
    if (!open_) return false;
    return is_ok_status(client_.ping());
  }

  ResultSet query(const std::string& sql) override {
    ResultSet rs;
    if (!open_) {
      rs.error = "not connected";
      return rs;
    }
    // CLIENT_MULTI_STATEMENTS 下一条语句可能产生多个结果集；
    // 上一轮若没读完，后续查询会报 "Commands out of sync"。
    drain_pending();

    std::string tx_err;
    if (!tx_.prepare_statement(sql, [this](TxOp op, std::string* err) {
          return exec_tx(op, err);
        }, &tx_err)) {
      rs.error = tx_err;
      return rs;
    }

    const auto t0 = std::chrono::steady_clock::now();

    if (is_result_statement(sql)) {
      uvcpp::uvcpp_db_table table;
      auto st = client_.query(sql, &table);
      if (!is_ok_status(st)) {
        rs.error = client_.last_error().empty() ? "query failed" : client_.last_error();
      } else {
        fill_from_table(table, rs);
      }
    } else {
      int64_t affected = 0;
      auto st = client_.execute(sql, &affected);
      if (!is_ok_status(st)) {
        rs.error = client_.last_error().empty() ? "execute failed" : client_.last_error();
      } else {
        rs.ok = true;
        rs.affected_rows = affected > 0 ? static_cast<uint64_t>(affected) : 0;
      }
    }
    rs.elapsed_ms = elapsed_ms(t0);
    tx_.after_statement(sql, rs.ok);
    if (rs.ok) note_use_statement(sql);
    return rs;
  }

  ResultSet query(const std::string& sql,
                  const std::vector<std::string>& params) override {
    ResultSet rs;
    if (!open_) {
      rs.error = "not connected";
      return rs;
    }
    drain_pending();
    std::string tx_err;
    if (!tx_.prepare_statement(sql, [this](TxOp op, std::string* err) {
          return exec_tx(op, err);
        }, &tx_err)) {
      rs.error = tx_err;
      return rs;
    }
    const auto t0 = std::chrono::steady_clock::now();

    // 全部按文本参数绑定：libuvcpp 的 uvcpp_db_params 接受
    // uvcpp_db_value，这里把外部字符串原样传入，由驱动按预处理语句
    // 传输，不做任何字符串拼接 —— 这是防注入的关键。
    uvcpp::uvcpp_db_params p;
    for (const auto& v : params) p.add(uvcpp::uvcpp_db_value(v));

    if (is_result_statement(sql)) {
      uvcpp::uvcpp_db_table table;
      auto st = client_.query(sql, p, &table);
      if (!is_ok_status(st)) {
        rs.error = client_.last_error().empty() ? "query failed" : client_.last_error();
      } else {
        fill_from_table(table, rs);
      }
    } else {
      int64_t affected = 0;
      auto st = client_.execute(sql, p, &affected);
      if (!is_ok_status(st)) {
        rs.error = client_.last_error().empty() ? "execute failed" : client_.last_error();
      } else {
        rs.ok = true;
        rs.affected_rows = affected > 0 ? static_cast<uint64_t>(affected) : 0;
      }
    }
    rs.elapsed_ms = elapsed_ms(t0);
    tx_.after_statement(sql, rs.ok);
    if (rs.ok) note_use_statement(sql);
    return rs;
  }

  TxStatus begin(std::string* err) override {
    if (!open_) { if (err) *err = "not connected"; return TxStatus::Failed; }
    return tx_.begin([this](TxOp op, std::string* e) { return exec_tx(op, e); },
                     err);
  }
  bool supports_stream_query() const override { return true; }
  StreamQueryResult query_stream(
      const std::string& sql, const std::vector<std::string>& params,
      const StreamRowCallback& on_row) override {
    StreamQueryResult out;
    if (!open_) { out.error = "not connected"; return out; }
    drain_pending();
    std::string tx_err;
    if (!tx_.prepare_statement(sql, [this](TxOp op, std::string* e) {
          return exec_tx(op, e);
        }, &tx_err)) {
      out.error = tx_err;
      return out;
    }
    auto t0 = std::chrono::steady_clock::now();
    uvcpp::uvcpp_db_params p;
    for (const auto& v : params) p.add(uvcpp::uvcpp_db_value(v));
    std::vector<ColumnMeta> cols;
    bool have_cols = false;
    uint64_t count = 0;
    auto st = client_.query_stream(
        sql, p,
        [&](const std::vector<std::string>& names,
            const uvcpp::uvcpp_db_row& row) {
          if (!have_cols) {
            db_column::fill_columns_from_row(names, row, &cols);
            have_cols = true;
          }
          std::vector<std::string> cells;
          cells.reserve(row.cells().size());
          for (const auto& cell : row.cells()) {
            cells.push_back(cell.is_null() ? std::string("\\N") : cell.to_text());
          }
          ++count;
          if (!on_row(cols, cells)) {
            out.stopped = true;
            return false;
          }
          return true;
        });
    out.elapsed_ms = elapsed_ms(t0);
    out.row_count = count;
    out.columns = std::move(cols);
    if (!is_ok_status(st)) {
      out.error = client_.last_error().empty() ? "query_stream failed"
                                                : client_.last_error();
      tx_.after_statement(sql, false);
      return out;
    }
    out.ok = true;
    tx_.after_statement(sql, true);
    return out;
  }
  TxStatus commit(std::string* err) override {
    if (!open_) { if (err) *err = "not connected"; return TxStatus::Failed; }
    return tx_.commit([this](TxOp op, std::string* e) { return exec_tx(op, e); },
                      err);
  }
  TxStatus rollback(std::string* err) override {
    if (!open_) { if (err) *err = "not connected"; return TxStatus::Failed; }
    return tx_.rollback([this](TxOp op, std::string* e) { return exec_tx(op, e); },
                        err);
  }
  TxStatus set_autocommit(bool enabled, std::string* err) override {
    if (!open_) { if (err) *err = "not connected"; return TxStatus::Failed; }
    return tx_.set_autocommit(enabled,
                              [this](TxOp op, std::string* e) {
                                return exec_tx(op, e);
                              }, err);
  }
  TxState tx_state() const override {
    TxState st;
    st.supported = true;
    st.in_transaction = tx_.in_transaction();
    st.autocommit = tx_.autocommit();
    st.since_ms = tx_.transaction_since_ms();
    return st;
  }

  uint64_t server_session_id() override { return session_id_; }

  bool supports_cancel() const override { return true; }

  /// 用独立连接执行 `KILL QUERY <CONNECTION_ID()>`。取消只中断当前语句，
  /// 本连接（`client_`）不动，随后的查询照常可用。
  bool cancel_running_query(std::string* err,
                            std::string* sql_used = nullptr) override {
    const std::string sql = "KILL QUERY " + std::to_string(session_id_);
    if (sql_used) *sql_used = sql;
    if (session_id_ == 0) {
      if (err) *err = "会话没有服务器侧 id";
      return false;
    }
    uvcpp::uvcpp_db_client canceler;
    ConnectionSpec cs = cancel_spec_;
    const std::string dsn = cs.to_dsn();
    auto st = canceler.open(dsn);
    if (!is_ok_status(st)) {
      if (err) *err = canceler.last_error().empty() ? "取消连接建立失败"
                                                    : canceler.last_error();
      return false;
    }
    auto rst = canceler.execute(sql, nullptr);
    if (!is_ok_status(rst)) {
      if (err) *err = canceler.last_error().empty() ? "KILL QUERY 失败"
                                                    : canceler.last_error();
      canceler.close();
      return false;
    }
    canceler.close();
    return true;
  }

  bool insert_and_get_id(const std::string& sql,
                         const std::vector<std::string>& params,
                         std::string* id, std::string* err) override {
    if (!open_) { *err = "not connected"; return false; }
    drain_pending();
    // 与 query() 一致：autocommit=false 时必须把这行并入会话事务，
    // 否则 /api/edit/insert_row 会绕过事务边界直接提交。
    if (!tx_.prepare_statement(sql, [this](TxOp op, std::string* e) {
          return exec_tx(op, e);
        }, err)) {
      return false;
    }
    uvcpp::uvcpp_db_params p;
    for (const auto& v : params) p.add(uvcpp::uvcpp_db_value(v));
    uvcpp::uvcpp_db_value new_id;
    auto st = client_.insert(sql, p, &new_id);
    if (!is_ok_status(st)) {
      *err = client_.last_error().empty() ? "insert failed" : client_.last_error();
      tx_.after_statement(sql, false);
      return false;
    }
    tx_.after_statement(sql, true);
    // 驱动拿不到时给 NULL 值 —— 统一成空串，让调用方返回 null 而不是 0
    id->clear();
    if (!new_id.is_null()) *id = new_id.to_text();
    return true;
  }

  /// 批量写入（导入用）：走 libuvcpp 的 `execute_batch`，同一条 SQL 只
  /// prepare 一次，逐行换绑定值。NULL 经 `add_null()` 绑定，与空串可区分。
  ///
  /// `atomic=true` 且会话当前不在事务里时，由 libuvcpp 把整批包成一个事务；
  /// 导入路径自己管事务时传 `false`（libuvcpp 不允许嵌套事务）。
  BatchWriteResult execute_batch(
      const std::string& sql,
      const std::vector<std::vector<BatchValue>>& rows,
      bool atomic) override {
    BatchWriteResult out;
    if (rows.empty()) { out.ok = true; return out; }
    if (!open_) { out.error = "not connected"; return out; }
    drain_pending();

    std::vector<uvcpp::uvcpp_db_params> batch;
    batch.reserve(rows.size());
    for (const auto& row : rows) {
      uvcpp::uvcpp_db_params p;
      for (const auto& v : row) {
        if (v.is_null) p.add_null();
        else p.add(uvcpp::uvcpp_db_value(v.text));
      }
      batch.push_back(std::move(p));
    }

    uvcpp::uvcpp_db_batch_options opts;
    opts.atomic = atomic;
    int64_t affected = 0;
    auto st = client_.execute_batch(sql, batch, &affected, opts);
    if (!is_ok_status(st)) {
      out.error = client_.last_error().empty() ? "execute_batch failed"
                                               : client_.last_error();
      const std::string& e = out.error;
      if (e.size() > 6 && e.compare(0, 5, "[row ") == 0) {
        try { out.failed_index = std::stoull(e.substr(5)); } catch (...) {}
      }
      return out;
    }
    out.ok = true;
    out.affected = affected > 0 ? static_cast<uint64_t>(affected) : 0;
    return out;
  }

  const std::string& last_error() const override { return error_; }
  std::string database_name() const override { return db_name_; }
  bool use_database(const std::string& db, std::string* err) override {
    if (!open_) { if (err) *err = "not connected"; return false; }
    if (db.empty()) { if (err) *err = "数据库名不能为空"; return false; }
    if (db == db_name_) return true;
    std::string q = "USE `";
    for (char c : db) { if (c == '`') q += "``"; else q += c; }
    q += "`";
    ResultSet rs = query(q);
    if (!rs.ok) {
      if (err) *err = rs.error.empty() ? "切换默认数据库失败" : rs.error;
      return false;
    }
    db_name_ = db;
    return true;
  }
  std::string backend() const override { return "mysql"; }

  DbCapability capabilities() const override {
    return DbCapability::Sql | DbCapability::Schemas | DbCapability::Tables |
           DbCapability::Columns | DbCapability::Indexes |
           DbCapability::ForeignKeys | DbCapability::Triggers |
           DbCapability::Views | DbCapability::Routines |
           DbCapability::Ddl | DbCapability::Transactions |
           DbCapability::Cancellable | DbCapability::Tablespaces |
           DbCapability::Partitions;
  }

 private:
  /// 用户手写 `USE db` 成功后同步 db_name_，避免后续模块页仍按旧默认库取元数据。
  void note_use_statement(const std::string& sql) {
    size_t i = 0;
    while (i < sql.size() && std::isspace(static_cast<unsigned char>(sql[i]))) ++i;
    if (i + 3 > sql.size()) return;
    std::string kw = sql.substr(i, 3);
    for (char& c : kw) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (kw != "use") return;
    i += 3;
    if (i >= sql.size() || !std::isspace(static_cast<unsigned char>(sql[i]))) return;
    while (i < sql.size() && std::isspace(static_cast<unsigned char>(sql[i]))) ++i;
    std::string name;
    if (i < sql.size() && sql[i] == '`') {
      ++i;
      while (i < sql.size()) {
        if (sql[i] == '`') {
          if (i + 1 < sql.size() && sql[i + 1] == '`') { name += '`'; i += 2; continue; }
          break;
        }
        name += sql[i++];
      }
    } else {
      while (i < sql.size() && !std::isspace(static_cast<unsigned char>(sql[i])) && sql[i] != ';') name += sql[i++];
    }
    if (!name.empty()) db_name_ = name;
  }
  /// 事务三件套。走 `execute` 而不是 `query`：BEGIN/COMMIT/ROLLBACK 不产生
  /// 结果集，`query` 会按结果语句处理并拿到空表。
  bool exec_tx(TxOp op, std::string* err) {
    const char* sql = op == TxOp::Begin   ? "START TRANSACTION"
                    : op == TxOp::Commit  ? "COMMIT"
                                          : "ROLLBACK";
    int64_t affected = 0;
    auto st = client_.execute(sql, &affected);
    if (!is_ok_status(st)) {
      if (err)
        *err = client_.last_error().empty() ? std::string(sql) + " failed"
                                           : client_.last_error();
      return false;
    }
    return true;
  }

  /// 丢弃上一个多语句查询遗留的结果集。
  ///
  /// libuvcpp 的 uvcpp_db_client 不暴露 mysql_next_result()，也从未配置
  /// CLIENT_MULTI_STATEMENTS；但 MariaDB/MySQL 客户端库在某些情况下仍会
  /// 留下未读结果。这里用一个极轻量的探测查询判断连接状态：
  /// 若连接处于 "commands out of sync"，ping() 会失败，我们就重连一次。
  void drain_pending() {
    if (!is_ok_status(client_.ping())) {
      // 连接已处于不可用状态（服务重启/网络断开/残留结果）：尝试重连。
      // 重连后旧连接上的事务已不存在，状态机必须先归零，否则 `status`
      // 会报告一个实际并不存在的事务。
      tx_.reset();
      client_.reconnect();
      // 重连后会话回到 DSN 的默认库/默认字符集：恢复连接级状态，
      // 否则用户通过 USE 选择的库会悄悄变回默认库，`db_name_` 也与
      // 真实会话不一致（ScopedSchema 会误以为已在目标库而跳过 USE）。
      if (!charset_.empty()) {
        uvcpp::uvcpp_db_table ignored;
        auto cs = client_.query("SET NAMES " + charset_, &ignored);
        (void)cs;
      }
      if (!db_name_.empty()) {
        std::string q = "USE `";
        for (char c : db_name_) {
          if (c == '`') q += "``";
          else q += c;
        }
        q += "`";
        uvcpp::uvcpp_db_table ignored;
        if (!is_ok_status(client_.query(q, &ignored))) db_name_.clear();
      }
      // 新连接的服务器会话 id 会变化，取消查询要用新的 id。
      uvcpp::uvcpp_db_table t;
      if (is_ok_status(client_.query("SELECT CONNECTION_ID()", &t)) &&
          t.row_count()) {
        try { session_id_ = std::stoull(t.rows()[0][0].to_text()); } catch (...) {}
      }
    }
  }
  static uint64_t elapsed_ms(std::chrono::steady_clock::time_point t0) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
  }

  uvcpp::uvcpp_db_client client_;
  TxControl tx_;
  bool open_ = false;
  uint64_t session_id_ = 0;
  ConnectionSpec cancel_spec_;  ///< 取消时用独立连接，需要原连接参数
  std::string db_name_;
  std::string charset_;
  std::string error_;
};

#endif  // UVCPP_DB_ENABLE

bool backend_available(DbKind kind) {
#if UVCPP_DB_ENABLE
  if (kind == DbKind::PostgreSQL) return make_pg_session() != nullptr;
  if (kind == DbKind::SQLite)     return make_sqlite_session() != nullptr;
  if (kind == DbKind::Redis)      return make_redis_session() != nullptr;
  if (kind == DbKind::SQLServer || kind == DbKind::Oracle)
    return make_odbc_session() != nullptr;
  if (kind == DbKind::MongoDB)    return make_mongo_session() != nullptr;
  return kind == DbKind::MySQL || kind == DbKind::MariaDB;
#else
  (void)kind;
  return false;
#endif
}

std::unique_ptr<DbSession> make_session(DbKind kind) {
  switch (kind) {
#if UVCPP_DB_ENABLE
    case DbKind::MySQL:
    case DbKind::MariaDB:
      return uvcat::make_unique<MysqlSession>();
    case DbKind::PostgreSQL:
      return make_pg_session();
    case DbKind::SQLite:
      return make_sqlite_session();
    case DbKind::Redis:
      return make_redis_session();
    case DbKind::SQLServer:
    case DbKind::Oracle:
      return make_odbc_session();
    case DbKind::MongoDB:
      return make_mongo_session();
#else
    case DbKind::MySQL:
      return nullptr;
#endif
    default:
      return nullptr;   // 后续阶段实现
  }
}

}  // namespace uvcat
