/**
 * PostgreSQL 后端 —— 与 MySQL 后端共用同一套 DbSession 接口。
 */
#include "uvcat/db/session.h"
#include "uvcat/db/sql_split.h"
#include "uvcat/compat.h"
#include "column_meta.h"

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

bool is_result_statement(const std::string& sql) {
  // 跳过空白与注释（块注释在 PG 上可嵌套），见 sql_split.h。
  const std::string kw = first_sql_keyword(sql);
  return kw == "SELECT" || kw == "SHOW" || kw == "EXPLAIN" || kw == "WITH" ||
         kw == "TABLE" || kw == "VALUES";
}

void fill_from_table(const uvcpp::uvcpp_db_table& table, ResultSet& rs) {
  rs.ok = true;
  db_column::fill_columns(table, rs);
  for (const auto& row : table.rows()) {
    std::vector<std::string> out;
    for (const auto& cell : row.cells())
      out.push_back(cell.is_null() ? std::string("\\N") : cell.to_text());
    rs.rows.push_back(std::move(out));
  }
  rs.affected_rows = (uint64_t)table.affected_rows();
}

class PgSession final : public DbSession {
 public:
  bool open(const ConnectionSpec& spec) override {
    db_name_ = spec.database;
    cancel_spec_ = spec;
    if (spec.kind != DbKind::PostgreSQL) {
      error_ = "PgSession only handles postgres"; return false;
    }
    auto st = client_.open(spec.to_dsn());
    if (!is_ok_status(st)) {
      error_ = client_.last_error().empty() ? "open failed" : client_.last_error();
      return false;
    }
    open_ = true; error_.clear();
    { uvcpp::uvcpp_db_table t;
      if (is_ok_status(client_.query("SELECT pg_backend_pid()", &t)) && t.row_count()) {
        try { session_id_ = std::stoull(t.rows()[0][0].to_text()); } catch (...) {}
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
                     "rolled back (connection postgres)\n");
      }
      client_.close();
      open_ = false;
      tx_.reset();
    }
  }
  bool is_open() const override { return open_; }
  bool ping() override { return open_ && is_ok_status(client_.ping()); }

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
    if (is_result_statement(sql)) {
      uvcpp::uvcpp_db_table table;
      auto st = client_.query(sql, &table);
      if (!is_ok_status(st)) rs.error = client_.last_error().empty() ? "query failed" : client_.last_error();
      else fill_from_table(table, rs);
    } else {
      int64_t n = 0;
      auto st = client_.execute(sql, &n);
      if (!is_ok_status(st)) rs.error = client_.last_error().empty() ? "execute failed" : client_.last_error();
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
    auto t0 = std::chrono::steady_clock::now();
    // PostgreSQL 用 $1,$2 占位符（调用方负责写对）
    uvcpp::uvcpp_db_params p;
    for (const auto& v : params) p.add(uvcpp::uvcpp_db_value(v));
    if (is_result_statement(sql)) {
      uvcpp::uvcpp_db_table table;
      auto st = client_.query(sql, p, &table);
      if (!is_ok_status(st)) rs.error = client_.last_error();
      else fill_from_table(table, rs);
    } else {
      int64_t n = 0;
      auto st = client_.execute(sql, p, &n);
      if (!is_ok_status(st)) rs.error = client_.last_error();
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
    if (!open_) { out.error = "not connected"; return out; }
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

  /// 用独立连接执行 `SELECT pg_cancel_backend(<pid>)`。被取消的语句报
  /// "canceling statement due to user request"，连接本身仍然可用。
  bool cancel_running_query(std::string* err,
                            std::string* sql_used = nullptr) override {
    const std::string sql =
        "SELECT pg_cancel_backend(" + std::to_string(session_id_) + ")";
    if (sql_used) *sql_used = sql;
    if (session_id_ == 0) {
      if (err) *err = "会话没有服务器侧 pid";
      return false;
    }
    uvcpp::uvcpp_db_client canceler;
    auto st = canceler.open(cancel_spec_.to_dsn());
    if (!is_ok_status(st)) {
      if (err) *err = canceler.last_error().empty() ? "取消连接建立失败"
                                                    : canceler.last_error();
      return false;
    }
    uvcpp::uvcpp_db_table t;
    auto rst = canceler.query(sql, &t);
    if (!is_ok_status(rst)) {
      if (err) *err = canceler.last_error().empty() ? "pg_cancel_backend 失败"
                                                    : canceler.last_error();
      canceler.close();
      return false;
    }
    // 函数返回 false（目标 pid 不存在等）也算失败。
    if (t.row_count() && t.rows()[0].size()) {
      const std::string v = t.rows()[0][0].to_text();
      if (v == "f" || v == "false" || v == "0") {
        if (err) *err = "pg_cancel_backend 返回 false（pid 不在执行语句）";
        canceler.close();
        return false;
      }
    }
    canceler.close();
    return true;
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
    // 显式给自增列时，驱动回的 lastval() 还停在上一次序列取值上（陈旧值），
    // RowEditor 那边已经跳过这种情况，这里只在驱动确实给出值时透传。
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
    id->clear();
    if (!new_id.is_null()) *id = new_id.to_text();
    return true;
  }


  /// 批量写入（导入用）：`execute_batch` 一条 SQL 只 prepare 一次。
  /// NULL 走 `add_null()`，与空串可区分。
  BatchWriteResult execute_batch(
      const std::string& sql,
      const std::vector<std::vector<BatchValue>>& rows,
      bool atomic) override {
    BatchWriteResult out;
    if (rows.empty()) { out.ok = true; return out; }
    if (!open_) { out.error = "not connected"; return out; }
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
  std::string backend() const override { return "postgres"; }
  DbCapability capabilities() const override {
    return DbCapability::Sql | DbCapability::Schemas | DbCapability::Tables |
           DbCapability::Columns | DbCapability::Indexes |
           DbCapability::ForeignKeys | DbCapability::Views |
           DbCapability::Routines | DbCapability::Ddl |
           DbCapability::Transactions | DbCapability::Cancellable |
           DbCapability::Tablespaces | DbCapability::Partitions;
  }
 private:
  bool exec_tx(TxOp op, std::string* err) {
    const char* sql = op == TxOp::Begin   ? "BEGIN"
                    : op == TxOp::Commit  ? "COMMIT"
                                          : "ROLLBACK";
    int64_t n = 0;
    auto st = client_.execute(sql, &n);
    if (!is_ok_status(st)) {
      if (err)
        *err = client_.last_error().empty() ? std::string(sql) + " failed"
                                           : client_.last_error();
      return false;
    }
    return true;
  }

  uvcpp::uvcpp_db_client client_;
  TxControl tx_;
  bool open_ = false;
  uint64_t session_id_ = 0;
  ConnectionSpec cancel_spec_;  ///< 取消时用独立连接，需要原连接参数
  std::string db_name_;
  std::string error_;
};

}  // namespace

std::unique_ptr<DbSession> make_pg_session() {
  return uvcat::make_unique<PgSession>();
}

#else

std::unique_ptr<DbSession> make_pg_session() { return nullptr; }

#endif

}  // namespace uvcat
