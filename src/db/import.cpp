#include "uvcat/db/import.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

#include "uvcat/db/sql_split.h"
#include "uvcat/db/dbf.h"

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

constexpr size_t kMaxErrors = 100;

/// 一条多行 INSERT 里占位符数量的上限（按后端取最小值，行数再按列数折算）。
///   - SQLite 3.32 之前只有 999 个变量 → 900；
///   - SQL Server 的 ODBC 驱动上限 2100 个参数 → 2000；
///   - MySQL / PostgreSQL / Oracle 都是 65535 → 60000。
size_t max_placeholders_for(const std::string& backend) {
  if (backend == "sqlite") return 900;
  if (backend == "sqlserver") return 2000;
  return 60000;
}

void add_error(ImportReport* r, size_t line, const std::string& reason) {
  if (r->errors.size() < kMaxErrors) r->errors.push_back(ImportError{line, reason});
}

uint64_t elapsed_ms_since(std::chrono::steady_clock::time_point t0) {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - t0).count());
}

bool exec_sql(DbSession& sess, const std::string& sql, std::string* err) {
  ResultSet rs = sess.query(sql);
  if (!rs.ok) {
    *err = rs.error.empty() ? "执行失败" : rs.error;
    return false;
  }
  return true;
}

/// 事务语义只有能发 `BEGIN` / `COMMIT` 且驱动**不会**在每条语句后自动提交
/// 的后端才成立。按 `DbSession::backend()` 白名单：MySQL / MariaDB /
/// PostgreSQL / SQLite。ODBC（Oracle / SQL Server）在驱动默认 autocommit 下
/// 发 `BEGIN` 要么报错、要么等价于空操作；Redis / MongoDB 没有 SQL 事务。
bool tx_supported(const std::string& backend) {
  return backend == "mysql" || backend == "mariadb" ||
         backend == "postgres" || backend == "sqlite";
}

std::vector<ColumnInfo> sorted_columns(const std::vector<ColumnInfo>& cols) {
  std::vector<ColumnInfo> out = cols;
  std::stable_sort(out.begin(), out.end(),
                   [](const ColumnInfo& a, const ColumnInfo& b) {
                     return a.ordinal < b.ordinal;
                   });
  return out;
}

const ColumnInfo* find_column(const std::vector<ColumnInfo>& cols,
                              const std::string& name) {
  for (const auto& c : cols) {
    if (c.name == name) return &c;
  }
  const std::string want = lower_ascii(name);
  for (const auto& c : cols) {
    if (lower_ascii(c.name) == want) return &c;
  }
  return nullptr;
}

/// 按块读文件，逐块交给 `sink`。`sink` 返回 false = 主动中止（取消）。
/// 返回 true = 读到 EOF；false = 打开/读取失败（`err` 可读）或主动中止。
bool read_file_chunks(const std::string& path, size_t chunk_bytes,
                      const std::function<bool(const char*, size_t)>& sink,
                      std::string* err, bool* aborted) {
  if (aborted) *aborted = false;
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) {
    if (err) *err = "无法打开文件：" + path;
    return false;
  }
  if (chunk_bytes == 0) chunk_bytes = 1024 * 1024;
  std::vector<char> buf(chunk_bytes);
  bool ok = true;
  for (;;) {
    const size_t n = std::fread(&buf[0], 1, buf.size(), f);
    if (n > 0 && !sink(&buf[0], n)) {
      if (aborted) *aborted = true;
      ok = false;
      break;
    }
    if (n < buf.size()) {
      if (std::ferror(f)) {
        if (err) *err = "读取文件失败：" + path;
        ok = false;
      }
      break;
    }
  }
  std::fclose(f);
  return ok;
}

/// 增量 CSV 解析器：与 `parse_csv_records` 的状态机逐字符一致，但可以按块
/// `feed()`。跨块的引号字段 / 记录完整留在状态里；一条记录只在引号外的行尾
/// 才交给 `on_record`。内存 = 当前记录 + 一块输入。
class CsvStreamParser {
 public:
  CsvStreamParser(std::function<void(const CsvRecord&)> on_record, ImportJob* job,
                  char delimiter = ',')
      : on_record_(std::move(on_record)), job_(job), delimiter_(delimiter) {}

  /// 喂入一块。返回 false 表示被取消。
  bool feed(const char* data, size_t n) {
    size_t k = 0;
    while (k < n) {
      // 取消检查：每 4 KiB 一次（每块 1 MiB 内最多 256 次原子读）。
      if (job_ && (k & 0xFFF) == 0 && job_->cancel_requested()) return false;
      const char c = data[k++];
      // UTF-8 BOM 可能与文本一起跨块到达：先攒最多 3 字节判定，确认不是
      // BOM 再把攒下的字节原样交给状态机（与 parse_csv_records 语义一致）。
      if (!bom_done_) {
        bom_buf_[bom_len_++] = static_cast<unsigned char>(c);
        bool decide = false;
        bool is_bom = false;
        if (bom_len_ == 1 && bom_buf_[0] != 0xEF) {
          decide = true;
        } else if (bom_len_ == 2 && bom_buf_[1] != 0xBB) {
          decide = true;
        } else if (bom_len_ == 3) {
          decide = true;
          is_bom = bom_buf_[0] == 0xEF && bom_buf_[1] == 0xBB &&
                   bom_buf_[2] == 0xBF;
        }
        if (decide) {
          bom_done_ = true;
          if (!is_bom) {
            for (size_t j = 0; j < bom_len_; ++j) {
              process_char(static_cast<char>(bom_buf_[j]));
            }
          }
        }
        continue;
      }
      process_char(c);
    }
    if (job_) job_->add_bytes(n);
    return true;
  }

  /// 输入结束：文件末尾没有换行时交出最后一条记录。返回 false 表示引号未闭合。
  bool finish(std::string* err) {
    if (!bom_done_) {
      bom_done_ = true;
      for (size_t j = 0; j < bom_len_; ++j) {
        process_char(static_cast<char>(bom_buf_[j]));
      }
    }
    if (pending_cr_) {
      pending_cr_ = false;
      finish_record();
    }
    if (quote_pending_) {  // 文件以收尾引号结束
      quote_pending_ = false;
      in_quotes_ = false;
    }
    if (in_quotes_) {
      if (err) {
        *err = "第 " + std::to_string(rec_line_) + " 行起的双引号未闭合";
      }
      return false;
    }
    if (consumed_) finish_record();
    return true;
  }

  size_t line() const { return line_; }

 private:
  void process_char(char c) {
    // 只要读到一个字符就说明当前记录非空 —— 文件末尾没有换行的单列记录
    // 也要在 finish() 里交出（与 parse_csv_records 的 consumed 语义一致）。
    consumed_ = true;
    if (pending_cr_) {
      pending_cr_ = false;
      if (c == '\n') {
        ++line_;
        finish_record();
        return;
      }
      finish_record();  // 单独的 '\r' 也是行尾；c 交给下面的正常路径
    }
    if (quote_pending_) {
      // 上一个 `"` 是收尾候选：下一个字符决定它是 `""` 转义还是闭合。
      // 跨块时 `"` 落在块尾、配对的 `"` 在下一块开头 —— 用这个挂起状态
      // 避免把 `"` 误判成闭合（那会把引号内的逗号当分隔符）。
      quote_pending_ = false;
      if (c == '"') {  // "" 转义
        field_.push_back('"');
        return;
      }
      in_quotes_ = false;
      // c 不是引号：按引号外的规则重处理。
    } else if (in_quotes_) {
      if (c == '"') {
        quote_pending_ = true;
        return;
      }
      if (c == '\n') ++line_;  // 引号内的换行属于字段值，但行号要继续走
      field_.push_back(c);
      return;
    }
    if (c == '"') {
      if (field_.empty() && !quoted_) {
        quoted_ = true;
        in_quotes_ = true;
        return;
      }
      // 非规范形态（如 `a"b`）：按字面量处理，不拒绝整个文件。
      field_.push_back(c);
      return;
    }
    if (c == delimiter_) {
      finish_field();
      return;
    }
    if (c == '\r') {
      pending_cr_ = true;
      return;
    }
    if (c == '\n') {
      ++line_;
      finish_record();
      return;
    }
    field_.push_back(c);
  }

  void finish_field() {
    fields_.push_back(CsvField{field_, quoted_});
    field_.clear();
    quoted_ = false;
    consumed_ = true;
  }

  void finish_record() {
    finish_field();
    // 完全空白的行（仅一个未加引号的空字段）丢弃；`,,` 这类多列记录保留。
    const bool blank = fields_.size() == 1 && fields_[0].value.empty() &&
                       !fields_[0].quoted;
    if (!blank) {
      CsvRecord rec;
      rec.line = rec_line_;
      rec.fields = std::move(fields_);
      if (on_record_) on_record_(rec);
    }
    if (job_) job_->add_rows_read();
    fields_.clear();
    field_.clear();
    quoted_ = false;
    consumed_ = false;
    rec_line_ = line_;
  }

  std::function<void(const CsvRecord&)> on_record_;
  ImportJob* job_;
  char delimiter_ = ',';
  size_t line_ = 1;
  size_t rec_line_ = 1;
  std::vector<CsvField> fields_;
  std::string field_;
  bool quoted_ = false;
  bool in_quotes_ = false;
  bool quote_pending_ = false;  ///< 刚在引号内读到 `"`，等下一字符判转义/闭合
  bool pending_cr_ = false;
  bool consumed_ = false;
  bool bom_done_ = false;
  unsigned char bom_buf_[3];
  size_t bom_len_ = 0;
};

}  // namespace

