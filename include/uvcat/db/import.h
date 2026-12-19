#include <utility>
#pragma once
/**
 * 导入 —— 把 CSV 文本 / 文件或 SQL 脚本写进一张表。
 *
 * 设计要点
 * --------
 * 1. **CSV 一律参数化**：生成的 INSERT 只有列名与占位符，值全部走
 *    `DbSession::query(sql, params)`；NULL 写成 SQL 关键字 `NULL`（与
 *    `RowEditor::insert_row` 一致，绑定参数只有字符串形态，无法表达 NULL）。
 * 2. **按块读、按批写**：输入（内存文本或文件）以 `chunk_bytes`（默认 1 MiB）
 *    一块喂给增量解析器；解析出的行攒到 `batch_rows`（默认 1000）就执行一批并
 *    立即释放，不保留整份 INSERT 文本。内存峰值与文件大小无关。
 * 3. **不因一条坏行中断**：列数不匹配的行整行跳过并记入 `skipped`；
 *    `errors` 最多保留 100 条（`{line, reason}`）。`strict=true` 时第一条坏行
 *    就失败，并把整次导入放在一个事务里回滚（后端不支持事务时在开始前拒绝）。
 * 4. **进度与取消**：文件导入可带一个 `ImportJob`，工作线程在块/批之间更新
 *    `rows_read` / `rows_written` / `bytes_read`，并检查取消标志。
 * 5. **SQL 脚本切分**：只认顶层分号；字符串字面量、带引号标识符、
 *    `--` / `#` 行注释与块注释里的分号不参与切分。文件导入按块扫描，块尾
 *    未结束的语句留在尾缓冲里，语句切分语义与整段文本完全一致。
 * 6. `max_rows` 是硬上限：超过时整次导入直接失败。文件导入在写任何一行之前
 *    先做一遍只读计数（`max_rows=0` 时不预扫描），不从流中间截断。
 */
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

struct ImportError {
  ImportError() : line(0) {}
  ImportError(size_t line_, std::string reason_) : line(std::move(line_)), reason(std::move(reason_)) {}
  size_t line;         ///< 1 起始的行号（CSV 为记录起始行，SQL 为语句起始行）
  std::string reason;
};

/// 一条 SQL 语句的执行结果（`ImportOptions::on_statement` 的参数）。
struct StatementOutcome {
  StatementOutcome() : elapsed_ms(0), ok(false), affected_rows(0) {}
  StatementOutcome(std::string sql_, uint64_t elapsed_ms_, bool ok_,
                   std::string error_, uint64_t affected_rows_)
      : sql(std::move(sql_)), elapsed_ms(elapsed_ms_), ok(ok_),
        error(std::move(error_)), affected_rows(affected_rows_) {}
  std::string sql;
  uint64_t    elapsed_ms;
  bool        ok;
  std::string error;
  uint64_t    affected_rows;
};

struct ImportOptions {
  bool   has_header = true;      ///< CSV/TXT 第一行是否列名
  char   csv_delimiter = ',';    ///< CSV/TXT 字段分隔符（TXT 默认把 '\t' 放进来）
  bool   null_as_empty = false;  ///< 未加引号的空字段是否按空串导入（默认 NULL）
  size_t commit_batch = 500;     ///< 兼容旧参数；流式路径按 `batch_rows` 分批
  size_t batch_rows = 1000;      ///< 每批行数（凑满就执行并释放）
  size_t chunk_bytes = 1024 * 1024;  ///< 每次读文件的块大小
  bool   dry_run = false;        ///< 只解析/校验，不写库
  size_t max_rows = 100000;      ///< 行数（SQL 为语句数）硬上限；0 = 不限
  bool   stop_on_error = true;   ///< SQL 导入遇错是否停止
  bool   strict = false;         ///< CSV 第一条坏行即失败并回滚整次导入

  /// SQL 导入时每条语句执行完的回调（用于记录查询历史）。
  /// 只在实际执行时触发：`dry_run` 不触发；CSV 导入不触发。
  std::function<void(const StatementOutcome&)> on_statement;
};

struct ImportReport {
  bool     ok = false;
  size_t   rows = 0;             ///< 成功的行数（SQL 为成功语句数；dry_run 为待写入数）
  size_t   skipped = 0;          ///< 跳过的行数（列数不匹配或写库失败）
  uint64_t elapsed_ms = 0;
  std::vector<ImportError> errors;   ///< 最多 100 条
  size_t   statements = 0;       ///< SQL：脚本里切出的语句总数
  size_t   executed = 0;         ///< SQL：成功执行的语句数
  size_t   failed = 0;           ///< SQL：失败语句数
  std::string first_error;       ///< SQL：第一条失败原因
  std::string error;             ///< 致命错误（非空表示整次导入未完成）

