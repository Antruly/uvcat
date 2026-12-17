#pragma once
/**
 * SQL 自动补全（对标 Navicat Query Editor → Code Completion 的后端接口）。
 *
 * `POST /api/complete` 调用 `complete_sql()`：给定 schema、SQL 文本与光标
 * 字节偏移，按上下文补全：
 *   - 表/视图上下文：FROM / JOIN / INTO / UPDATE 之后 → 表与视图名；
 *   - 列上下文：SELECT / WHERE / ON / SET / ORDER BY 等，已引用表时 → 这些
 *     表的列（带类型 detail），并附带关键字；
 *   - 点号上下文：`alias.` / `table.` → 该表列；`schema.` → 该 schema 的表/视图；
 *   - 例程上下文：CALL / EXEC 之后 → 存储过程/函数名；
 *   - 其它（空 SQL 或未知位置）→ SQL 关键字与内置函数名；
 *   - 前缀按大小写不敏感 starts-with 过滤，结果稳定排序并可 limit 截断。
 *
 * 解析器是轻量的词法扫描（跳过字符串常量/注释、支持 `"x"`/`[x]`/`` `x` ``
 * 引用标识符），用来识别 FROM/JOIN/UPDATE/INTO 的表与别名、最后一个关键字；
 * 不追求完整 SQL 语法，只服务补全场景。
 */
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"

namespace uvcat {

struct CompletionItem {
  std::string text;
  std::string kind;    ///< table / view / column / routine / keyword / function / schema
  std::string detail;  ///< 列类型或其它提示，可为空
};

struct CompleteOptions {
  std::string schema;
  std::string sql;
  int cursor = -1;   ///< 字节偏移；-1 = 末尾
  int limit = 20;    ///< 0 用默认 20；>200 截到 200
};

struct CompleteResult {
  bool ok = false;
  std::string error;
  std::string context;    ///< table / column / routine / keyword
  std::string prefix;
  std::string qualifier;
  std::vector<CompletionItem> items;
  bool truncated = false;
};

/// 纯元数据驱动的 SQL 补全（同步执行，由路由放入工作线程）。
bool complete_sql(MetadataProvider& meta, const CompleteOptions& opt,
                  CompleteResult* out);

}  // namespace uvcat
