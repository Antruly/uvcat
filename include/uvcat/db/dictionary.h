#pragma once
/**
 * 数据字典（Data Dictionary）导出 —— 对标 Navicat 的「导出数据字典」。
 *
 * 把整个 schema 的结构整理成一份人类可读的文档：
 *   - 基表：列、索引、外键
 *   - 视图：定义
 *   - 存储过程 / 函数、触发器
 *
 * 输出格式支持 Markdown（默认）与自包含 HTML（内联 CSS，可直接用浏览器
 * 打开或打印成 PDF）。所有元数据都从各后端的 MetadataProvider 读取，
 * 所以 MySQL / MariaDB / PostgreSQL / SQLite / SQL Server / Oracle 通用；
 * Redis / MongoDB 没有关系元数据，如实回 unsupported。
 *
 * 容错：表列表拉取失败 → 整个请求失败（code:"failed"）；单张表的列 /
 * 索引 / 外键拉取失败 → 在该表小节里标注原因并继续，不因一张表的问题
 * 让整份字典无法导出。
 */
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

struct DictionaryOptions {
  std::string schema;        ///< 空 = 会话当前库
  std::string format = "markdown";  ///< "markdown" | "html"
  /// 只导出这些表/视图；空 = schema 内全部。写错名字会失败（not_found），
  /// 不静默忽略。
  std::vector<std::string> tables;
  bool include_views = true;
  bool include_routines = true;
  bool include_triggers = true;
  bool include_indexes = true;
  bool include_foreign_keys = true;
};

struct DictionaryResult {
  bool        ok = false;
  std::string code;      ///< unsupported / not_found / failed
  std::string error;
  std::string content;   ///< Markdown 或 HTML 全文
  std::string schema;
  std::string format;
  size_t      tables = 0;
  size_t      views = 0;
  size_t      routines = 0;
  size_t      triggers = 0;
  size_t      columns = 0;
  size_t      indexes = 0;
  size_t      foreign_keys = 0;
  uint64_t    bytes = 0;
  uint64_t    elapsed_ms = 0;
};

/// 生成数据字典文档。失败时 `code` 非空、`error` 为原因。
DictionaryResult build_dictionary(DbKind kind, DbSession& session,
                                  MetadataProvider& meta,
                                  const DictionaryOptions& opt);

}  // namespace uvcat