  // ---- 流式导入的附加读数 ----
  uint64_t rows_read = 0;        ///< 已读入的记录/语句数（含坏行）
  uint64_t bytes_read = 0;       ///< 已读入的输入字节数
  uint64_t total_bytes = 0;      ///< 文件总字节数（内存文本为 0）
  bool     cancelled = false;    ///< 是否因 cancel 提前停止
};

/// 一次导入任务的进度（线程安全）。路由层持有它，工作线程更新它，
/// `GET /api/import/status` 读快照。
///
/// `state`：`running` / `done` / `failed` / `cancelled`。
class ImportJob {
 public:
  explicit ImportJob(std::string id);

  const std::string& id() const { return id_; }

  void set_total_bytes(uint64_t n);
  void add_bytes(uint64_t n);
  void set_rows_read(uint64_t n);
  void add_rows_read(uint64_t n = 1);
  void set_rows_written(uint64_t n);
  void add_rows_written(uint64_t n = 1);
  void set_skipped(size_t n);
  void add_error(size_t line, const std::string& reason);
  /// 把累计读数（字节 / 行）归零。文件导入的只读预扫描用：预扫描不算进度。
  void reset_counters();
  void set_state(const std::string& state);

  /// 收尾：按报告设置最终读数与状态（cancelled / failed / done）。
  void finish(const ImportReport& rep);
  void fail(const std::string& error);

  void request_cancel();
  /// 协作式暂停/继续：在块/批/语句检查点等待；取消会立即唤醒。
  bool request_pause();
  void request_resume();
  bool is_paused() const;
  /// 是否已取消；若已暂停则在检查点阻塞等待继续。
  bool cancel_requested();
  /// 进度更新回调（在锁外调用；用于把进度同步到持久化任务记录）。
  void set_update_callback(std::function<void()> cb);

  struct Snapshot {
    std::string id;
    std::string state;
    uint64_t rows_read = 0;
    uint64_t rows_written = 0;
    uint64_t bytes_read = 0;
    uint64_t total_bytes = 0;
    uint64_t elapsed_ms = 0;
    size_t   skipped = 0;
    std::vector<ImportError> errors;
    std::string error;
    bool     cancel_requested = false;
    bool     paused = false;
    /// 任务结束时的单调时钟毫秒数（供路由层清理旧记录）；运行中为 0。
    uint64_t finished_at_ms = 0;
  };
  Snapshot snapshot() const;

 private:
  static uint64_t now_ms();

  std::string id_;
  mutable std::mutex mu_;
  std::string state_ = "running";
  uint64_t rows_read_ = 0;
  uint64_t rows_written_ = 0;
  uint64_t bytes_read_ = 0;
  uint64_t total_bytes_ = 0;
  size_t   skipped_ = 0;
  std::vector<ImportError> errors_;
  std::string error_;
  uint64_t started_ms_;
  uint64_t finished_ms_ = 0;
  std::atomic<bool> cancel_{false};
  mutable std::condition_variable cv_;
  bool paused_ = false;
  std::function<void()> on_update_;
  void fire_update();

  static constexpr size_t kMaxErrors = 100;
};

/// CSV 字段。`quoted` 用于区分「空字段」与显式的 `""`：
/// 未加引号的空字段按 `null_as_empty` 决定 NULL / 空串，`""` 恒为空串。
struct CsvField {
  CsvField() : quoted(false) {}
  CsvField(std::string value_, bool quoted_) : value(std::move(value_)), quoted(std::move(quoted_)) {}
  std::string value;
  bool        quoted;
};

/// 一条 CSV 记录（引号内的换行属于同一记录）。
struct CsvRecord {
  CsvRecord() : line(0) {}
  CsvRecord(size_t line_, std::vector<CsvField> fields_) : line(std::move(line_)), fields(std::move(fields_)) {}
  size_t line;               ///< 记录起始行号（1 起始）
  std::vector<CsvField> fields;
};