// ===========================================================================
// ImportJob
// ===========================================================================

ImportJob::ImportJob(std::string id) : id_(std::move(id)) {
  started_ms_ = now_ms();
}

uint64_t ImportJob::now_ms() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count());
}

void ImportJob::fire_update() {
  std::function<void()> cb;
  { std::lock_guard<std::mutex> lk(mu_); cb = on_update_; }
  if (cb) cb();
}

void ImportJob::set_update_callback(std::function<void()> cb) {
  std::lock_guard<std::mutex> lk(mu_);
  on_update_ = std::move(cb);
}

void ImportJob::set_total_bytes(uint64_t n) {
  { std::lock_guard<std::mutex> lk(mu_); total_bytes_ = n; }
  fire_update();
}

void ImportJob::add_bytes(uint64_t n) {
  { std::lock_guard<std::mutex> lk(mu_); bytes_read_ += n; }
  fire_update();
}

void ImportJob::set_rows_read(uint64_t n) {
  { std::lock_guard<std::mutex> lk(mu_); rows_read_ = n; }
  fire_update();
}

void ImportJob::add_rows_read(uint64_t n) {
  { std::lock_guard<std::mutex> lk(mu_); rows_read_ += n; }
  fire_update();
}

void ImportJob::set_rows_written(uint64_t n) {
  { std::lock_guard<std::mutex> lk(mu_); rows_written_ = n; }
  fire_update();
}

void ImportJob::add_rows_written(uint64_t n) {
  { std::lock_guard<std::mutex> lk(mu_); rows_written_ += n; }
  fire_update();
}

void ImportJob::set_skipped(size_t n) {
  { std::lock_guard<std::mutex> lk(mu_); skipped_ = n; }
  fire_update();
}

void ImportJob::add_error(size_t line, const std::string& reason) {
  { std::lock_guard<std::mutex> lk(mu_);
    if (errors_.size() < kMaxErrors) errors_.push_back(ImportError{line, reason}); }
  fire_update();
}

void ImportJob::set_state(const std::string& state) {
  { std::lock_guard<std::mutex> lk(mu_);
    state_ = state;
    if (state != "running" && state != "paused" && finished_ms_ == 0)
      finished_ms_ = now_ms(); }
  cv_.notify_all();
  fire_update();
}

void ImportJob::finish(const ImportReport& rep) {
  { std::lock_guard<std::mutex> lk(mu_);
    // rows_read / bytes_read 是流式读数的单调累计；报告里的值在取消路径上
    // 可能取的是快照前的旧值，不能拿它覆盖一个更大的累计数。
    rows_read_ = std::max(rows_read_, rep.rows_read);
    rows_written_ = rep.rows;
    bytes_read_ = std::max(bytes_read_, rep.bytes_read);
    if (rep.total_bytes) total_bytes_ = rep.total_bytes;
    skipped_ = rep.skipped;
    errors_ = rep.errors;
    paused_ = false;
    if (rep.cancelled) {
      state_ = "cancelled";
    } else if (!rep.ok) {
      state_ = "failed";
      error_ = rep.error;
    } else {
      state_ = "done";
    }
    if (finished_ms_ == 0) finished_ms_ = now_ms(); }
  cv_.notify_all();
  fire_update();
}

void ImportJob::fail(const std::string& error) {
  { std::lock_guard<std::mutex> lk(mu_);
    if (error_.empty()) error_ = error;
    paused_ = false;
    if (state_ == "running" || state_ == "paused") state_ = "failed";
    if (finished_ms_ == 0) finished_ms_ = now_ms(); }
  cv_.notify_all();
  fire_update();
}

void ImportJob::reset_counters() {
  { std::lock_guard<std::mutex> lk(mu_);
    bytes_read_ = 0;
    rows_read_ = 0; }
  fire_update();
}

void ImportJob::request_cancel() {
  cancel_.store(true, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lk(mu_);
    paused_ = false;
    if (state_ == "paused") state_ = "running";
  }
  cv_.notify_all();
  fire_update();
}

bool ImportJob::request_pause() {
  bool ok = false;
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_ms_ == 0 && state_ == "running") {
      paused_ = true;
      state_ = "paused";
      ok = true;
    }
  }
  fire_update();
  return ok;
}

void ImportJob::request_resume() {
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (paused_) {
      paused_ = false;
      if (state_ == "paused") state_ = "running";
    }
  }
  cv_.notify_all();
  fire_update();
}

bool ImportJob::is_paused() const {
  std::lock_guard<std::mutex> lk(mu_);
  return paused_;
}

bool ImportJob::cancel_requested() {
  std::unique_lock<std::mutex> lk(mu_);
  while (paused_ && !cancel_.load(std::memory_order_relaxed)) {
    cv_.wait(lk);
  }
  return cancel_.load(std::memory_order_relaxed);
}

ImportJob::Snapshot ImportJob::snapshot() const {
  std::lock_guard<std::mutex> lk(mu_);
  Snapshot s;
  s.id = id_;
  s.state = state_;
  s.rows_read = rows_read_;
  s.rows_written = rows_written_;
  s.bytes_read = bytes_read_;
  s.total_bytes = total_bytes_;
  s.elapsed_ms = now_ms() - started_ms_;
  s.skipped = skipped_;
  s.errors = errors_;
  s.error = error_;
  s.cancel_requested = cancel_.load(std::memory_order_relaxed);
  s.paused = paused_;
  s.finished_at_ms = finished_ms_;
  return s;
}

// ===========================================================================
// 整段文本解析（保留给单测 / 旧调用方）
// ===========================================================================

bool parse_csv_records(const std::string& text, std::vector<CsvRecord>* out,
                       std::string* err, char delimiter) {
  out->clear();
  size_t i = 0;
  const size_t n = text.size();
  // UTF-8 BOM：Excel 保存的 CSV 常见，不应出现在第一个列名里。
  if (n >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    i = 3;
  }
  size_t line = 1;

  while (i < n) {
    CsvRecord rec;
    rec.line = line;
    std::string field;
    bool quoted = false;
    bool in_quotes = false;
    bool done = false;
    bool consumed = false;

    auto finish_field = [&]() {
      rec.fields.push_back(CsvField{field, quoted});
      field.clear();
      quoted = false;
    };

    while (i < n && !done) {
      const char c = text[i];
      if (in_quotes) {
        if (c == '"') {
          if (i + 1 < n && text[i + 1] == '"') {  // "" 转义
            field.push_back('"');
            i += 2;
            consumed = true;
            continue;
          }
          in_quotes = false;
          ++i;
          consumed = true;
          continue;
        }
        if (c == '\n') ++line;  // 引号内的换行属于字段值，但行号要继续走
        field.push_back(c);
        ++i;
        consumed = true;
        continue;
      }

      if (c == '"') {
        if (field.empty() && !quoted) {
          quoted = true;
          in_quotes = true;
          ++i;
          consumed = true;
          continue;
        }
        // 非规范形态（如 `a"b`）：按字面量处理，不拒绝整个文件。
        field.push_back(c);
        ++i;
        consumed = true;
        continue;
      }
      if (c == delimiter) {
        finish_field();
        ++i;
        consumed = true;
        continue;
      }
      if (c == '\r' || c == '\n') {
        ++i;
        if (c == '\r' && i < n && text[i] == '\n') ++i;
        ++line;
        finish_field();
        done = true;
        consumed = true;
        break;
      }
      field.push_back(c);
      ++i;
      consumed = true;
    }

    if (in_quotes) {
      if (err) {
        *err = "第 " + std::to_string(rec.line) + " 行起的双引号未闭合";
      }
      return false;
    }
    if (!done && consumed) finish_field();  // 文件末尾没有换行
    // 完全空白的行（仅一个未加引号的空字段）丢弃；`,,` 这类多列记录保留。
    const bool blank = rec.fields.size() == 1 && rec.fields[0].value.empty() &&
                       !rec.fields[0].quoted;
    if (!blank && !rec.fields.empty()) out->push_back(std::move(rec));
    if (!consumed) break;  // 理论上到不了，防御死循环
  }
  return true;
}

bool split_sql_statements(const std::string& script,
                          std::vector<SqlStatement>* out,
                          std::string* err) {
  out->clear();
  std::vector<SqlFragment> frags;
  const SqlDialect d = SqlDialect::Generic;
  if (!split_sql(script, d, &frags, err)) return false;
  out->reserve(frags.size());
  for (auto& f : frags) out->push_back(SqlStatement{f.line, std::move(f.text)});
  return true;
}

// ===========================================================================
// CSV 导入（流式）
// ===========================================================================

namespace {

/// 列映射 + 批缓冲 + 写入策略。CSV 文本 / 文件两种入口共用。
class CsvSink {
 public:
  CsvSink(DbSession& sess, MetadataProvider& meta, const ImportOptions& opt,
          ImportReport* rep, ImportJob* job)
      : sess_(sess), meta_(meta), opt_(opt), rep_(rep), job_(job) {}

  void set_target(const std::string& schema, const std::string& table) {
    schema_ = schema;
    table_ = table;
  }

