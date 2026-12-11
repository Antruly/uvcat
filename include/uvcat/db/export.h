#pragma once
/**
 * 结果集导出 —— 对标 同类桌面工具的「导出为 CSV / JSON / SQL」。
 *
 * 设计要点：
 *   - 流式写出，不把整个结果集拼成一个大字符串
 *   - CSV 遵循 RFC 4180（引号转义、可选 BOM 给 Excel）
 *   - JSON 是数组对象形式，NULL 是 null
 */
#include <string>
#include <vector>

#include "uvcat/types.h"

namespace uvcat {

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
};

}  // namespace uvcat
