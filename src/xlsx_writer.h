#pragma once
/**
 * 最小 XLSX 打包器 —— 不依赖第三方库。
 *
 * `.xlsx` 本质是一个 zip，里面放几份固定名字的 XML。这里只实现单表单
 * 工作簿所需的最小子集：
 *
 *   [Content_Types].xml
 *   _rels/.rels
 *   xl/workbook.xml
 *   xl/_rels/workbook.xml.rels
 *   xl/styles.xml
 *   xl/worksheets/sheet1.xml
 *
 * 设计要点：
 *   - **流式写**：sheet XML 按行生成、按批写进 zip 条目，不会把整张表拼成
 *     一个大字符串；zip 条目用 data descriptor（本地头里 CRC/长度写 0），
 *     所以也不必先知道内容有多长。
 *   - zip 压缩用仓库已经链接的 zlib（raw deflate）。
 *   - 单元格：数字右对齐、文本左对齐、NULL（`"\N"`，与 ResultSet 约定一致）
 *     留空；文本超过 32767 个字符时截断并记一条 warning。
 *   - XML 只转义 `& < >` 与控制字符；中文按 UTF-8 原文写，不做实体转义。
 *   - 首行是表头并冻结（`<pane ySplit="1" topLeftCell="A2" state="frozen"/>`）。
 */
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "uvcat/types.h"

namespace uvcat {

struct XlsxWriteOptions {
  /// 工作表名；空串用 "Sheet1"。非法字符会被替换，长度截到 31 字节。
  std::string sheet_name = "Sheet1";
  /// 只导出这些列（`ResultSet::columns` 的下标）。空表示全部列。
  std::vector<size_t> projection;
  /// 最多写多少行数据；0 表示不额外限制（调用方通常已经按 limit 截过）。
  size_t limit = 0;
  /// 每批生成多少行的 XML 再交给 zip 压缩器，限制峰值内存。
  size_t batch_rows = 1000;
  /// zlib 压缩级别（1..9）；1 最快，6 是默认。
  int compression_level = 6;
  /// 每批写完后回调（已写数据行数）；返回 false 表示取消/暂停中断。
  std::function<bool(size_t)> on_batch;
};

struct XlsxWriteReport {
  bool ok = false;
  std::string error;
  size_t rows = 0;              ///< 实际写出的数据行数（不含表头）
  size_t columns = 0;
  size_t truncated_cells = 0;   ///< 因超过 32767 字符被截断的单元格数
  /// 最多保留 5 条，避免一个坏列刷出成千上万条
  std::vector<std::string> warnings;
};

class XlsxWriter {
 public:
  /// 把一个结果集写成单表 XLSX 文件。
  /// @param path 目标文件路径（调用方负责创建临时文件/清理）
  static bool write_result(const ResultSet& rs, const std::string& path,
                           const XlsxWriteOptions& opt,
                           XlsxWriteReport* report);
};

}  // namespace uvcat
