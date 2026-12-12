/**
 * SQLite 后端 —— 与 MySQL/PG 共用 DbSession 接口。
 * SQLite 无用户/密码，database 就是文件路径。
 */
#include "uvcat/db/session.h"
#include "uvcat/compat.h"

#include <uvcpp/uvcpp_config.h>
#if UVCPP_DB_ENABLE
#include <db/uvcpp_db.h>
#include <db/uvcpp_db_table.h>
#include <db/uvcpp_db_params.h>
#include <db/uvcpp_db_value.h>
#include <db/uvcpp_db_status.h>
#endif

#include <cctype>
#include <chrono>
#include <cstdio>

namespace uvcat {

#if UVCPP_DB_ENABLE

namespace {

bool ok(const uvcpp::uvcpp_db_status& s) {
  return s == uvcpp::uvcpp_db_status::OK;
}

bool is_result(const std::string& sql) {
  size_t i = 0; while (i < sql.size() && std::isspace((unsigned char)sql[i])) ++i;
  std::string kw;
  while (i < sql.size() && std::isalpha((unsigned char)sql[i]))
    kw += (char)std::toupper((unsigned char)sql[i++]);
  return kw == "SELECT" || kw == "PRAGMA" || kw == "EXPLAIN" ||
         kw == "WITH" || kw == "TABLE" || kw == "VALUES";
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

class SqliteSession final : public DbSession {
 public:
  bool open(const ConnectionSpec& spec) override {
    db_name_ = spec.database;
    if (spec.kind != DbKind::SQLite) { error_ = "not sqlite"; return false; }
    if (spec.database.empty()) { error_ = "sqlite 需要 database=文件路径"; return false; }
    auto st = client_.open("sqlite://" + spec.database);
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
                     "rolled back (connection sqlite)\n");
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
    if (is_result(sql)) {
      uvcpp::uvcpp_db_table t;
      auto st = client_.query(sql, &t);
      if (!ok(st)) rs.error = client_.last_error(); else fill(t, rs);
    } else {
      int64_t n = 0;
      auto st = client_.execute(sql, &n);
      if (!ok(st)) rs.error = client_.last_error();
      else { rs.ok = true; rs.affected_rows = (uint64_t)n; }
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
    if (is_result(sql)) {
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
  std::string backend() const override { return "sqlite"; }

  bool insert_and_get_id(const std::string& sql,
                         const std::vector<std::string>& params,
                         std::string* id, std::string* err) override {
    if (!open_) { *err = "not connected"; return false; }
    if (!tx_.prepare_statement(sql, [this](TxOp op, std::string* e) {
          return exec_tx(op, e);
        }, err)) {
      return false;
    }
    uvcpp::uvcpp_db_params p;
    for (const auto& v : params) p.add(uvcpp::uvcpp_db_value(v));
    uvcpp::uvcpp_db_value new_id;
    auto st = client_.insert(sql, p, &new_id);
    if (!ok(st)) {
      *err = client_.last_error().empty() ? "insert failed" : client_.last_error();
      tx_.after_statement(sql, false);
      return false;
    }
    tx_.after_statement(sql, true);
    id->clear();
    if (!new_id.is_null()) *id = new_id.to_text();
    return true;
  }
  DbCapability capabilities() const override {
    return DbCapability::Sql | DbCapability::Tables | DbCapability::Columns |
           DbCapability::Indexes | DbCapability::Views | DbCapability::Ddl |
           DbCapability::Transactions;
  }
 private:
  bool exec_tx(TxOp op, std::string* err) {
    const char* sql = op == TxOp::Begin   ? "BEGIN"
                    : op == TxOp::Commit  ? "COMMIT"
                                          : "ROLLBACK";
    int64_t n = 0;
    auto st = client_.execute(sql, &n);
    if (!ok(st)) {
      if (err) *err = client_.last_error().empty() ? std::string(sql) + " failed"
                                                  : client_.last_error();
      return false;
    }
    return true;
  }

  uvcpp::uvcpp_db_client client_;
  TxControl tx_;
  bool open_ = false;
  std::string db_name_;
  std::string error_;
};

}  // namespace

std::unique_ptr<DbSession> make_sqlite_session_impl() {
  return uvcat::make_unique<SqliteSession>();
}

#else
namespace {
std::unique_ptr<DbSession> make_sqlite_session_impl() { return nullptr; }
}
#endif

std::unique_ptr<DbSession> make_sqlite_session() {
  return make_sqlite_session_impl();
}

}  // namespace uvcat
