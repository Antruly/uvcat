#pragma once
/**
 * 执行计划树 —— 把各家原生计划解析成同一个结构，供前端画执行计划面板。
 *
 * 设计
 * ----
 * 解析函数是**纯函数**（字符串 / 行集 → ExplainNode 树），不碰数据库：
 *   - `explain_tree_from_mysql_json`   ← `EXPLAIN FORMAT=JSON`
 *   - `explain_tree_from_pg_json`      ← `EXPLAIN (FORMAT JSON)`
 *   - `explain_tree_from_sqlite_rows`  ← `EXPLAIN QUERY PLAN`（id/parent/detail）
 *   - `explain_tree_from_sqlserver_rows` ← `SET SHOWPLAN_ALL ON` 的行集
 *   - `explain_tree_from_oracle_rows`  ← `EXPLAIN PLAN` 后 `PLAN_TABLE` 的行集
 *
 * 各函数的字段映射只按本机实测到的原生输出写（MySQL 8.4 / PG 16 /
 * SQLite 3.53 / SQL Server 2022 / Oracle 19c），没见过的字段一概不用。
 *
 * warnings 规则集中在本文件实现里的一张关键词表，按后端匹配节点名与
 * detail；新增规则只改那张表。
 *
 * 取数（执行 EXPLAIN / 读取 PLAN_TABLE）在 `ExtrasService::explain_tree`。
 */
#include <string>
#include <vector>

namespace uvcat {

struct ExplainNode {
  std::string node;           ///< 节点名
  bool has_cost = false;      ///< cost 是否有值
  double cost = 0;            ///< 估算成本（各家口径不同，仅同一次计划内可比）
  bool has_rows = false;      ///< rows 是否有值
  double rows = 0;            ///< 估算行数
  std::string detail;         ///< 索引名 / 谓词 / 排序键等补充说明
  std::vector<ExplainNode> children;  ///< 子节点（引擎执行顺序）
};

struct ExplainTree {
  bool ok = false;
  std::string code;           ///< "UNSUPPORTED" 或空
  std::string error;
  ExplainNode root;
  std::vector<std::string> warnings;
};

/// MySQL `EXPLAIN FORMAT=JSON` 的 `query_block` → 树。
/// 成本优先 `cost_info.query_cost`，其次 `prefix_cost` / `sort_cost`，
/// 最后回退到每个表节点的 `rows_examined_per_scan`。
ExplainTree explain_tree_from_mysql_json(const std::string& raw_json);

/// PostgreSQL `EXPLAIN (FORMAT JSON)` 的 `Plan` 对象 → 树。
/// 成本取 `Total Cost`，行数取 `Plan Rows`。
ExplainTree explain_tree_from_pg_json(const std::string& raw_json);

/// SQLite `EXPLAIN QUERY PLAN` 的行（id, parent, notused, detail）→ 树。
/// EQP 本身是扁平的：按 `parent` 组装父子关系，顶层多行挂到合成的
/// `Query Plan` 根节点下。第三列在 3.42+ 是每步估算成本的 LogEst 值，
/// 用 SQLite 的 `sqlite3LogEstToInt` 公式换算后放入 `cost`。
ExplainTree explain_tree_from_sqlite_rows(
    const std::vector<std::vector<std::string>>& rows);

/// SQL Server `SET SHOWPLAN_ALL ON` 的行集 → 树。
/// 列按名字取（StmtText/NodeId/Parent/PhysicalOp/Argument/EstimateRows/
/// EstimateCPU/EstimateIO/TotalSubtreeCost）；只取 `Parent == 0` 的
/// 语句根节点，按 NodeId/Parent 组树。
ExplainTree explain_tree_from_sqlserver_rows(
    const std::vector<std::string>& columns,
    const std::vector<std::vector<std::string>>& rows);

/// Oracle `EXPLAIN PLAN` 后从 `PLAN_TABLE` 读出的行 → 树。
/// 列按名字取（ID/PARENT_ID/OPERATION/OPTIONS/OBJECT_NAME/OBJECT_TYPE/
/// COST/CARDINALITY/ACCESS_PREDICATES/FILTER_PREDICATES）。
ExplainTree explain_tree_from_oracle_rows(
    const std::vector<std::string>& columns,
    const std::vector<std::vector<std::string>>& rows);

}  // namespace uvcat
