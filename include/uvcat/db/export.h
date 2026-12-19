#pragma once
/**
 * 结果集导出 —— 对标 参考实现的「导出为 CSV / JSON / SQL」。
 *
 * 设计要点：
 *   - 流式写出，不把整个结果集拼成一个大字符串
 *   - CSV 遵循 RFC 4180（引号转义、可选 BOM 给 Excel）
 *   - JSON 是数组对象形式，NULL 是 null
 *   - 大结果集走分页读取 + 按批写出（`export_stream` / `export_to_file`）
 */
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "uvcat/types.h"
#include "uvcat/db/job_control.h"

namespace uvcat {

class DbSession;

struct ExportOptions {
  /// CSV 是否加 UTF-8 BOM（Excel 打开中文不乱码）
  bool csv_bom = true;
  /// CSV 分隔符
  char csv_delimiter = ',';
  /// CSV 换行符
  std::string csv_newline = "\r\n";
  /// NULL 在文本格式里的表示
  std::string null_text = "";
  /// 每批写盘的行数
  size_t batch_rows = 1000;
};

/// 每生成一批字节就调用一次写出回调；返回 false 表示下游写失败。
typedef std::function<bool(const char*, size_t)> ExportWriteSink;

struct ExportStreamOptions {
  /// 写出格式：csv / json / sql / xml（txt/tsv 由调用方折算成 csv + tab 分隔）
  std::string format = "csv";
  ExportOptions export_opt;
  std::string schema;
  std::string table;
  /// 最多导出多少行（0 = 不限）；超出部分触发截断并置 `truncated`。
  size_t max_rows = 0;
  /// 硬上限：实际结果行数超过它就中止并置 `limit_exceeded`（0 = 不限制）。
  size_t reject_rows = 0;
  /// 硬上限：已经生成的字节数超过它就中止并置 `limit_exceeded`（0 = 不限制）。
  uint64_t reject_bytes = 0;
  /// 可选：逐单元格脱敏回调 (列下标, 列名, 原值) -> 新值；NULL("\\N") 不回调。
  std::function<std::string(size_t, const std::string&, const std::string&)> mask_cell;
  /// 详细进度回调（阶段 / 行 / 字节）
  std::function<void(const TaskProgress&)> on_progress;
  /// 协作式暂停/取消控制（可为空）
  std::shared_ptr<JobControl> control;
};

struct ExportStreamResult {
  bool ok = false;
  bool limit_exceeded = false;
  bool truncated = false;
  bool cancelled = false;
  std::string error;
  size_t rows = 0;
  uint64_t bytes = 0;
  std::vector<ColumnMeta> columns;
};

class ResultExporter {
 public:
  /// 导出为 CSV 文本（返回完整内容；大数据集请用流式版）
  static std::string to_csv(const ResultSet& rs, const ExportOptions& opt = {});

  /// 导出为 JSON 数组
  static std::string to_json(const ResultSet& rs);

  /// 导出为 SQL INSERT 语句
  static std::string to_sql_inserts(const ResultSet& rs,
                                    const std::string& schema,
                                    const std::string& table);

  /// 导出为 XML（<result><columns>…<rows><row><value column="..">…；
  /// NULL 写作 null="true" 属性）。
  static std::string to_xml(const ResultSet& rs);

  /// 流式导出：优先用后端分页（`build_page_sql`）按 `batch_rows` 行一批读取，
  /// 每批生成后交给 `sink`；不把整表读进内存。后端不支持分页时退回一次性
  /// 查询、再按批生成写出（兼容原有行为）。
  static ExportStreamResult export_stream(
      DbSession& sess, DbKind kind, const std::string& sql,
      const std::vector<std::string>& params,
      const ExportStreamOptions& opt, const ExportWriteSink& sink);

  /// 流式导出到文件：64 KiB 输出缓冲，逐批 `write` 并在每批后 `flush`。
  /// 失败时关闭并删除目标文件，不留下半截导出文件。
  static ExportStreamResult export_to_file(
      DbSession& sess, DbKind kind, const std::string& sql,
      const std::vector<std::string>& params,
      const ExportStreamOptions& opt, const std::string& path);
};

}  // namespace uvcat
