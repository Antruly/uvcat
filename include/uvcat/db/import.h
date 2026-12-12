#include <utility>
#pragma once
/**
 * 导入 —— 把 CSV 文本或 SQL 脚本写进一张表。
 *
 * 设计要点
 * --------
 * 1. **CSV 一律参数化**：生成的 INSERT 只有列名与占位符，值全部走
 *    `DbSession::query(sql, params)`；NULL 写成 SQL 关键字 `NULL`（与
 *    `RowEditor::insert_row` 一致，绑定参数只有字符串形态，无法表达 NULL）。
 * 2. **不因一条坏行中断**：列数不匹配的行整行跳过并记入 `skipped`；
 *    返回值只保留前 5 条错误，避免一个坏文件撑爆响应。
 * 3. **分批提交**：`commit_batch` 条 INSERT 一个事务。批内任一语句失败时
 *    回滚并逐条重放该批（PostgreSQL 的事务在错误后会进入 aborted 状态，
 *    必须回滚才能继续）。
 * 4. **SQL 脚本切分**：只认顶层分号；字符串字面量、带引号标识符、
 *    `--` / `#` 行注释与块注释里的分号不参与切分。
 * 5. `max_rows` 是硬上限：超过时整次导入直接失败（在写任何一行之前判定），
 *    不做静默截断。
 */
#include <cstdint>
#include <functional>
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
  bool   has_header = true;      ///< CSV 第一行是否列名
  bool   null_as_empty = false;  ///< 未加引号的空字段是否按空串导入（默认 NULL）
  size_t commit_batch = 500;     ///< 每 N 行提交一次；0 = 整次导入一个事务
  bool   dry_run = false;        ///< 只解析/校验，不写库
  size_t max_rows = 100000;      ///< 行数（SQL 为语句数）硬上限；0 = 不限
  bool   stop_on_error = true;   ///< SQL 导入遇错是否停止

  /// SQL 导入时每条语句执行完的回调（用于记录查询历史）。
  /// 只在实际执行时触发：`dry_run` 不触发；CSV 导入不触发。
  std::function<void(const StatementOutcome&)> on_statement;
};

struct ImportReport {
  bool     ok = false;
  size_t   rows = 0;             ///< 成功的行数（SQL 为成功语句数；dry_run 为待写入数）
  size_t   skipped = 0;          ///< 跳过的行数（列数不匹配或写库失败）
  uint64_t elapsed_ms = 0;
  std::vector<ImportError> errors;   ///< 最多 5 条
  size_t   statements = 0;       ///< SQL：脚本里切出的语句总数
  size_t   executed = 0;         ///< SQL：成功执行的语句数
  size_t   failed = 0;           ///< SQL：失败语句数
  std::string first_error;       ///< SQL：第一条失败原因
  std::string error;             ///< 致命错误（非空表示整次导入未完成）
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
                       std::string* err);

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

  /// 把 CSV 文本导入 `schema.table`。
  ImportReport import_csv(const std::string& schema, const std::string& table,
                          const std::string& csv, const ImportOptions& opt);

  /// 执行 SQL 脚本。
  ImportReport import_sql(const std::string& sql, const ImportOptions& opt);

 private:
  DbSession& sess_;
  MetadataProvider& meta_;
};

}  // namespace uvcat