/// RFC 4180 风格解析：双引号包裹、字段内逗号/换行、`""` 转义、CRLF。
/// 行尾换行不产生额外记录；完全空白的行被忽略。
/// 返回 false 表示文本本身不可解析（引号未闭合），`err` 给出起始行。
bool parse_csv_records(const std::string& text, std::vector<CsvRecord>* out,
                       std::string* err, char delimiter = ',');

/// 一条 SQL 语句。
struct SqlStatement {
  SqlStatement() : line(0) {}
  SqlStatement(size_t line_, std::string sql_) : line(std::move(line_)), sql(std::move(sql_)) {}
  size_t line;
  std::string sql;
};

/// 按顶层分号切分 SQL 脚本。注释与字面量里的分号不切。
/// 返回 false 表示无法切分（当前实现不会失败，保留签名便于以后扩展）。
bool split_sql_statements(const std::string& script,
                          std::vector<SqlStatement>* out,
                          std::string* err);

class ImportService {
 public:
  ImportService(DbSession& sess, MetadataProvider& meta)
      : sess_(sess), meta_(meta) {}

  /// 把 CSV 文本导入 `schema.table`（内部按块解析，不保留整份行记录）。
  /// `job` 非空时更新进度并响应取消。
  ImportReport import_csv(const std::string& schema, const std::string& table,
                          const std::string& csv, const ImportOptions& opt,
                          ImportJob* job = nullptr);

  /// 把 CSV 文件导入 `schema.table`。文件按 `opt.chunk_bytes` 分块读取。
  ImportReport import_csv_file(const std::string& schema,
                               const std::string& table,
                               const std::string& path,
                               const ImportOptions& opt, ImportJob* job);

  /// 执行 SQL 脚本文本。
  ImportReport import_sql(const std::string& sql, const ImportOptions& opt,
                          ImportJob* job = nullptr);

  /// 执行 SQL 脚本文件（按块扫描，未结束的语句留到下一块）。
  ImportReport import_sql_file(const std::string& path,
                               const ImportOptions& opt, ImportJob* job);

  /// 把 JSON 文本（对象数组或 NDJSON / 连续对象流）导入 schema.table。
  /// `columns` 非空 = 显式目标列（缺失键导入 NULL，多余键忽略）；空 = 用
  /// 第一条记录的键作为列集合，后续记录缺键导入 NULL、出现列外键则记错跳过。
  /// 值映射：null→NULL，字符串原样，数字原文，布尔 true/false→"1"/"0"，
  /// 对象/数组→紧凑 JSON 文本。按 `chunk_bytes` 分块喂增量扫描器，按
  /// `batch_rows` 批量写入；dry_run / strict / max_rows / 进度 / 取消与 CSV 一致。
  ImportReport import_json(const std::string& schema, const std::string& table,
                           const std::string& json,
                           const std::vector<std::string>& columns,
                           const ImportOptions& opt, ImportJob* job = nullptr);

  /// 从文件流式导入 JSON（对象数组或 NDJSON/连续对象）。
  ImportReport import_json_file(const std::string& schema,
                                const std::string& table,
                                const std::string& path,
                                const std::vector<std::string>& columns,
                                const ImportOptions& opt, ImportJob* job);

  /// 把 XML 文本导入 schema.table。
  /// 支持两种行结构：
  ///   `<row><value column="x">v</value><value column="n" null="true"/></row>`
  ///   `<row><x>v</x><n null="true"/></row>`
  /// 以及 `<row a="1" b="2"/>` 属性行。空元素为 ""，null="true" 为 NULL。
  /// `columns` 非空 = 显式目标列（缺失→NULL、多余字段忽略）；空 = 用首行字段名。
  ImportReport import_xml(const std::string& schema, const std::string& table,
                          const std::string& xml,
                          const std::vector<std::string>& columns,
                          const ImportOptions& opt, ImportJob* job = nullptr);
  ImportReport import_xml_file(const std::string& schema,
                               const std::string& table,
                               const std::string& path,
                               const std::vector<std::string>& columns,
                               const ImportOptions& opt, ImportJob* job = nullptr);

  /// 把 dBase III DBF 二进制字节导入 schema.table（列名取 DBF 字段名，
  /// 大小写不敏感匹配表列；空数值/日期/逻辑值导入 NULL）。
  ImportReport import_dbf(const std::string& schema, const std::string& table,
                          const std::string& bytes,
                          const ImportOptions& opt, ImportJob* job = nullptr);

 private:
  DbSession& sess_;
  MetadataProvider& meta_;
};

}  // namespace uvcat