  /// 依据表结构与表头决定列集合，并建立 INSERT 头部。返回 false 时
  /// `rep_.error` 已填。
  bool prepare(const std::vector<ColumnInfo>& table_cols,
               const CsvRecord* header) {
    if (opt_.has_header) {
      if (!header) {
        rep_->error = "CSV 为空（缺少表头）";
        return false;
      }
      for (const auto& f : header->fields) {
        if (f.value.empty()) {
          rep_->error = "CSV 表头有空列名";
          return false;
        }
        const ColumnInfo* hit = find_column(table_cols, f.value);
        if (!hit) {
          rep_->error = "CSV 表头列不存在：" + f.value;
          return false;
        }
        columns_.push_back(hit->name);
      }
      if (columns_.empty()) {
        rep_->error = "CSV 表头没有列";
        return false;
      }
    } else {
      const auto ordered = sorted_columns(table_cols);
      for (const auto& c : ordered) columns_.push_back(c.name);
    }
    if (columns_.empty()) {
      rep_->error = "表没有列：" + schema_ + "." + table_;
      return false;
    }
    head_ = "INSERT INTO " + meta_.quote_ident(schema_) + "." +
            meta_.quote_ident(table_) + " (";
    for (size_t i = 0; i < columns_.size(); ++i) {
      if (i) head_ += ", ";
      head_ += meta_.quote_ident(columns_[i]);
    }
    head_ += ") VALUES ";
    return true;
  }

  /// 用给定的列名集合（JSON 导入）准备 INSERT 头；列必须存在于表中。
  bool prepare_for_columns(const std::vector<ColumnInfo>& table_cols,
                           const std::vector<std::string>& names) {
    columns_.clear();
    if (names.empty()) {
      rep_->error = "没有可导入的列";
      return false;
    }
    for (const auto& n : names) {
      if (n.empty()) { rep_->error = "列名不能为空"; return false; }
      const ColumnInfo* hit = find_column(table_cols, n);
      if (!hit) {
        rep_->error = "字段在表中不存在：" + n;
        return false;
      }
      columns_.push_back(hit->name);
    }
    head_ = "INSERT INTO " + meta_.quote_ident(schema_) + "." +
            meta_.quote_ident(table_) + " (";
    for (size_t i = 0; i < columns_.size(); ++i) {
      if (i) head_ += ", ";
      head_ += meta_.quote_ident(columns_[i]);
    }
    head_ += ") VALUES ";
    return true;
  }

  /// 直接追加一行已绑定的参数（JSON 值已转换）；行号用于错误报告。
  bool add_values(std::vector<DbSession::BatchValue> params, size_t line) {
    batch_.push_back(std::move(params));
    batch_lines_.push_back(line);
    if (batch_.size() >= batch_rows()) return flush();
    return true;
  }

  /// 一条数据记录：列数对 → 攒进批；列数错 → 记错误。
  /// 返回 false 表示 strict 模式下要中止。
  bool add(const CsvRecord& rec) {
    if (rec.fields.size() != columns_.size()) {
      ++rep_->skipped;
      const std::string reason =
          "列数不匹配：期望 " + std::to_string(columns_.size()) +
          " 列，实际 " + std::to_string(rec.fields.size()) + " 列";
      record_error(rec.line, reason);
      if (opt_.strict) {
        rep_->error = "第 " + std::to_string(rec.line) + " 行：" + reason;
        return false;
      }
      return true;
    }
    std::vector<DbSession::BatchValue> params;
    params.reserve(rec.fields.size());
    for (const auto& f : rec.fields) {
      const bool is_null = !f.quoted && f.value.empty() && !opt_.null_as_empty;
      if (is_null) params.push_back(DbSession::BatchValue());
      else params.push_back(DbSession::BatchValue(f.value));
    }
    batch_.push_back(std::move(params));
    batch_lines_.push_back(rec.line);
    if (batch_.size() >= batch_rows()) return flush();
    return true;
  }

  bool flush() {
    if (batch_.empty()) return true;
    if (opt_.dry_run) {
      rep_->rows += batch_.size();
      clear();
      return true;
    }
    // 多行一条语句：`INSERT ... VALUES (?,?,?), (?,?,?), …`。
    // 占位符数量有上限（SQLite 老版本只有 999、Oracle 65535），按
    // `kMaxPlaceholders` 把一批再切成若干组；每组一次 execute_batch 调用
    // （libuvcpp 只 prepare 一次）。
    const size_t cols = columns_.size();
    const size_t limit = max_placeholders_for(sess_.backend());
    const size_t group_rows = std::max<size_t>(1, limit / (cols ? cols : 1));
    size_t start = 0;
    bool ok = true;
    while (start < batch_.size()) {
      const size_t end = std::min(start + group_rows, batch_.size());
      if (!flush_group(start, end)) { ok = false; break; }
      start = end;
    }
    clear();
    return ok;
  }

  /// 事务策略：
  ///   - `strict`：整次导入一个事务，任何坏行 / 坏语句都回滚整批；
  ///   - 非 strict：每个组（`flush_group`）自己一个事务，批内失败只回滚该组，
  ///     失败组再逐行重放隔离坏行 —— 与旧实现「按 commit_batch 分批」一致。
  bool begin() {
    if (opt_.dry_run) return true;
    const bool use_tx = tx_supported(sess_.backend());
    if (!opt_.strict) return true;  // 每批由 execute_batch 自己开事务
    if (!use_tx) {
      rep_->error = "strict=true 需要事务来回滚整次导入，该后端（" +
                    sess_.backend() + "）不支持事务";
      return false;
    }
    std::string err;
    if (!exec_sql(sess_, "BEGIN", &err)) {
      rep_->error = "开启事务失败：" + err;
      return false;
    }
    in_tx_ = true;
    return true;
  }

  bool commit() {
    if (!in_tx_) return true;
    std::string err;
    if (!exec_sql(sess_, "COMMIT", &err)) {
      rep_->error = "提交失败：" + err;
      return false;
    }
    in_tx_ = false;
    return true;
  }

  void rollback() {
    if (!in_tx_) return;
    std::string err;
    exec_sql(sess_, "ROLLBACK", &err);
    in_tx_ = false;
  }

 private:
  size_t batch_rows() const {
    return opt_.batch_rows ? opt_.batch_rows : 1000;
  }

  /// 把 `[begin, end)` 的行合成一条多行 INSERT 执行。失败时按 strict /
  /// 非 strict 分别处理：strict 直接失败（外层事务整体回滚），非 strict 对
  /// 这一组逐行重放，把坏行隔离出来。
  bool flush_group(size_t begin, size_t end) {
    const size_t cols = columns_.size();
    std::string sql = head_;
    std::vector<DbSession::BatchValue> flat;
    flat.reserve((end - begin) * cols);
    for (size_t r = begin; r < end; ++r) {
      if (r > begin) sql += ", ";
      sql += "(";
      for (size_t c = 0; c < cols; ++c) {
        if (c) sql += ", ";
        sql += meta_.placeholder((r - begin) * cols + c + 1);
      }
      sql += ")";
      for (const auto& v : batch_[r]) flat.push_back(v);
    }
    std::vector<std::vector<DbSession::BatchValue>> rows(1, std::move(flat));
    DbSession::BatchWriteResult br =
        sess_.execute_batch(sql, rows, /*atomic=*/!in_tx_);
    if (br.ok) {
      rep_->rows += end - begin;
      if (job_) job_->set_rows_written(rep_->rows);
      return true;
    }
    if (in_tx_ || opt_.strict) {
      // strict：整次导入在一个事务里，外层会回滚。
      const size_t line = batch_lines_[begin];
      rep_->error = "第 " + std::to_string(line) + " 行写入失败：" + br.error;
      return false;
    }
    // 非 strict：逐行重放这一组，坏行记 skipped 并继续后面的组。
    for (size_t r = begin; r < end; ++r) {
      std::string one = head_ + "(";
      for (size_t c = 0; c < cols; ++c) {
        if (c) one += ", ";
        one += meta_.placeholder(c + 1);
      }
      one += ")";
      std::vector<std::vector<DbSession::BatchValue>> single(1, batch_[r]);
      DbSession::BatchWriteResult rb =
          sess_.execute_batch(one, single, /*atomic=*/true);
      if (rb.ok) {
        ++rep_->rows;
        if (job_) job_->set_rows_written(rep_->rows);
      } else {
        ++rep_->skipped;
        record_error(batch_lines_[r], "写入失败：" + rb.error);
      }
    }
    return true;
  }

  bool has_error() const { return !rep_->error.empty(); }

  void record_error(size_t line, const std::string& reason) {
    add_error(rep_, line, reason);
    if (job_) job_->add_error(line, reason);
    if (rep_->errors.size() >= kMaxErrors) {
      // 错误列表已满：仍继续导，但不再记。
    }
  }

  void clear() {
    batch_.clear();
    batch_lines_.clear();
  }

  DbSession& sess_;
  MetadataProvider& meta_;
  const ImportOptions& opt_;
  ImportReport* rep_;
  ImportJob* job_;
  std::string schema_;
  std::string table_;
  std::vector<std::string> columns_;
  std::string head_;
  std::vector<std::vector<DbSession::BatchValue>> batch_;
  std::vector<size_t> batch_lines_;

  bool in_tx_ = false;
};

/// CSV 导入的公共执行骨架。`reader` 负责把输入块喂给解析器并返回是否读到结尾。
/// 返回时填好 `rep`（含 ok / error / cancelled / 计数）。
template <typename Reader>
ImportReport run_csv_import(ImportService& /*svc*/, DbSession& sess,
                            MetadataProvider& meta, const std::string& schema,
                            const std::string& table, const ImportOptions& opt,
                            ImportJob* job, Reader reader) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;

