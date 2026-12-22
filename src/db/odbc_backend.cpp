/**
 * ODBC 后端 —— SQL Server 与 Oracle 共用（两者都通过 ODBC 驱动访问）。
 *
 * DSN 形状：odbc://user:pass@host:port/db?Driver=ODBC+Driver+18+for+SQL+Server
 * Oracle 的 DSN 由 driver 名字决定（如 "Oracle 19c ODBC driver"）。
 *
 * 注意：需要系统安装对应 ODBC 驱动，否则 open() 会报驱动找不到。
 */
#include "uvcat/db/session.h"
#include "uvcat/db/sql_split.h"
#include "uvcat/compat.h"
#include "column_meta.h"

#include <uvcpp/uvcpp_config.h>
#if UVCPP_DB_ODBC_ENABLE
#include <db/uvcpp_db.h>
#include <db/uvcpp_db_table.h>
#include <db/uvcpp_db_params.h>
#include <db/uvcpp_db_value.h>
#include <db/uvcpp_db_stream.h>
#include <db/uvcpp_db_status.h>
#endif

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace uvcat {

#if UVCPP_DB_ODBC_ENABLE

namespace {

bool ok(const uvcpp::uvcpp_db_status& s) { return s == uvcpp::uvcpp_db_status::OK; }

bool is_result(const std::string& sql, DbKind kind) {
  // 跳过空白与注释再取首个词（见 sql_split.h）。
  const std::string kw = first_sql_keyword(sql);
  if (kw == "SELECT" || kw == "WITH" || kw == "SHOW" ||
      kw == "DESC" || kw == "DESCRIBE") return true;
  // EXEC/EXECUTE 一般会产生结果集（存储过程里的 SELECT）。但 SQL Server 的
  // EXEC sp_rename 这类过程没有结果集，FreeTDS 下走 SQLFetch 会报
  // "Invalid cursor state"（24000），所以这类语句必须走 execute()。
  if (kw == "EXEC" || kw == "EXECUTE") return kind != DbKind::SQLServer;
  return false;
}

void fill(const uvcpp::uvcpp_db_table& t, ResultSet& rs, DbKind kind) {
  rs.ok = true;
  db_column::fill_columns(t, rs);
  // Oracle 的 ODBC 驱动不上报 SQL_DESC_TYPE_NAME；定点数的规范名是 NUMBER。
  if (kind == DbKind::Oracle) db_column::fill_oracle_type_names(rs);
  for (const auto& row : t.rows()) {
    std::vector<std::string> o;
    for (const auto& cell : row.cells())
      o.push_back(cell.is_null() ? std::string("\\N") : cell.to_text());
    rs.rows.push_back(std::move(o));
  }
  rs.affected_rows = (uint64_t)t.affected_rows();
}

/// ODBC 驱动名：SQL Server 用 msodbcsql18，Oracle 用 Oracle 驱动
std::string driver_for(DbKind k) {
  if (k == DbKind::SQLServer) return "FreeTDS";
  if (k == DbKind::Oracle)    return "OracleODBC23";
  return "";
}

class OdbcSession final : public DbSession {
 public:
  bool open(const ConnectionSpec& spec) override {
    db_name_ = spec.database;
    if (spec.kind != DbKind::SQLServer && spec.kind != DbKind::Oracle) {
      error_ = "OdbcSession handles sqlserver/oracle"; return false;
    }
    kind_ = spec.kind;
    std::ostringstream url;
    if (kind_ == DbKind::Oracle) {
      // Oracle 驱动不认 "Server=tcp:host,port"（报 ORA-12162）；它只认 DBQ，
      // 值取 EZConnect 形式 "//host:port/service"。所以整条连接串都放进
      // '?' 之后的原文里 —— libuvcpp 对这段原样透传，而 URL 的 host/database
      // 部分会被它拼成 Server=/Database=，那对 Oracle 驱动是错的。
      const std::string host = spec.host.empty() ? "127.0.0.1" : spec.host;
      const std::string service = spec.database.empty() ? "ORCLPDB" : spec.database;
      url << "odbc://?Driver=" << driver_for(kind_)
          << ";DBQ=//" << host << ':' << spec.effective_port() << '/' << service;
      // Uid 总是给出：空也要给，否则 libuvcpp 会把缺账号解释成 Windows 集成
      // 认证并补一个 Trusted_Connection=yes（Oracle 驱动不认这个键）。
      url << ";Uid=" << spec.user;
      if (!spec.password.empty()) url << ";Pwd=" << spec.password;
      url << ';';
    } else {
      url << "odbc://";
      if (!spec.user.empty()) {
        url << spec.user;
        if (!spec.password.empty()) url << ':' << spec.password;
        url << '@';
      }
      url << (spec.host.empty() ? "127.0.0.1" : spec.host);
      if (spec.effective_port()) url << ':' << spec.effective_port();
      if (!spec.database.empty()) url << '/' << spec.database;
      // FreeTDS 只认自己的字段名。显式给 Server 阻止 libuvcpp 拼
      // "Server=tcp:host,port"（它检测到已有 Server 就不再拼）。
      url << "?Driver=FreeTDS"
          << ";Server=" << (spec.host.empty() ? "127.0.0.1" : spec.host)
          << ";Port=" << spec.effective_port()
          << ";TDS_Version=7.4";
    }

    // Oracle 客户端按 NLS_LANG 解释窄字符；本进程没有设置时补一个 UTF-8 默认值。
    // 不覆盖调用方已有的设置。
    if (kind_ == DbKind::Oracle && !std::getenv("NLS_LANG"))
      setenv("NLS_LANG", "AMERICAN_AMERICA.AL32UTF8", 0);

    auto st = client_.open(url.str());
    if (!ok(st)) { error_ = client_.last_error(); return false; }
    open_ = true;
    spec_ = spec;
    needs_reopen_.store(false);
    session_id_ = 0;
    cancel_target_.clear();
    can_cancel_ = false;
    detect_session_identity();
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
      session_id_ = 0;
      cancel_target_.clear();
      can_cancel_ = false;
      needs_reopen_.store(false);
    }
  }
  bool is_open() const override { return open_; }
  bool ping() override { return open_ && ok(client_.ping()); }

  ResultSet query(const std::string& sql) override {
    ResultSet rs;
    if (!ensure_ready()) { rs.error = error_.empty() ? "not connected" : error_; return rs; }
    std::string tx_err;
    if (!tx_.prepare_statement(sql, [this](TxOp op, std::string* e) {
          return exec_tx(op, e);
        }, &tx_err)) {
      rs.error = tx_err;
      return rs;
    }
    auto t0 = std::chrono::steady_clock::now();
    // ODBC 的 qmark 占位符是 "?"，与 MySQL 相同
    if (is_result(sql, kind_)) {
      uvcpp::uvcpp_db_table t;
      auto st = client_.query(sql, &t);
      if (!ok(st)) rs.error = client_.last_error(); else fill(t, rs, kind_);
    } else {
      int64_t n = 0;
      auto st = client_.execute(sql, &n);
      if (!ok(st)) {
        rs.error = client_.last_error();
        if (rs.error.empty())
          rs.error = "ODBC execute 失败（status=" +
                     std::to_string(static_cast<int>(st)) + "）";
      } else { rs.ok = true; rs.affected_rows = (uint64_t)n; }
    }
    rs.elapsed_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    tx_.after_statement(sql, rs.ok);
    return rs;
  }

  ResultSet query(const std::string& sql, const std::vector<std::string>& params) override {
    ResultSet rs;
    if (!ensure_ready()) { rs.error = error_.empty() ? "not connected" : error_; return rs; }
    std::string tx_err;
    if (!tx_.prepare_statement(sql, [this](TxOp op, std::string* e) {
          return exec_tx(op, e);
        }, &tx_err)) {
      rs.error = tx_err;
      return rs;
    }
    uvcpp::uvcpp_db_params p;
    for (const auto& v : params) p.add(uvcpp::uvcpp_db_value(v));
    auto t0 = std::chrono::steady_clock::now();
    if (is_result(sql, kind_)) {
      uvcpp::uvcpp_db_table t;
      auto st = client_.query(sql, p, &t);
      if (!ok(st)) rs.error = client_.last_error(); else fill(t, rs, kind_);
    } else {
      int64_t n = 0;
      auto st = client_.execute(sql, p, &n);
      if (!ok(st)) rs.error = client_.last_error();
      else { rs.ok = true; rs.affected_rows = (uint64_t)n; }
    }
    rs.elapsed_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    tx_.after_statement(sql, rs.ok);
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
    if (!ensure_ready()) {
      out.error = error_.empty() ? "not connected" : error_;
      return out;
    }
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
          for (const auto& cell : row.cells())
            cells.push_back(cell.is_null() ? std::string("\\N") : cell.to_text());
          ++count;
          if (!on_row(cols, cells)) { out.stopped = true; return false; }
          return true;
        });
    out.elapsed_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    out.row_count = count;
    out.columns = std::move(cols);
    if (!ok(st)) {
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


  /// 批量写入（导入用）：`execute_batch` 一条 SQL 只 prepare 一次。
  /// NULL 走 `add_null()`，与空串可区分。
  BatchWriteResult execute_batch(
      const std::string& sql,
      const std::vector<std::vector<BatchValue>>& rows,
      bool atomic) override {
    BatchWriteResult out;
    if (rows.empty()) { out.ok = true; return out; }
    if (!ensure_ready()) { out.error = error_.empty() ? "not connected" : error_; return out; }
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
    if (!ok(st)) {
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

  uint64_t server_session_id() override { return session_id_; }
  bool supports_cancel() const override { return can_cancel_; }

  bool cancel_query(uint64_t session_id, std::string* err) override {
    if (!open_) { if (err) *err = "not connected"; return false; }
    if (kind_ == DbKind::SQLServer) {
      if (session_id == 0) session_id = session_id_;
      if (session_id == 0) { if (err) *err = "SQL Server 会话 id 未知"; return false; }
      bool ok = run_on_new_connection("KILL " + std::to_string(session_id), err);
      // KILL 会结束整个 SQL Server 会话；标记下次使用前自动重连，
      // 保证超时/取消后同一连接对象仍可继续执行后续查询。
      if (ok) needs_reopen_.store(true);
      return ok;
    }
    if (kind_ == DbKind::Oracle) {
      if (cancel_target_.empty()) {
        if (err) *err = "Oracle 会话 SID/SERIAL# 未知，无法取消";
        return false;
      }
      return run_on_new_connection(
          "ALTER SYSTEM CANCEL SQL '" + cancel_target_ + "'", err);
    }
    if (err) *err = "该后端不支持取消查询";
    return false;
  }

  bool cancel_running_query(std::string* err,
                            std::string* sql_used = nullptr) override {
    if (!open_) { if (err) *err = "not connected"; return false; }
    if (!can_cancel_) {
      if (err) *err = (kind_ == DbKind::Oracle)
          ? "当前 Oracle 用户缺少 ALTER SYSTEM 权限，无法取消/超时中断查询"
          : "该连接不支持取消查询";
      return false;
    }
    std::string e;
    bool ok = cancel_query(session_id_, &e);
    if (sql_used) {
      if (kind_ == DbKind::SQLServer)
        *sql_used = "KILL " + std::to_string(session_id_);
      else
        *sql_used = "ALTER SYSTEM CANCEL SQL '" + cancel_target_ + "'";
    }
    if (!ok && err) *err = e;
    return ok;
  }

  bool insert_and_get_id(const std::string& sql,
                         const std::vector<std::string>& params,
                         std::string* id, std::string* err) override {
    if (!open_) { *err = "not connected"; return false; }
    if (!tx_.prepare_statement(sql, [this](TxOp op, std::string* e) {
          return exec_tx(op, e);
        }, err)) {
      return false;
    }
    // ODBC 的 insert() 与 execute() 等价：自增值由驱动另走一次查询。
    // Oracle 驱动报不出（返回 NULL 值），SQL Server 的 SCOPE_IDENTITY 能报；
    // 拿不到就留空，由上层回 null。
    uvcpp::uvcpp_db_params p;
    for (const auto& v : params) p.add(uvcpp::uvcpp_db_value(v));
    uvcpp::uvcpp_db_value new_id;
    auto st = client_.insert(sql, p, &new_id);
    if (!ok(st)) {
      *err = client_.last_error();
      if (err->empty())
        *err = "ODBC insert 失败（status=" +
               std::to_string(static_cast<int>(st)) + "）";
      tx_.after_statement(sql, false);
      return false;
    }
    tx_.after_statement(sql, true);
    id->clear();
    if (!new_id.is_null()) *id = new_id.to_text();
    return true;
  }
  std::string backend() const override {
    return kind_ == DbKind::Oracle ? "oracle" : "sqlserver";
  }
  DbCapability capabilities() const override {
    return DbCapability::Sql | DbCapability::Schemas | DbCapability::Tables |
           DbCapability::Columns | DbCapability::Indexes |
           DbCapability::ForeignKeys |
           DbCapability::Views | DbCapability::Transactions |
           DbCapability::Cancellable |
           DbCapability::Tablespaces | DbCapability::Partitions;
  }
 private:
  /// SQL Server 取消用 KILL 会结束服务器会话；在此处透明重连，保证连接仍可用。
  bool ensure_ready() {
    if (!open_) return false;
    if (!needs_reopen_.load()) return true;
    needs_reopen_.store(false);
    client_.close();
    tx_.reset();
    open_ = false;
    ConnectionSpec sp = spec_;
    return open(sp);
  }

  /// 查询本会话在服务器侧的标识（SQL Server @@SPID / Oracle SID+SERIAL#），
  /// 并判断是否具备取消权限（Oracle 需要 ALTER SYSTEM）。
  void detect_session_identity() {
    try {
      if (kind_ == DbKind::SQLServer) {
        ResultSet rs = query("SELECT @@SPID");
        if (rs.ok && !rs.rows.empty() && !rs.rows[0].empty()) {
          try {
            session_id_ = std::stoull(rs.rows[0][0]);
          } catch (...) { session_id_ = 0; }
        }
        can_cancel_ = (session_id_ != 0);
      } else if (kind_ == DbKind::Oracle) {
        ResultSet rs = query(
            "SELECT SYS_CONTEXT('USERENV','SID') FROM DUAL");
        std::string sid;
        if (rs.ok && !rs.rows.empty() && !rs.rows[0].empty())
          sid = rs.rows[0][0];
        if (!sid.empty() && sid != "\\N") {
          try { session_id_ = std::stoull(sid); } catch (...) { session_id_ = 0; }
          ResultSet sr = query(
              "SELECT serial# FROM v$session WHERE sid = " + sid);
          std::string serial;
          if (sr.ok && !sr.rows.empty() && !sr.rows[0].empty())
            serial = sr.rows[0][0];
          if (!serial.empty() && serial != "\\N")
            cancel_target_ = sid + ", " + serial;
        }
        ResultSet pr = query(
            "SELECT COUNT(*) FROM session_privs WHERE privilege = 'ALTER SYSTEM'");
        bool has_alter = false;
        if (pr.ok && !pr.rows.empty() && !pr.rows[0].empty()) {
          try { has_alter = std::stoll(pr.rows[0][0]) > 0; } catch (...) {}
        }
        can_cancel_ = has_alter && session_id_ != 0 && !cancel_target_.empty();
      }
    } catch (...) {
      session_id_ = 0;
      cancel_target_.clear();
      can_cancel_ = false;
    }
  }

  /// 开一条独立连接执行取消语句（KILL / ALTER SYSTEM CANCEL SQL）。
  bool run_on_new_connection(const std::string& sql, std::string* err) {
    auto tmp = uvcat::make_unique<OdbcSession>();
    if (!tmp->open(spec_)) {
      if (err) *err = tmp->last_error();
      return false;
    }
    ResultSet rs = tmp->query(sql);
    bool ok = rs.ok;
    if (!ok && err) *err = rs.error.empty() ? "取消语句执行失败" : rs.error;
    tmp->close();
    return ok;
  }

  /// ODBC 的事务动作交给 `uvcpp_db_client::begin/commit/rollback`：Oracle 没有
  /// SQL 层的 `BEGIN`（`SET TRANSACTION` 之外不存在），只能走
  /// `SQLSetConnectAttr(AUTOCOMMIT_OFF)` + `SQLEndTran`。驱动内部也拦了嵌套
  /// `begin`，这里的 `TxControl` 只是把同一语义统一到 `Misuse`。
  bool exec_tx(TxOp op, std::string* err) {
    uvcpp::uvcpp_db_status st = uvcpp::uvcpp_db_status::OK;
    if (op == TxOp::Begin)        st = client_.begin();
    else if (op == TxOp::Commit)  st = client_.commit();
    else                          st = client_.rollback();
    if (!ok(st)) {
      if (err) {
        *err = client_.last_error();
        if (err->empty())
          *err = (op == TxOp::Begin   ? "BEGIN 失败（status="
                   : op == TxOp::Commit ? "COMMIT 失败（status="
                                        : "ROLLBACK 失败（status=") +
                 std::to_string(static_cast<int>(st)) + "）";
      }
      return false;
    }
    return true;
  }

  uvcpp::uvcpp_db_client client_;
  TxControl tx_;
  DbKind kind_ = DbKind::SQLServer;
  bool open_ = false;
  ConnectionSpec spec_;
  uint64_t session_id_ = 0;
  std::string cancel_target_;
  bool can_cancel_ = false;
  std::atomic<bool> needs_reopen_{false};
  std::string db_name_;
  std::string error_;
};

}  // namespace

std::unique_ptr<DbSession> make_odbc_session() {
  return uvcat::make_unique<OdbcSession>();
}

#else
std::unique_ptr<DbSession> make_odbc_session() { return nullptr; }
#endif

}  // namespace uvcat
