/**
 * ODBC 后端 —— SQL Server 与 Oracle 共用（两者都通过 ODBC 驱动访问）。
 *
 * DSN 形状：odbc://user:pass@host:port/db?Driver=ODBC+Driver+18+for+SQL+Server
 * Oracle 的 DSN 由 driver 名字决定（如 "Oracle 19c ODBC driver"）。
 *
 * 注意：需要系统安装对应 ODBC 驱动，否则 open() 会报驱动找不到。
 */
#include "uvcat/db/session.h"
#include "uvcat/compat.h"

#include <uvcpp/uvcpp_config.h>
#if UVCPP_DB_ODBC_ENABLE
#include <db/uvcpp_db.h>
#include <db/uvcpp_db_table.h>
#include <db/uvcpp_db_params.h>
#include <db/uvcpp_db_value.h>
#include <db/uvcpp_db_status.h>
#endif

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
  size_t i = 0; while (i < sql.size() && std::isspace((unsigned char)sql[i])) ++i;
  std::string kw;
  while (i < sql.size() && std::isalpha((unsigned char)sql[i]))
    kw += (char)std::toupper((unsigned char)sql[i++]);
  if (kw == "SELECT" || kw == "WITH" || kw == "SHOW" ||
      kw == "DESC" || kw == "DESCRIBE") return true;
  // EXEC/EXECUTE 一般会产生结果集（存储过程里的 SELECT）。但 SQL Server 的
  // EXEC sp_rename 这类过程没有结果集，FreeTDS 下走 SQLFetch 会报
  // "Invalid cursor state"（24000），所以这类语句必须走 execute()。
  if (kw == "EXEC" || kw == "EXECUTE") return kind != DbKind::SQLServer;
  return false;
}

void fill(const uvcpp::uvcpp_db_table& t, ResultSet& rs) {
  rs.ok = true;
  for (const auto& n : t.columns()) { ColumnMeta c; c.name = n; rs.columns.push_back(std::move(c)); }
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
  bool ping() override { return open_ && ok(client_.ping()); }

  ResultSet query(const std::string& sql) override {
    ResultSet rs;
    if (!open_) { rs.error = "not connected"; return rs; }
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
      if (!ok(st)) rs.error = client_.last_error(); else fill(t, rs);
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
    if (!open_) { rs.error = "not connected"; return rs; }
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
      if (!ok(st)) rs.error = client_.last_error(); else fill(t, rs);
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

  const std::string& last_error() const override { return error_; }
  std::string database_name() const override { return db_name_; }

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
           DbCapability::Views | DbCapability::Transactions |
           DbCapability::Tablespaces | DbCapability::Partitions;
  }
 private:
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