  std::vector<ColumnInfo> table_cols;
  std::string merr;
  if (!meta.list_columns(schema, table, &table_cols, &merr)) {
    rep.error = "读取表结构失败：" + merr;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (table_cols.empty()) {
    rep.error = "表不存在或没有列：" + schema + "." + table;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  CsvSink sink(sess, meta, opt, &rep, job);
  sink.set_target(schema, table);

  CsvRecord header;
  bool have_header = false;
  bool header_ready = false;
  bool aborted = false;
  std::string parse_err;

  bool strict_failed = false;
  size_t data_rows = 0;
  auto on_record = [&](const CsvRecord& rec) {
    if (strict_failed) return;
    if (opt.has_header && !header_ready) {
      header = rec;
      have_header = true;
      header_ready = true;
      if (!sink.prepare(table_cols, &header)) strict_failed = true;
      return;
    }
    if (!header_ready) {  // has_header=false 时第一行就是数据
      header_ready = true;
      if (!sink.prepare(table_cols, nullptr)) {
        strict_failed = true;
        return;
      }
    }
    ++data_rows;
    if (opt.max_rows > 0 && data_rows > opt.max_rows) {
      rep.error = "本次导入 " + std::to_string(data_rows) +
                  " 行，超过 max_rows=" + std::to_string(opt.max_rows) +
                  "；请分片导入（每次不超过 max_rows 行）";
      strict_failed = true;
      return;
    }
    if (!sink.add(rec)) strict_failed = true;
  };

  CsvStreamParser parser(on_record, job, opt.csv_delimiter);
  if (!sink.begin()) {
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  const bool read_ok = reader(parser, &parse_err, &aborted);
  if (!aborted) {
    std::string ferr;
    if (!parser.finish(&ferr)) {
      rep.error = ferr.empty() ? parse_err : ferr;
      sink.rollback();
      rep.bytes_read = job ? job->snapshot().bytes_read : rep.bytes_read;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (!parse_err.empty() && rep.error.empty()) rep.error = parse_err;
  }

  if (aborted || (job && job->cancel_requested())) {
    sink.rollback();
    rep.cancelled = true;
    rep.rows_read = job ? job->snapshot().rows_read : 0;
    rep.bytes_read = job ? job->snapshot().bytes_read : 0;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (!read_ok) {
    sink.rollback();
    if (rep.error.empty()) rep.error = parse_err.empty() ? "读取失败" : parse_err;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (strict_failed) {
    sink.rollback();
    if (rep.error.empty()) rep.error = "导入中止";
    rep.rows = 0;
    rep.skipped = 0;
    if (job) {
      // 取消 / 中止：未提交的行都不算写入。
      job->set_rows_written(0);
    }
    rep.rows_read = job ? job->snapshot().rows_read : data_rows;
    rep.bytes_read = job ? job->snapshot().bytes_read : 0;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (!sink.flush()) {
    sink.rollback();
    if (rep.error.empty()) rep.error = "写入失败";
    rep.rows = 0;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (!sink.commit()) {
    if (rep.error.empty()) rep.error = "提交失败";
    rep.rows = 0;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  rep.ok = true;
  rep.rows_read = job ? job->snapshot().rows_read : rep.rows;
  rep.bytes_read = job ? job->snapshot().bytes_read : 0;
  rep.elapsed_ms = elapsed_ms_since(t0);
  return rep;
}

}  // namespace

ImportReport ImportService::import_csv(const std::string& schema,
                                       const std::string& table,
                                       const std::string& csv,
                                       const ImportOptions& opt,
                                       ImportJob* job) {
  if (job) {
    job->set_total_bytes(csv.size());
    job->add_bytes(csv.size());
  }
  // max_rows 是硬上限：先只读计数（不建记录），超限时一行都不写。
  if (opt.max_rows > 0) {
    size_t counted = 0;
    auto count_record = [&](const CsvRecord&) { ++counted; };
    CsvStreamParser counter(count_record, nullptr, opt.csv_delimiter);
    std::string cerr;
    counter.feed(csv.data(), csv.size());
    counter.finish(&cerr);
    if (!cerr.empty()) {
      ImportReport rep;
      rep.error = cerr;
      return rep;
    }
    size_t data_rows = counted;
    if (opt.has_header && data_rows > 0) --data_rows;
    if (data_rows > opt.max_rows) {
      ImportReport rep;
      rep.error = "本次导入 " + std::to_string(data_rows) +
                  " 行，超过 max_rows=" + std::to_string(opt.max_rows) +
                  "；请分片导入（每次不超过 max_rows 行）";
      return rep;
    }
  }
  return run_csv_import(*this, sess_, meta_, schema, table, opt, job,
      [&csv](CsvStreamParser& p, std::string* err, bool* aborted) {
        *aborted = false;
        if (!p.feed(csv.data(), csv.size())) {
          *aborted = true;
          return false;
        }
        (void)err;
        return true;
      });
}

ImportReport ImportService::import_csv_file(const std::string& schema,
                                            const std::string& table,
                                            const std::string& path,
                                            const ImportOptions& opt,
                                            ImportJob* job) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  uint64_t total = 0;
  {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
      rep.error = "无法打开文件：" + path;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (std::fseek(f, 0, SEEK_END) == 0) {
      const long sz = std::ftell(f);
      if (sz > 0) total = static_cast<uint64_t>(sz);
    }
    std::fclose(f);
  }
  rep.total_bytes = total;
  if (job) {
    job->set_total_bytes(total);
    if (job->cancel_requested()) {
      rep.cancelled = true;
      rep.rows_read = job->snapshot().rows_read;
      rep.bytes_read = job->snapshot().bytes_read;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }

  // max_rows 是硬上限：先把文件只读扫一遍数行（不含表头），超限时不写一行。
  // max_rows=0 表示不限，跳过预扫描。预扫描不更新 job 的读数字段 ——
  // 那会让 status 里的 bytes_read 翻倍。
  if (opt.max_rows > 0) {
    size_t counted = 0;
    std::string scan_err;
    bool scan_aborted = false;
    auto count_record = [&](const CsvRecord&) { ++counted; };
    CsvStreamParser counter(count_record, nullptr, opt.csv_delimiter);
    const bool ok = read_file_chunks(
        path, opt.chunk_bytes,
        [&counter](const char* d, size_t n) { return counter.feed(d, n); },
        &scan_err, &scan_aborted);
    std::string ferr;
    counter.finish(&ferr);
    if (!ok && !ferr.empty() && scan_err.empty()) scan_err = ferr;
    if (!scan_err.empty()) {
      rep.error = scan_err;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (job && job->cancel_requested()) {
      rep.cancelled = true;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    size_t data_rows = counted;
    if (opt.has_header && data_rows > 0) --data_rows;
    if (data_rows > opt.max_rows) {
      rep.error = "本次导入 " + std::to_string(data_rows) +
                  " 行，超过 max_rows=" + std::to_string(opt.max_rows) +
                  "；请分片导入（每次不超过 max_rows 行）";
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }

  if (job) job->reset_counters();
  ImportReport r = run_csv_import(*this, sess_, meta_, schema, table, opt, job,
      [&path, &opt](CsvStreamParser& p, std::string* err, bool* aborted) {
        return read_file_chunks(
            path, opt.chunk_bytes,
            [&p](const char* d, size_t n) { return p.feed(d, n); },
            err, aborted);
      });
  // run_csv_import 里 job 的 bytes_read 从预扫描开始累计，这里用文件大小为准。
  if (job) {
    job->set_total_bytes(total);
  }
  r.total_bytes = total;
  return r;
}

// ===========================================================================
// SQL 导入（流式）
// ===========================================================================

namespace {

/// SQL 执行骨架：`runner` 负责把输入按语句喂给 `on_stmt`。
/// 返回时填好 rep（ok / error / cancelled / first_error / 计数）。
template <typename Runner>
ImportReport run_sql_import(DbSession& sess, const ImportOptions& opt,
                            ImportJob* job, Runner runner) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  rep.ok = false;

  size_t executed = 0;
  size_t failed = 0;
  bool stop = false;
  bool cancelled = false;
  std::string first_error;

  auto on_stmt = [&](const SqlStatement& st) -> bool {
    if (job && job->cancel_requested()) {
      cancelled = true;
      return false;
    }
    ++rep.statements;
    if (job) job->add_rows_read();
    // dry_run：只解析/计数，不执行，也不触发 on_statement（历史不记录）。
    if (opt.dry_run) {
      ++executed;
      return true;
    }
    ResultSet rs = sess.query(st.sql);
    if (rs.ok) {
      ++executed;
      if (job) job->set_rows_written(executed);
      if (opt.on_statement) {
        opt.on_statement(StatementOutcome{st.sql, rs.elapsed_ms, true, "",
                                          rs.affected_rows});
      }
      return true;
    }
    ++failed;
    const std::string reason = rs.error.empty() ? "执行失败" : rs.error;
    if (first_error.empty()) first_error = reason;
    add_error(&rep, st.line, reason);
    if (job) job->add_error(st.line, reason);
    if (opt.on_statement) {
      opt.on_statement(StatementOutcome{
          st.sql, rs.elapsed_ms, false, reason,
          static_cast<uint64_t>(rs.affected_rows)});
    }
    if (opt.stop_on_error) {
      stop = true;
      return false;
    }
    return true;
  };

  std::string run_err;
  const bool runner_ok = runner(on_stmt, &run_err);

  rep.executed = executed;
  rep.failed = failed;
  rep.first_error = first_error;
  rep.rows = executed;
  rep.cancelled = cancelled;
  if (cancelled) {
    rep.ok = false;
    rep.rows = executed;
    if (job) job->set_rows_written(executed);
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  // max_rows 是硬上限（dry_run 同样受限，与旧实现一致）；超限内容一条都不执行。
  if (opt.max_rows > 0 && rep.statements > opt.max_rows) {
    rep.error = "本次脚本共 " + std::to_string(rep.statements) +
                " 条语句，超过 max_rows=" + std::to_string(opt.max_rows) +
                "；请分片导入";
    rep.ok = false;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (!runner_ok && !stop && rep.error.empty()) {
    rep.error = run_err.empty() ? "脚本读取失败" : run_err;
  }
  if (stop) {
    // stop_on_error：与旧实现一致，ok=false、first_error 给出原因。
    rep.ok = false;
    if (!first_error.empty()) rep.error = first_error;
    else if (rep.error.empty()) rep.error = "脚本执行失败";
  }
  if (failed > 0) rep.ok = false;
  else if (rep.error.empty()) rep.ok = true;
  rep.elapsed_ms = elapsed_ms_since(t0);
  return rep;
}

}  // namespace

ImportReport ImportService::import_sql(const std::string& sql,
                                       const ImportOptions& opt,
                                       ImportJob* job) {
  if (job) {
    job->set_total_bytes(sql.size());
    job->add_bytes(sql.size());
  }
  const SqlDialect dialect = dialect_for_backend(sess_.backend());
  // max_rows 是硬上限：先切分计数，超限时一条都不执行（与旧实现一致）。
  if (opt.max_rows > 0) {
    std::vector<SqlFragment> frags;
    SqlStreamSplitter counter(dialect, &frags);
    counter.feed(sql.data(), sql.size());
    counter.finish();
    if (frags.size() > opt.max_rows) {
      ImportReport rep;
      rep.error = "本次脚本共 " + std::to_string(frags.size()) +
                  " 条语句，超过 max_rows=" + std::to_string(opt.max_rows) +
                  "；请分片导入";
      rep.statements = frags.size();
      return rep;
    }
  }
  ImportReport r = run_sql_import(sess_, opt, job,
      [&](const std::function<bool(const SqlStatement&)>& on_stmt,
          std::string* err) {
        (void)err;
        std::vector<SqlFragment> frags;
        SqlStreamSplitter sp(dialect, &frags);
        sp.feed(sql.data(), sql.size());
        sp.finish();
        for (const auto& f : frags) {
          SqlStatement st{f.line, f.text};
          if (!on_stmt(st)) return false;
        }
        return true;
      });
  if (r.bytes_read == 0) r.bytes_read = sql.size();
  return r;
}

ImportReport ImportService::import_sql_file(const std::string& path,
                                            const ImportOptions& opt,
                                            ImportJob* job) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  uint64_t total = 0;
  {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
      rep.error = "无法打开文件：" + path;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (std::fseek(f, 0, SEEK_END) == 0) {
      const long sz = std::ftell(f);
      if (sz > 0) total = static_cast<uint64_t>(sz);
    }
    std::fclose(f);
  }
  rep.total_bytes = total;
  if (job) job->set_total_bytes(total);

  const SqlDialect dialect = dialect_for_backend(sess_.backend());
  // max_rows 先只读计数，超限时一条都不执行。
  if (opt.max_rows > 0) {
    size_t counted = 0;
    auto count_stmt = [&](const SqlStatement&) { ++counted; };
    std::vector<SqlFragment> frags;
    SqlStreamSplitter counter(dialect, &frags);
    std::string scan_err;
    bool scan_aborted = false;
    read_file_chunks(
        path, opt.chunk_bytes,
        [&](const char* d, size_t n) {
          counter.feed(d, n);
          for (const auto& f : frags) {
            SqlStatement st{f.line, f.text};
            count_stmt(st);
          }
          frags.clear();
          return true;
        },
        &scan_err, &scan_aborted);
    if (!scan_err.empty()) {
      rep.error = scan_err;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    counter.finish();
    for (const auto& f : frags) {
      SqlStatement st{f.line, f.text};
      count_stmt(st);
    }
    frags.clear();
    if (counted > opt.max_rows) {
      rep.error = "本次脚本共 " + std::to_string(counted) +
                  " 条语句，超过 max_rows=" + std::to_string(opt.max_rows) +
                  "；请分片导入";
      rep.statements = counted;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }

  ImportReport r = run_sql_import(sess_, opt, job,
      [&](const std::function<bool(const SqlStatement&)>& on_stmt,
          std::string* err) {
        std::vector<SqlFragment> frags;
        SqlStreamSplitter sp(dialect, &frags);
        bool aborted = false;
        const bool ok = read_file_chunks(
            path, opt.chunk_bytes,
            [&](const char* d, size_t n) {
              if (job) job->add_bytes(n);
              sp.feed(d, n);
              // 每块之后把已切出的语句执行掉并释放。
              for (const auto& f : frags) {
                SqlStatement st{f.line, f.text};
                if (!on_stmt(st)) return false;
              }
              frags.clear();
              return true;
            },
            err, &aborted);
        if (!ok) return false;
        sp.finish();
        for (const auto& f : frags) {
          SqlStatement st{f.line, f.text};
          if (!on_stmt(st)) return false;
        }
        frags.clear();
        return true;
      });
  r.total_bytes = total;
  if (job) r.bytes_read = job->snapshot().bytes_read;
  return r;
}

// ===========================================================================
// JSON 导入（对象数组 / NDJSON / 连续对象，流式）
// ===========================================================================

namespace {

/// 增量 JSON 对象扫描器：从对象数组或连续/逐行对象流里切出顶层 `{...}`。
/// 字符串里的花括号、转义、嵌套对象/数组都正确计数；跨块状态保留。
class JsonObjectStream {
 public:
  using OnObject = std::function<bool(const std::string&, size_t line)>;
  JsonObjectStream(OnObject cb, ImportJob* job)
      : cb_(std::move(cb)), job_(job) {}

  bool feed(const char* data, size_t n) {
    for (size_t i = 0; i < n && !stopped_; ++i) {
      const char c = data[i];
      if (in_obj_) {
        obj_.push_back(c);
        if (in_str_) {
          if (esc_) esc_ = false;
          else if (c == '\\') esc_ = true;
          else if (c == '"') in_str_ = false;
        } else {
          if (c == '"') in_str_ = true;
          else if (c == '{' || c == '[') ++depth_;
          else if (c == '}' || c == ']') {
            --depth_;
            if (depth_ == 0) {
              if (c == '}') {
                pending_ = std::move(obj_);
                obj_.clear();
                has_pending_ = true;
                pending_line_ = start_line_;
              } else {
                // 顶层对象里出现不配对的 `]`：交给 JSON 解析器报错
                pending_ = std::move(obj_);
                obj_.clear();
                has_pending_ = true;
                pending_line_ = start_line_;
              }
              in_obj_ = false;
              in_str_ = false;
              esc_ = false;
            }
          }
        }
        if (c == '\n') ++line_;
        if (has_pending_) {
          has_pending_ = false;
          if (job_ && job_->cancel_requested()) {
            stopped_ = true;
            return false;
          }
          if (!cb_(pending_, pending_line_)) {
            stopped_ = true;
            return false;
          }
        }
      } else {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' ||
            c == '[' || c == ']') {
          if (c == '\n') ++line_;
          continue;
        }
        if (c == '{') {
          in_obj_ = true;
          depth_ = 1;
          in_str_ = false;
          esc_ = false;
          obj_.clear();
          obj_.push_back(c);
          start_line_ = line_;
          continue;
        }
        err_ = "JSON 需为对象数组或逐行对象（第 " + std::to_string(line_) +
               " 行出现非法字符）";
        stopped_ = true;
        return false;
      }
    }
    return !stopped_;
  }

  bool finish(std::string* err) {
    if (!err_.empty()) {
      if (err) *err = err_;
      return false;
    }
    if (stopped_) return false;
    if (in_obj_ || in_str_) {
      if (err) *err = "JSON 未闭合（对象或字符串没有结束）";
      return false;
    }
    return true;
  }
  const std::string& error() const { return err_; }
  bool stopped() const { return stopped_; }
  bool cancelled() const {
    return job_ && job_->cancel_requested();
  }

 private:
  OnObject cb_;
  ImportJob* job_;
  bool in_obj_ = false, in_str_ = false, esc_ = false, has_pending_ = false,
       stopped_ = false;
  int depth_ = 0;
  int line_ = 1;
  size_t start_line_ = 1, pending_line_ = 1;
  std::string obj_, pending_, err_;
};

DbSession::BatchValue json_value_to_batch(const nlohmann::ordered_json& v) {
  DbSession::BatchValue bv;
  if (v.is_null()) {
    bv.is_null = true;
    return bv;
  }
  bv.is_null = false;
  if (v.is_string()) {
    bv.text = v.get<std::string>();
  } else if (v.is_boolean()) {
    bv.text = v.get<bool>() ? "1" : "0";
  } else if (v.is_number_integer()) {
    bv.text = std::to_string(v.get<long long>());
  } else if (v.is_number_unsigned()) {
    bv.text = std::to_string(v.get<unsigned long long>());
  } else if (v.is_number_float()) {
    bv.text = v.dump();
  } else {
    bv.text = v.dump();  // 对象/数组 → 紧凑 JSON 文本
  }
  return bv;
}

// ===========================================================================
// XML 导入（轻量解析器 + CsvSink）
// ===========================================================================

struct XmlAttr {
  std::string name;
  std::string value;
};

struct XmlNode {
  std::string name;
  std::vector<XmlAttr> attrs;
  std::string text;
  std::vector<XmlNode> children;
  size_t line = 0;
};

void append_utf8(std::string* out, unsigned long cp) {
  if (cp <= 0x7F) {
    out->push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

bool decode_xml_entity(const std::string& e, std::string* out) {
  if (e == "amp") { *out = "&"; return true; }
  if (e == "lt") { *out = "<"; return true; }
  if (e == "gt") { *out = ">"; return true; }
  if (e == "quot") { *out = "\""; return true; }
  if (e == "apos") { *out = "'"; return true; }
  if (e.size() >= 2 && e[0] == '#') {
    unsigned long cp = 0;
    try {
      if (e[1] == 'x' || e[1] == 'X') cp = std::stoul(e.substr(2), nullptr, 16);
      else cp = std::stoul(e.substr(1), nullptr, 10);
    } catch (...) { return false; }
    if (cp == 0 || cp > 0x10FFFF) return false;
    append_utf8(out, cp);
    return true;
  }
  return false;
}

class MiniXmlParser {
 public:
  explicit MiniXmlParser(const std::string& text) : s_(text) {}

  bool parse(XmlNode* root, std::string* err) {
    skip_misc();
    if (pos_ >= s_.size()) { *err = "XML 内容为空"; return false; }
    if (s_[pos_] != '<' || (pos_ + 1 < s_.size() && s_[pos_ + 1] == '/')) {
      *err = err_at("根元素前有多余文本");
      return false;
    }
    if (!parse_element(root)) { *err = err_; return false; }
    skip_misc();
    if (pos_ < s_.size()) { *err = err_at("根元素之后有多余内容"); return false; }
    return true;
  }

 private:
  const std::string& s_;
  size_t pos_ = 0;
  size_t line_ = 1;
  std::string err_;

  char peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }
  char get() {
    char c = s_[pos_++];
    if (c == '\n') ++line_;
    return c;
  }
  bool starts(const char* lit) const {
    size_t n = std::strlen(lit);
    return pos_ + n <= s_.size() && s_.compare(pos_, n, lit) == 0;
  }
  bool starts_ci(const char* lit) const {
    size_t n = std::strlen(lit);
    if (pos_ + n > s_.size()) return false;
    for (size_t i = 0; i < n; ++i) {
      if (std::tolower(static_cast<unsigned char>(s_[pos_ + i])) !=
          std::tolower(static_cast<unsigned char>(lit[i])))
        return false;
    }
    return true;
  }
  std::string err_at(const std::string& msg) const {
    return "第 " + std::to_string(line_) + " 行：" + msg;
  }
  void skip_ws() {
    while (pos_ < s_.size() &&
           std::isspace(static_cast<unsigned char>(s_[pos_])))
      get();
  }
  void skip_until(const char* end, const std::string& what) {
    size_t n = std::strlen(end);
    while (pos_ < s_.size()) {
      if (pos_ + n <= s_.size() && s_.compare(pos_, n, end) == 0) {
        for (size_t i = 0; i < n; ++i) get();
        return;
      }
      get();
    }
    if (err_.empty()) err_ = err_at(what);
  }
  void skip_misc() {
    for (;;) {
      skip_ws();
      if (pos_ >= s_.size()) return;
      if (starts("<?")) { skip_until("?>", "处理指令未闭合"); continue; }
      if (starts("<!--")) { skip_until("-->", "注释未闭合"); continue; }
      if (starts_ci("<!DOCTYPE")) { skip_until(">", "DOCTYPE 未闭合"); continue; }
      break;
    }
  }
  bool is_name_char(unsigned char c) const {
    return std::isalnum(c) || c == '_' || c == '-' || c == ':' || c == '.';
  }
  std::string read_name() {
    std::string n;
    while (pos_ < s_.size() &&
           is_name_char(static_cast<unsigned char>(peek())))
      n.push_back(get());
    return n;
  }
  bool read_entity(std::string* out) {
    // pos_ 指向 '&'
    size_t semi = s_.find(';', pos_ + 1);
    if (semi == std::string::npos || semi - pos_ > 40) return false;
    std::string e = s_.substr(pos_ + 1, semi - pos_ - 1);
    std::string dec;
    if (!decode_xml_entity(e, &dec)) return false;
    pos_ = semi + 1;  // 实体里没有换行
    out->append(dec);
    return true;
  }
  bool parse_element(XmlNode* node) {
    if (peek() != '<' || starts("</")) {
      err_ = err_at("期望开始标签");
      return false;
    }
    get();  // '<'
    node->line = line_;
    node->name = read_name();
    if (node->name.empty()) {
      err_ = err_at("标签名为空");
      return false;
    }
    bool self_closing = false;
    for (;;) {
      skip_ws();
      if (pos_ >= s_.size()) {
        err_ = err_at("标签 <" + node->name + "> 未结束");
        return false;
      }
      if (starts("/>")) { get(); get(); self_closing = true; break; }
      if (peek() == '>') { get(); break; }
      std::string aname = read_name();
      if (aname.empty()) {
        err_ = err_at("属性名非法");
        return false;
      }
      skip_ws();
      if (peek() != '=') {
        err_ = err_at("属性 " + aname + " 缺少 '='");
        return false;
      }
      get();
      skip_ws();
      char q = peek();
      if (q != '"' && q != '\'') {
        err_ = err_at("属性 " + aname + " 的值必须加引号");
        return false;
      }
      get();
      std::string val;
      while (pos_ < s_.size() && peek() != q) {
        if (peek() == '&') {
          if (!read_entity(&val)) val.push_back(get());
        } else val.push_back(get());
      }
      if (pos_ >= s_.size()) {
        err_ = err_at("属性 " + aname + " 引号未闭合");
        return false;
      }
      get();  // closing quote
      node->attrs.push_back(XmlAttr{aname, val});
    }
    if (self_closing) return true;
    for (;;) {
      if (pos_ >= s_.size()) {
        err_ = err_at("元素 <" + node->name + "> 未闭合");
        return false;
      }
      if (starts("</")) {
        get(); get();
        std::string close = read_name();
        skip_ws();
        if (peek() != '>') {
          err_ = err_at("结束标签 </" + close + "> 缺少 '>'");
          return false;
        }
        get();
        if (lower_ascii(close) != lower_ascii(node->name)) {
          err_ = err_at("标签不匹配：<" + node->name + "> 与 </" + close + ">");
          return false;
        }
        return true;
      }
      if (starts("<!--")) { skip_until("-->", "注释未闭合"); if (err_.empty()) continue; return false; }
      if (starts("<![CDATA[")) {
        pos_ += 9;
        for (;;) {
          if (pos_ >= s_.size()) {
            err_ = err_at("CDATA 未闭合");
            return false;
          }
          if (starts("]]>")) { get(); get(); get(); break; }
          node->text.push_back(get());
        }
        if (!err_.empty()) return false;
        continue;
      }
      if (starts("<?")) { skip_until("?>", "处理指令未闭合"); if (err_.empty()) continue; return false; }
      if (peek() == '<') {
        XmlNode child;
        if (!parse_element(&child)) return false;
        node->children.push_back(std::move(child));
        continue;
      }
      if (peek() == '&') {
        if (!read_entity(&node->text)) node->text.push_back(get());
      } else {
        node->text.push_back(get());
      }
    }
  }
};

std::string xml_node_text(const XmlNode& n) {
  std::string out = n.text;
  for (const auto& c : n.children) out += xml_node_text(c);
  return out;
}

const XmlAttr* xml_find_attr(const XmlNode& n, const std::string& name) {
  for (const auto& a : n.attrs)
    if (lower_ascii(a.name) == lower_ascii(name)) return &a;
  return nullptr;
}

void collect_xml_rows(const XmlNode& n, std::vector<const XmlNode*>* out) {
  if (lower_ascii(n.name) == "row") {
    out->push_back(&n);
    return;
  }
  for (const auto& c : n.children) collect_xml_rows(c, out);
}

struct XmlFieldVal {
  std::string name;
  bool is_null = false;
  std::string value;
};

struct XmlRowData {
  size_t line = 0;
  std::vector<XmlFieldVal> fields;
};

bool xml_to_rows(const std::string& xml, std::vector<XmlRowData>* rows,
                 std::string* err) {
  XmlNode root;
  MiniXmlParser p(xml);
  if (!p.parse(&root, err)) return false;
  std::vector<const XmlNode*> row_nodes;
  collect_xml_rows(root, &row_nodes);
  if (row_nodes.empty()) {
    *err = "未找到 <row> 元素";
    return false;
  }
  for (const XmlNode* rn : row_nodes) {
    XmlRowData row;
    row.line = rn->line;
    if (rn->children.empty() && !rn->attrs.empty()) {
      for (const auto& a : rn->attrs) {
        XmlFieldVal f;
        f.name = a.name;
        f.value = a.value;
        row.fields.push_back(std::move(f));
      }
    } else {
      for (const auto& ch : rn->children) {
        XmlFieldVal f;
        std::string tag = lower_ascii(ch.name);
        if (tag == "value") {
          const XmlAttr* ca = xml_find_attr(ch, "column");
          if (!ca) ca = xml_find_attr(ch, "name");
          f.name = ca ? ca->value : std::string();
          if (f.name.empty()) {
            *err = "第 " + std::to_string(rn->line) +
                   " 行：<value> 缺少 column 属性";
            return false;
          }
        } else {
          f.name = ch.name;
        }
        const XmlAttr* na = xml_find_attr(ch, "null");
        const XmlAttr* ni = xml_find_attr(ch, "nil");
        const XmlAttr* nx = xml_find_attr(ch, "xsi:nil");
        std::string nv;
        if (na) nv = lower_ascii(na->value);
        else if (ni) nv = lower_ascii(ni->value);
        else if (nx) nv = lower_ascii(nx->value);
        f.is_null = (nv == "true" || nv == "1");
        f.value = f.is_null ? std::string() : xml_node_text(ch);
        row.fields.push_back(std::move(f));
      }
    }
    rows->push_back(std::move(row));
  }
  return true;
}

ImportReport run_xml_import(DbSession& sess, MetadataProvider& meta,
                            const std::string& schema, const std::string& table,
                            const std::vector<std::string>& columns_hint,
                            const ImportOptions& opt, ImportJob* job,
                            const std::string& xml) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  rep.total_bytes = xml.size();
  if (job) {
    job->set_total_bytes(xml.size());
    if (job->cancel_requested()) {
      rep.cancelled = true;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }
  std::vector<ColumnInfo> table_cols;
  std::string terr;
  if (!meta.list_columns(schema, table, &table_cols, &terr)) {
    rep.error = "读取表结构失败：" + terr;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  const bool explicit_cols = !columns_hint.empty();
  for (const auto& cn : columns_hint) {
    if (cn.empty()) {
      rep.error = "columns 里有空列名";
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (!find_column(table_cols, cn)) {
      rep.error = "字段在表中不存在：" + cn;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }
  std::vector<XmlRowData> xml_rows;
  std::string perr;
  if (!xml_to_rows(xml, &xml_rows, &perr)) {
    rep.error = "XML 解析失败：" + perr;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (opt.max_rows > 0 && xml_rows.size() > opt.max_rows) {
    rep.error = "本次导入 " + std::to_string(xml_rows.size()) +
                " 行，超过 max_rows=" + std::to_string(opt.max_rows) +
                "；请分片导入（每次不超过 max_rows 行）";
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (job) job->add_bytes(xml.size());
  CsvSink sink(sess, meta, opt, &rep, job);
  sink.set_target(schema, table);
  std::vector<std::string> columns = columns_hint;
  bool started = false;
  bool strict_failed = false;
  for (const auto& row : xml_rows) {
    if (job && job->cancel_requested()) {
      rep.cancelled = true;
      break;
    }
    if (job) job->add_rows_read(1);
    ++rep.rows_read;
    if (!started) {
      if (!explicit_cols) {
        for (const auto& f : row.fields) {
          if (f.name.empty() || !find_column(table_cols, f.name)) {
            rep.error = "XML 字段在表中不存在：" + f.name;
            rep.elapsed_ms = elapsed_ms_since(t0);
            return rep;
          }
          columns.push_back(f.name);
        }
        if (columns.empty()) {
          rep.error = "第 " + std::to_string(row.line) + " 行没有字段";
          rep.elapsed_ms = elapsed_ms_since(t0);
          return rep;
        }
      }
      if (!sink.prepare_for_columns(table_cols, columns)) {
        rep.elapsed_ms = elapsed_ms_since(t0);
        return rep;
      }
      if (!sink.begin()) {
        rep.elapsed_ms = elapsed_ms_since(t0);
        return rep;
      }
      started = true;
    }
    if (!explicit_cols) {
      bool ok_fields = true;
      for (const auto& f : row.fields) {
        bool in_cols = false;
        for (const auto& cn : columns)
          if (cn == f.name) { in_cols = true; break; }
        if (!in_cols) {
          ++rep.skipped;
          const std::string reason =
              "字段不在首条记录的列集合中：" + f.name;
          add_error(&rep, row.line, reason);
          if (job) job->add_error(row.line, reason);
          if (opt.strict) {
            rep.error = "第 " + std::to_string(row.line) + " 行：" + reason;
            strict_failed = true;
          }
          ok_fields = false;
          break;
        }
      }
      if (strict_failed) break;
      if (!ok_fields) continue;
    }
    std::vector<DbSession::BatchValue> params;
    params.reserve(columns.size());
    for (const auto& cn : columns) {
      const XmlFieldVal* hit = nullptr;
      for (const auto& f : row.fields) {
        if (lower_ascii(f.name) == lower_ascii(cn)) { hit = &f; break; }
      }
      if (!hit || hit->is_null) params.push_back(DbSession::BatchValue());
      else params.push_back(DbSession::BatchValue(hit->value));
    }
    if (!sink.add_values(std::move(params), row.line)) break;
  }
  if (!rep.error.empty() || rep.cancelled) {
    sink.rollback();
  } else if (started) {
    if (sink.flush()) {
      if (!sink.commit()) { /* rep.error 已填 */ }
    }
    if (rep.error.empty() && !rep.cancelled) rep.ok = true;
  } else if (rep.error.empty() && !rep.cancelled) {
    rep.ok = true;
  }
  if (job) {
    ImportJob::Snapshot sn = job->snapshot();
    rep.rows_read = sn.rows_read;
    rep.bytes_read = sn.bytes_read;
  } else {
    rep.bytes_read = xml.size();
  }
  rep.elapsed_ms = elapsed_ms_since(t0);
  return rep;
}

template <typename Reader>

ImportReport run_json_import(DbSession& sess, MetadataProvider& meta,
                             const std::string& schema,
                             const std::string& table,
                             const std::vector<std::string>& columns_hint,
                             const ImportOptions& opt, ImportJob* job,
                             Reader reader) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  std::vector<ColumnInfo> table_cols;
  std::string terr;
  if (!meta.list_columns(schema, table, &table_cols, &terr)) {
    rep.error = "读取表结构失败：" + terr;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  const bool explicit_cols = !columns_hint.empty();
  for (const auto& cn : columns_hint) {
    if (cn.empty()) {
      rep.error = "columns 里有空列名";
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (!find_column(table_cols, cn)) {
      rep.error = "字段在表中不存在：" + cn;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }

  CsvSink sink(sess, meta, opt, &rep, job);
  sink.set_target(schema, table);
  bool started = false;
  std::string json_err;
  bool strict_failed = false;
  std::vector<std::string> columns = columns_hint;

  auto on_object = [&](const std::string& text, size_t line) -> bool {
    if (job && job->cancel_requested()) {
      rep.cancelled = true;
      return false;
    }
    if (job) job->add_rows_read(1);
    ++rep.rows_read;
    nlohmann::ordered_json obj;
    try {
      obj = nlohmann::ordered_json::parse(text);
    } catch (const std::exception& e) {
      ++rep.skipped;
      const std::string reason =
          std::string("JSON 解析失败：") + e.what();
      add_error(&rep, line, reason);
      if (job) job->add_error(line, reason);
      if (opt.strict) {
        rep.error = "第 " + std::to_string(line) + " 行：" + reason;
        strict_failed = true;
        return false;
      }
      return true;
    }
    if (!obj.is_object()) {
      ++rep.skipped;
      const std::string reason = "JSON 记录必须是对象";
      add_error(&rep, line, reason);
      if (job) job->add_error(line, reason);
      if (opt.strict) {
        rep.error = "第 " + std::to_string(line) + " 行：" + reason;
        strict_failed = true;
        return false;
      }
      return true;
    }
    if (!started) {
      if (!explicit_cols) {
        for (auto it = obj.begin(); it != obj.end(); ++it) {
          if (!find_column(table_cols, it.key())) {
            rep.error = "JSON 字段在表中不存在：" + it.key();
            return false;
          }
          columns.push_back(it.key());
        }
      }
      if (!sink.prepare_for_columns(table_cols, columns)) return false;
      if (!sink.begin()) return false;
      started = true;
    }
    if (!explicit_cols) {
      for (auto it = obj.begin(); it != obj.end(); ++it) {
        bool in_cols = false;
        for (const auto& cn : columns) {
          if (cn == it.key()) { in_cols = true; break; }
        }
        if (!in_cols) {
          ++rep.skipped;
          const std::string reason = "字段不在首条记录的列集合中：" + it.key();
          add_error(&rep, line, reason);
          if (job) job->add_error(line, reason);
          if (opt.strict) {
            rep.error = "第 " + std::to_string(line) + " 行：" + reason;
            strict_failed = true;
            return false;
          }
          return true;
        }
      }
    }
    std::vector<DbSession::BatchValue> params;
    params.reserve(columns.size());
    for (const auto& cn : columns) {
      auto it = obj.find(cn);
      if (it == obj.end()) {
        params.push_back(DbSession::BatchValue());  // 缺失键 → NULL
      } else {
        params.push_back(json_value_to_batch(*it));
      }
    }
    return sink.add_values(std::move(params), line);
  };

  JsonObjectStream stream(on_object, job);
  std::string read_err;
  bool aborted = false;
  const bool fed = reader(stream, &read_err, &aborted);
  if (!read_err.empty()) rep.error = read_err;
  if (!fed && rep.error.empty() && !rep.cancelled && !strict_failed) {
    if (aborted || stream.cancelled()) {
      rep.cancelled = true;
    } else if (rep.error.empty() && !stream.error().empty()) {
      rep.error = stream.error();
    }
  }
  if (rep.error.empty() && !rep.cancelled) {
    std::string ferr;
    if (!stream.finish(&ferr)) {
      if (!ferr.empty()) rep.error = ferr;
      else if (stream.cancelled()) rep.cancelled = true;
    }
  }
  if (!rep.error.empty() || rep.cancelled) {
    sink.rollback();
  } else {
    if (started) {
      if (!sink.flush()) {
        // flush 已把原因写进 rep.error
      } else if (!sink.commit()) {
        // commit 已把原因写进 rep.error
      }
    }
    if (rep.error.empty() && !rep.cancelled) rep.ok = true;
  }
  if (!rep.ok && rep.error.empty() && !rep.cancelled) rep.ok = false;
  if (job) {
    ImportJob::Snapshot sn = job->snapshot();
    rep.rows_read = sn.rows_read;
    rep.bytes_read = sn.bytes_read;
  }
  rep.elapsed_ms = elapsed_ms_since(t0);
  return rep;
}

}  // namespace

ImportReport ImportService::import_xml(const std::string& schema,
                                        const std::string& table,
                                        const std::string& xml,
                                        const std::vector<std::string>& columns,
                                        const ImportOptions& opt,
                                        ImportJob* job) {
  return run_xml_import(sess_, meta_, schema, table, columns, opt, job, xml);
}

ImportReport ImportService::import_xml_file(const std::string& schema,
                                            const std::string& table,
                                            const std::string& path,
                                            const std::vector<std::string>& columns,
                                            const ImportOptions& opt,
                                            ImportJob* job) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) {
    rep.error = "无法打开文件：" + path;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  std::string xml;
  char buf[65536];
  size_t n = 0;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) xml.append(buf, n);
  std::fclose(f);
  return run_xml_import(sess_, meta_, schema, table, columns, opt, job, xml);
}

ImportReport ImportService::import_dbf(const std::string& schema,
                                          const std::string& table,
                                          const std::string& bytes,
                                          const ImportOptions& opt,
                                          ImportJob* job) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  rep.total_bytes = bytes.size();
  if (job) {
    job->set_total_bytes(bytes.size());
    if (job->cancel_requested()) {
      rep.cancelled = true;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }
  DbfTable dt;
  std::string derr;
  if (!dbf_decode(bytes, &dt, &derr)) {
    rep.error = "DBF 解析失败：" + derr;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (opt.max_rows > 0 && dt.rows.size() > opt.max_rows) {
    rep.error = "本次导入 " + std::to_string(dt.rows.size()) +
                " 行，超过 max_rows=" + std::to_string(opt.max_rows) +
                "；请分片导入（每次不超过 max_rows 行）";
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (job) job->add_bytes(bytes.size());
  std::vector<ColumnInfo> table_cols;
  std::string terr;
  if (!meta_.list_columns(schema, table, &table_cols, &terr)) {
    rep.error = "读取表结构失败：" + terr;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  // 字段名大小写不敏感映射到表列实际名
  std::vector<std::string> columns;
  for (const auto& f : dt.columns) {
    const ColumnInfo* hit = find_column(table_cols, f);
    if (!hit) {
      // 再按大小写不敏感找一次
      for (const auto& c : table_cols)
        if (lower_ascii(c.name) == lower_ascii(f)) { hit = &c; break; }
    }
    if (!hit) {
      rep.error = "DBF 字段在表中不存在：" + f;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    columns.push_back(hit->name);
  }
  if (columns.empty()) {
    rep.error = "DBF 没有字段";
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  CsvSink sink(sess_, meta_, opt, &rep, job);
  sink.set_target(schema, table);
  if (!sink.prepare_for_columns(table_cols, columns)) {
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (!sink.begin()) {
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  bool strict_failed = false;
  for (size_t r = 0; r < dt.rows.size(); ++r) {
    if (job && job->cancel_requested()) {
      rep.cancelled = true;
      break;
    }
    if (job) job->add_rows_read(1);
    ++rep.rows_read;
    std::vector<DbSession::BatchValue> params;
    params.reserve(columns.size());
    for (const auto& cn : columns) {
      const DbfValue* val = nullptr;
      for (size_t j = 0; j < dt.columns.size(); ++j) {
        if (lower_ascii(dt.columns[j]) == lower_ascii(cn)) {
          val = &dt.rows[r][j];
          break;
        }
      }
      if (!val || val->is_null) params.push_back(DbSession::BatchValue());
      else params.push_back(DbSession::BatchValue(val->value));
    }
    if (!sink.add_values(std::move(params), r + 1)) {
      strict_failed = true;
      break;
    }
  }
  (void)strict_failed;
  if (!rep.error.empty() || rep.cancelled) {
    sink.rollback();
  } else {
    if (sink.flush()) {
      if (!sink.commit()) { /* error set */ }
    }
    if (rep.error.empty() && !rep.cancelled) rep.ok = true;
  }
  if (job) {
    ImportJob::Snapshot sn = job->snapshot();
    rep.rows_read = sn.rows_read;
    rep.bytes_read = sn.bytes_read;
  } else {
    rep.bytes_read = bytes.size();
  }
  rep.elapsed_ms = elapsed_ms_since(t0);
  return rep;
}

ImportReport ImportService::import_json(const std::string& schema,
                                        const std::string& table,
                                        const std::string& json,
                                        const std::vector<std::string>& columns,
                                        const ImportOptions& opt,
                                        ImportJob* job) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  if (job) {
    job->set_total_bytes(json.size());
    if (job->cancel_requested()) {
      rep.cancelled = true;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }
  if (opt.max_rows > 0) {
    size_t counted = 0;
    JsonObjectStream counter(
        [&counted](const std::string&, size_t) { ++counted; return true; },
        nullptr);
    std::string cerr;
    bool cok = counter.feed(json.data(), json.size());
    if (!cok && counter.error().empty()) cerr = "JSON 解析中止";
    if (cok) counter.finish(&cerr);
    else cerr = counter.error();
    if (!cerr.empty()) {
      rep.error = cerr;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (counted > opt.max_rows) {
      rep.error = "本次导入 " + std::to_string(counted) +
                  " 行，超过 max_rows=" + std::to_string(opt.max_rows) +
                  "；请分片导入（每次不超过 max_rows 行）";
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }
  if (job) job->reset_counters();
  ImportReport r = run_json_import(
      sess_, meta_, schema, table, columns, opt, job,
      [&json, job](JsonObjectStream& p, std::string* err, bool* aborted) {
        *aborted = false;
        if (job) job->add_bytes(json.size());
        const bool ok = p.feed(json.data(), json.size());
        (void)err;
        return ok;
      });
  r.total_bytes = json.size();
  return r;
}

ImportReport ImportService::import_json_file(const std::string& schema,
                                             const std::string& table,
                                             const std::string& path,
                                             const std::vector<std::string>& columns,
                                             const ImportOptions& opt,
                                             ImportJob* job) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;
  uint64_t total = 0;
  {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
      rep.error = "无法打开文件：" + path;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (std::fseek(f, 0, SEEK_END) == 0) {
      const long sz = std::ftell(f);
      if (sz > 0) total = static_cast<uint64_t>(sz);
    }
    std::fclose(f);
  }
  if (job) {
    job->set_total_bytes(total);
    if (job->cancel_requested()) {
      rep.cancelled = true;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }
  if (opt.max_rows > 0) {
    size_t counted = 0;
    std::string scan_err;
    bool scan_aborted = false;
    JsonObjectStream counter(
        [&counted](const std::string&, size_t) { ++counted; return true; },
        nullptr);
    const bool ok = read_file_chunks(
        path, opt.chunk_bytes,
        [&counter](const char* d, size_t n) { return counter.feed(d, n); },
        &scan_err, &scan_aborted);
    std::string ferr;
    if (ok) counter.finish(&ferr);
    else if (scan_aborted) ferr = "JSON 解析中止";
    else if (counter.error().empty()) ferr = "读取文件失败";
    else ferr = counter.error();
    if (!scan_err.empty()) ferr = scan_err;
    if (!ferr.empty()) {
      rep.error = ferr;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (job && job->cancel_requested()) {
      rep.cancelled = true;
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    if (counted > opt.max_rows) {
      rep.error = "本次导入 " + std::to_string(counted) +
                  " 行，超过 max_rows=" + std::to_string(opt.max_rows) +
                  "；请分片导入（每次不超过 max_rows 行）";
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  }
  if (job) job->reset_counters();
  ImportReport r = run_json_import(
      sess_, meta_, schema, table, columns, opt, job,
      [&path, &opt, job](JsonObjectStream& p, std::string* err, bool* aborted) {
        return read_file_chunks(
            path, opt.chunk_bytes,
            [&p, job](const char* d, size_t n) {
              if (job) job->add_bytes(n);
              return p.feed(d, n);
            },
            err, aborted);
      });
  if (job) job->set_total_bytes(total);
  r.total_bytes = total;
  return r;
}

}  // namespace uvcat
