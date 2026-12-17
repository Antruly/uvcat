/**
 * 执行计划树解析 —— 原生计划 → 统一 ExplainNode 树。
 *
 * 这里的字段映射只按本机实测到的原生输出写，不猜没见过的字段：
 *   - MySQL 8.4 `EXPLAIN FORMAT=JSON`（query_block + cost_info）
 *   - MariaDB 11.8 `EXPLAIN FORMAT=JSON`（query_block + 平铺 cost /
 *     read_sorted_file / filesort / temporary_table；同一个 `backend()` 值
 *     "mysql"，所以两种形状在同一个解析器里兼容）
 *   - PostgreSQL 16 `EXPLAIN (FORMAT JSON)`（Plan / Plans）
 *   - SQLite 3.53 `EXPLAIN QUERY PLAN`（id, parent, notused, detail）
 *   - SQL Server 2022 `SET SHOWPLAN_ALL ON` 的行集
 *   - Oracle 19c `EXPLAIN PLAN` 后 `PLAN_TABLE` 的行集
 *
 * warnings 规则集中在文件顶部的 `kFactTexts` 表：解析器只往 `facts` 里
 * 记「命中了什么」（kind + 对象），文本与去重在这里统一生成。
 */
#include "uvcat/db/explain_tree.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

using json = nlohmann::json;

// ===========================================================================
// 通用小工具
// ===========================================================================

std::string lower_ascii(std::string s) {
  for (std::size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c >= 'A' && c <= 'Z') s[i] = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

std::string trim(const std::string& s) {
  std::size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

bool str_to_double(const std::string& s, double* out) {
  const std::string t = trim(s);
  if (t.empty()) return false;
  char* end = nullptr;
  const double v = std::strtod(t.c_str(), &end);
  if (end == t.c_str()) return false;
  *out = v;
  return true;
}

/// JSON 字段取数：兼容数字与字符串（MySQL 的 cost 全是 "7.60"）。
bool json_num(const json& obj, const char* key, double* out) {
  if (!obj.is_object()) return false;
  auto it = obj.find(key);
  if (it == obj.end() || it->is_null()) return false;
  if (it->is_number()) {
    try { *out = it->get<double>(); return true; } catch (...) { return false; }
  }
  if (it->is_string()) return str_to_double(it->get<std::string>(), out);
  return false;
}

std::string json_str(const json& obj, const char* key) {
  if (!obj.is_object()) return std::string();
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) return std::string();
  return it->get<std::string>();
}

void append_detail(std::string* d, const std::string& piece) {
  if (piece.empty()) return;
  if (!d->empty()) *d += " ";
  *d += piece;
}

/// 行集按列名（不区分大小写）建索引。
std::map<std::string, std::size_t> column_index(
    const std::vector<std::string>& columns) {
  std::map<std::string, std::size_t> m;
  for (std::size_t i = 0; i < columns.size(); ++i)
    m[lower_ascii(columns[i])] = i;
  return m;
}

std::string row_cell(const std::vector<std::string>& row,
                     const std::map<std::string, std::size_t>& idx,
                     const char* column) {
  auto it = idx.find(lower_ascii(column));
  if (it == idx.end() || it->second >= row.size()) return std::string();
  const std::string& v = row[it->second];
  return v == "\\N" ? std::string() : v;  // 驱动把 NULL 序列化成 \N
}

bool row_num(const std::vector<std::string>& row,
             const std::map<std::string, std::size_t>& idx,
             const char* column, double* out) {
  return str_to_double(row_cell(row, idx, column), out);
}

void collect_all(const ExplainNode& n, std::vector<const ExplainNode*>* out) {
  out->push_back(&n);
  for (std::size_t i = 0; i < n.children.size(); ++i)
    collect_all(n.children[i], out);
}

// ===========================================================================
// warnings 规则
//
// 解析器只记 facts：{kind, object}。kind 在这里映射成用户能看懂的一句话；
// object 是表名 / 节点名 / 原生 detail，按 with_object 决定是否拼在后面。
// 扩展：解析器 push 一条 fact + 在下表加一行。
// ===========================================================================

struct Fact {
  std::string kind;
  std::string object;
  double rows;        ///< 与该节点相关的估算行数（0 = 未知）
  Fact() : rows(0) {}
  Fact(const std::string& k, const std::string& o, double r)
      : kind(k), object(o), rows(r) {}
};

struct FactText {
  const char* kind;
  const char* text;    ///< nullptr = 直接把 object 当警告文本
  bool with_object;    ///< 拼接 ": <object>"
  double min_rows;     ///< >0 时只对估算行数达到它的节点报警（「大表」）
};

/// 全表扫描类的警告只对「大表」有意义：小表全扫是正确选择。
const double kLargeTableRows = 1000;

const FactText kFactTexts[] = {
    // MySQL / MariaDB
    {"filesort", "Using filesort（ORDER BY 缺少可用索引）", false, 0},
    {"temporary", "Using temporary（使用临时表）", false, 0},
    {"full_scan", "Full table scan on large table", true, kLargeTableRows},
    // PostgreSQL
    {"seq_scan", "Seq Scan on large table", true, kLargeTableRows},
    {"sort", "Sort", false, 0},
    {"nested_loop", "Nested Loop", false, 0},
    {"hash_join", "Hash Join", false, 0},
    // SQLite
    {"temp_btree", "USE TEMP B-TREE（排序/去重需要临时 B 树）", false, 0},
    {"correlated_subquery", "Correlated subquery", true, 0},
    // SQL Server
    {"table_scan", "Table Scan on large table", true, kLargeTableRows},
    {"clustered_scan", "Clustered Index Scan on large table", true,
     kLargeTableRows},
    {"key_lookup", "Key Lookup（需回表）", true, 0},
    {"hash_match", "Hash Match", false, 0},
    // Oracle
    {"full_scan_tab", "TABLE ACCESS FULL on large table", true,
     kLargeTableRows},
};

void emit_warnings(const std::vector<Fact>& facts,
                   std::vector<std::string>* out) {
  for (std::size_t i = 0; i < facts.size(); ++i) {
    const FactText* rule = nullptr;
    for (std::size_t k = 0; k < sizeof(kFactTexts) / sizeof(kFactTexts[0]); ++k) {
      if (facts[i].kind == kFactTexts[k].kind) { rule = &kFactTexts[k]; break; }
    }
    if (!rule) continue;
    if (rule->min_rows > 0 && facts[i].rows < rule->min_rows) continue;
    std::string msg;
    if (rule->text == nullptr) {
      msg = facts[i].object;
    } else {
      msg = rule->text;
      if (rule->with_object && !facts[i].object.empty())
        msg += ": " + facts[i].object;
    }
    if (msg.empty()) continue;
    if (std::find(out->begin(), out->end(), msg) == out->end())
      out->push_back(msg);
  }
}

/// 节点名命中时记一条 fact（PG / SQL Server / Oracle 这类按节点名命中的
/// 后端用）。`object_prefix` 非空时从 detail 里取 "prefix=value" 的值。
void fact_from_node_names(const ExplainNode& root, const char* node_name,
                          const char* kind, const char* object_prefix,
                          std::vector<Fact>* facts) {
  std::vector<const ExplainNode*> all;
  collect_all(root, &all);
  const std::string want = lower_ascii(node_name);
  for (std::size_t i = 0; i < all.size(); ++i) {
    if (lower_ascii(all[i]->node) != want) continue;
    Fact f;
    f.kind = kind;
    f.rows = all[i]->has_rows ? all[i]->rows : 0;
    if (object_prefix && *object_prefix) {
      const std::string key = std::string(object_prefix) + "=";
      const std::string& d = all[i]->detail;
      const std::size_t p = d.find(key);
      if (p != std::string::npos) {
        std::size_t e = d.find(' ', p + key.size());
        f.object = d.substr(p + key.size(), e == std::string::npos
                                              ? std::string::npos
                                              : e - p - key.size());
      }
    }
    facts->push_back(f);
  }
}

// ===========================================================================
// MySQL / MariaDB
// ===========================================================================

/// 成本优先级：cost_info.query_cost → prefix_cost → sort_cost；
/// MariaDB 没有 cost_info，用平铺的 `cost`。
bool mysql_cost(const json& obj, double* out) {
  if (obj.is_object() && obj.contains("cost_info") &&
      obj["cost_info"].is_object()) {
    const json& ci = obj["cost_info"];
    if (json_num(ci, "query_cost", out)) return true;
    if (json_num(ci, "prefix_cost", out)) return true;
    if (json_num(ci, "sort_cost", out)) return true;
  }
  return json_num(obj, "cost", out);  // MariaDB
}

/// 行数：MySQL 是 rows_examined_per_scan，MariaDB 是 rows。
bool mysql_rows(const json& obj, double* out) {
  if (json_num(obj, "rows_examined_per_scan", out)) return true;
  if (json_num(obj, "rows", out)) return true;
  return json_num(obj, "rows_produced_per_join", out);
}

ExplainNode mysql_wrapper_node(const std::string& key, const json& obj,
                               std::vector<Fact>* facts);
ExplainNode mysql_block_node(const json& qb, std::vector<Fact>* facts);

std::string mysql_wrapper_name(const std::string& key) {
  if (key == "ordering_operation") return "Ordering";
  if (key == "grouping_operation") return "Grouping";
  if (key == "duplicates_removal") return "Duplicate Removal";
  if (key == "union_result") return "Union Result";
  if (key == "filesort") return "Sort (filesort)";
  if (key == "read_sorted_file") return "Sort (read_sorted_file)";
  if (key == "temporary_table") return "Temporary Table";
  if (key == "materialized_from_subquery") return "Materialized Subquery";
  return key;
}

bool mysql_is_wrapper_key(const std::string& k) {
  static const char* kWrapperKeys[] = {
      "ordering_operation", "grouping_operation", "duplicates_removal",
      "union_result",       "filesort",           "read_sorted_file",
      "temporary_table",    "materialized_from_subquery"};
  for (std::size_t i = 0; i < sizeof(kWrapperKeys) / sizeof(kWrapperKeys[0]); ++i)
    if (k == kWrapperKeys[i]) return true;
  return false;
}

bool mysql_is_subquery_key(const std::string& k) {
  static const char* kSubqueryKeys[] = {
      "select_list_subqueries", "having_subqueries", "order_by_subqueries",
      "group_by_subqueries",    "update_value_subqueries", "attached_subqueries"};
  for (std::size_t i = 0; i < sizeof(kSubqueryKeys) / sizeof(kSubqueryKeys[0]); ++i)
    if (k == kSubqueryKeys[i]) return true;
  return false;
}

ExplainNode mysql_table_node(const json& t, std::vector<Fact>* facts) {
  ExplainNode n;
  if (!t.is_object()) { n.node = "Table"; return n; }

  const std::string table_name = json_str(t, "table_name");
  const std::string message = json_str(t, "message");
  if (!table_name.empty()) n.node = table_name;
  else if (!message.empty()) n.node = message;  // MariaDB: {"message":"No tables used"}
  else n.node = "Table";

  double v = 0;
  const bool has_cost = mysql_cost(t, &v);
  if (has_cost) { n.cost = v; n.has_cost = true; }
  if (mysql_rows(t, &v)) { n.rows = v; n.has_rows = true; }
  if (!has_cost && n.has_rows) {  // 任务要求：没有 cost_info 回退到扫描行数
    n.cost = n.rows;
    n.has_cost = true;
  }

  const std::string access = json_str(t, "access_type");
  if (!access.empty()) append_detail(&n.detail, "access=" + access);
  const std::string key = json_str(t, "key");
  if (!key.empty()) append_detail(&n.detail, "key=" + key);
  const std::string cond = json_str(t, "attached_condition");
  if (!cond.empty()) append_detail(&n.detail, "cond=" + cond);
  if (t.value("using_filesort", false)) {
    append_detail(&n.detail, "filesort");
    facts->push_back(Fact{"filesort", "", 0});
  }
  if (t.value("using_temporary_table", false)) {
    append_detail(&n.detail, "temporary table");
    facts->push_back(Fact{"temporary", "", 0});
  }

  if (access == "ALL" && !table_name.empty())
    facts->push_back(Fact{"full_scan", table_name, n.has_rows ? n.rows : 0});
  return n;
}

/// nested_loop 的一项：{"table": …}，或 MariaDB 的包装
/// {"read_sorted_file": {"filesort": …}}。
void mysql_append_group(const json& item, ExplainNode* parent,
                        std::vector<Fact>* facts) {
  if (!item.is_object()) return;
  if (item.contains("table") && item["table"].is_object()) {
    parent->children.push_back(mysql_table_node(item["table"], facts));
    return;
  }
  if (item.contains("query_block") && item["query_block"].is_object()) {
    parent->children.push_back(mysql_block_node(item["query_block"], facts));
    return;
  }
  for (auto it = item.begin(); it != item.end(); ++it) {
    if (!it.value().is_object()) continue;
    if (mysql_is_wrapper_key(it.key()))
      parent->children.push_back(
          mysql_wrapper_node(it.key(), it.value(), facts));
  }
}

/// 把 obj 下所有真正的执行子节点挂到 n 上。
void mysql_append_children(const json& obj, ExplainNode* n,
                           std::vector<Fact>* facts) {
  if (!obj.is_object()) return;
  if (obj.contains("table") && obj["table"].is_object())
    n->children.push_back(mysql_table_node(obj["table"], facts));
  if (obj.contains("nested_loop") && obj["nested_loop"].is_array()) {
    ExplainNode loop;
    loop.node = "Nested Loop";
    for (const auto& item : obj["nested_loop"])
      mysql_append_group(item, &loop, facts);
    // 只有一个表时不必多一层 Nested Loop
    if (loop.children.size() == 1) n->children.push_back(loop.children[0]);
    else if (!loop.children.empty()) n->children.push_back(loop);
  }
  if (obj.contains("query_block") && obj["query_block"].is_object())
    n->children.push_back(mysql_block_node(obj["query_block"], facts));
  if (obj.contains("query_specifications") &&
      obj["query_specifications"].is_array()) {
    for (const auto& spec : obj["query_specifications"])
      if (spec.is_object() && spec.contains("query_block"))
        n->children.push_back(mysql_block_node(spec["query_block"], facts));
  }
  for (auto it = obj.begin(); it != obj.end(); ++it) {
    if (mysql_is_wrapper_key(it.key()) && it.value().is_object())
      n->children.push_back(mysql_wrapper_node(it.key(), it.value(), facts));
    else if (mysql_is_subquery_key(it.key()) && it.value().is_array()) {
      for (const auto& sq : it.value())
        if (sq.is_object() && sq.contains("query_block"))
          n->children.push_back(mysql_block_node(sq["query_block"], facts));
    }
  }
}

ExplainNode mysql_wrapper_node(const std::string& key, const json& obj,
                               std::vector<Fact>* facts) {
  ExplainNode n;
  n.node = mysql_wrapper_name(key);

  double v = 0;
  if (mysql_cost(obj, &v)) { n.cost = v; n.has_cost = true; }
  if (mysql_rows(obj, &v)) { n.rows = v; n.has_rows = true; }

  const std::string sort_key = json_str(obj, "sort_key");
  if (!sort_key.empty()) append_detail(&n.detail, "sort_key=" + sort_key);
  if (obj.value("using_filesort", false)) {
    append_detail(&n.detail, "filesort");
    facts->push_back(Fact{"filesort", "", 0});
  }
  if (obj.value("using_temporary_table", false)) {
    append_detail(&n.detail, "temporary table");
    facts->push_back(Fact{"temporary", "", 0});
  }
  mysql_append_children(obj, &n, facts);
  return n;
}

ExplainNode mysql_block_node(const json& qb, std::vector<Fact>* facts) {
  ExplainNode n;
  n.node = "Query Block";
  if (qb.is_object() && qb.contains("select_id")) {
    const json& sid = qb["select_id"];
    n.detail = "select_id=" + (sid.is_string() ? sid.get<std::string>()
                                               : sid.dump());
  }

  double v = 0;
  if (mysql_cost(qb, &v)) { n.cost = v; n.has_cost = true; }
  if (mysql_rows(qb, &v)) { n.rows = v; n.has_rows = true; }

  mysql_append_children(qb, &n, facts);

  // {"message": "No tables used"} 这种：至少给一个可读节点
  if (n.children.empty() && qb.is_object()) {
    const std::string msg = json_str(qb, "message");
    if (!msg.empty()) {
      ExplainNode m;
      m.node = msg;
      n.children.push_back(std::move(m));
    }
  }
  return n;
}

// ===========================================================================
// PostgreSQL
// ===========================================================================

ExplainNode pg_plan_node(const json& plan, std::vector<Fact>* facts) {
  ExplainNode n;
  n.node = json_str(plan, "Node Type");
  if (n.node.empty()) n.node = "Plan";

  double v = 0;
  if (json_num(plan, "Total Cost", &v)) { n.cost = v; n.has_cost = true; }
  if (json_num(plan, "Plan Rows", &v)) { n.rows = v; n.has_rows = true; }

  std::string d;
  const std::string rel = json_str(plan, "Relation Name");
  const std::string alias = json_str(plan, "Alias");
  if (!rel.empty()) {
    append_detail(&d, "relation=" + rel);
    if (!alias.empty() && alias != rel) append_detail(&d, "alias=" + alias);
  }
  const std::string index = json_str(plan, "Index Name");
  if (!index.empty()) append_detail(&d, "index=" + index);
  const std::string join_type = json_str(plan, "Join Type");
  if (!join_type.empty()) append_detail(&d, "join=" + join_type);

  auto append_key = [&](const char* key, const char* label) {
    auto it = plan.find(key);
    if (it == plan.end()) return;
    if (it->is_string()) {
      const std::string s = it->get<std::string>();
      if (!s.empty()) append_detail(&d, std::string(label) + "=" + s);
    } else if (it->is_array()) {
      std::string joined;
      for (const auto& x : *it) {
        if (!x.is_string()) continue;
        if (!joined.empty()) joined += ", ";
        joined += x.get<std::string>();
      }
      if (!joined.empty()) append_detail(&d, std::string(label) + "=" + joined);
    }
  };
  append_key("Sort Key", "sort");
  append_key("Group Key", "group");
  append_key("Filter", "filter");
  append_key("Index Cond", "index_cond");
  append_key("Hash Cond", "hash_cond");
  append_key("Merge Cond", "merge_cond");
  append_key("Recheck Cond", "recheck_cond");
  n.detail = d;

  if (plan.contains("Plans") && plan["Plans"].is_array()) {
    for (const auto& child : plan["Plans"])
      if (child.is_object()) n.children.push_back(pg_plan_node(child, facts));
  }
  return n;
}

// ===========================================================================
// SQLite
// ===========================================================================

/// EXPLAIN QUERY PLAN 第三列（列名仍叫 `notused`）在 3.42+ 是每一步的
/// 估算成本，以 LogEst 编码（`OP_Explain` 的 P3 = WhereLoop.rRun）。这里用
/// SQLite 自己的 `sqlite3LogEstToInt` 公式还原成行数量级的数。
double sqlite_logest_to_int(long long x) {
  long long n = x % 10;
  const long long xx = x / 10;
  if (n >= 5) n -= 2;
  else if (n >= 1) n -= 1;
  if (xx > 60) return 9223372036854775807.0;
  const unsigned long long base = static_cast<unsigned long long>(n + 8);
  if (xx >= 3) return static_cast<double>(base << (xx - 3));
  return static_cast<double>(base >> (3 - xx));
}

std::string sqlite_table_of(const std::string& detail) {
  std::string rest = detail;
  if (rest.compare(0, 5, "SCAN ") == 0) rest = rest.substr(5);
  else if (rest.compare(0, 7, "SEARCH ") == 0) rest = rest.substr(7);
  else return std::string();
  std::size_t e = rest.find(" USING ");
  if (e == std::string::npos) e = rest.find(" (");
  return trim(rest.substr(0, e));
}

std::string sqlite_label(const std::string& detail) {
  const std::size_t p = detail.find(" USING ");
  return trim(p == std::string::npos ? detail : detail.substr(0, p));
}

bool sqlite_is_scan(const std::string& detail) {
  return detail.compare(0, 5, "SCAN ") == 0 ||
         detail.compare(0, 7, "SEARCH ") == 0;
}

/// 只有 `SCAN <table>` 是整表扫描；`SEARCH …` 都是按约束/索引定位，
/// 不算全表扫描（哪怕走的是范围条件）。
bool sqlite_is_full_scan(const std::string& detail) {
  return detail.compare(0, 5, "SCAN ") == 0 && detail != "SCAN CONSTANT ROW";
}

// ===========================================================================
// SQL Server
// ===========================================================================

/// Argument 形如 "OBJECT:([db].[dbo].[users_ex].[PK…] AS [u])"；取第 3 段
/// （表名）。取不到返回空。
std::string mssql_object_table(const std::string& argument) {
  const std::size_t p = argument.find("OBJECT:(");
  if (p == std::string::npos) return std::string();
  std::vector<std::string> parts;
  std::size_t i = p + 8;
  while (i < argument.size()) {
    if (argument[i] == '[') {
      const std::size_t e = argument.find(']', i + 1);
      if (e == std::string::npos) break;
      parts.push_back(argument.substr(i + 1, e - i - 1));
      i = e + 1;
    } else if (argument[i] == ')') {
      break;
    } else {
      ++i;
    }
  }
  return parts.size() >= 3 ? parts[2] : std::string();
}

ExplainNode mssql_build(
    std::size_t index,
    const std::multimap<std::string, std::size_t>& children,
    const std::vector<ExplainNode>& nodes,
    const std::vector<std::string>& node_ids) {
  ExplainNode n = nodes[index];
  auto range = children.equal_range(node_ids[index]);
  for (auto it = range.first; it != range.second; ++it) {
    if (it->second == index) continue;  // 防自环
    n.children.push_back(
        mssql_build(it->second, children, nodes, node_ids));
  }
  return n;
}

// ===========================================================================
// Oracle
// ===========================================================================

ExplainNode oracle_build(
    std::size_t index,
    const std::multimap<long long, std::size_t>& children,
    const std::vector<ExplainNode>& nodes,
    const std::vector<long long>& ids) {
  ExplainNode n = nodes[index];
  auto range = children.equal_range(ids[index]);
  for (auto it = range.first; it != range.second; ++it) {
    if (it->second == index) continue;  // 防自环
    n.children.push_back(
        oracle_build(it->second, children, nodes, ids));
  }
  return n;
}

}  // namespace

// ===========================================================================
// 对外接口
// ===========================================================================

ExplainTree explain_tree_from_mysql_json(const std::string& raw_json) {
  ExplainTree t;
  json doc;
  try {
    doc = json::parse(raw_json);
  } catch (const std::exception& e) {
    t.error = std::string("MySQL 计划不是合法 JSON: ") + e.what();
    return t;
  }
  if (!doc.is_object() || !doc.contains("query_block") ||
      !doc["query_block"].is_object()) {
    t.error = "MySQL 计划里没有 query_block";
    return t;
  }
  std::vector<Fact> facts;
  t.root = mysql_block_node(doc["query_block"], &facts);
  emit_warnings(facts, &t.warnings);
  t.ok = true;
  return t;
}

ExplainTree explain_tree_from_pg_json(const std::string& raw_json) {
  ExplainTree t;
  json doc;
  try {
    doc = json::parse(raw_json);
  } catch (const std::exception& e) {
    t.error = std::string("PostgreSQL 计划不是合法 JSON: ") + e.what();
    return t;
  }
  const json* plan = nullptr;
  if (doc.is_array()) {
    for (const auto& item : doc) {
      if (item.is_object() && item.contains("Plan") &&
          item["Plan"].is_object()) { plan = &item["Plan"]; break; }
    }
  } else if (doc.is_object() && doc.contains("Plan") &&
             doc["Plan"].is_object()) {
    plan = &doc["Plan"];
  }
  if (!plan) {
    t.error = "PostgreSQL 计划里没有 Plan 对象";
    return t;
  }
  std::vector<Fact> facts;
  t.root = pg_plan_node(*plan, &facts);

  fact_from_node_names(t.root, "Seq Scan", "seq_scan", "relation", &facts);
  fact_from_node_names(t.root, "Sort", "sort", nullptr, &facts);
  fact_from_node_names(t.root, "Nested Loop", "nested_loop", nullptr, &facts);
  fact_from_node_names(t.root, "Hash Join", "hash_join", nullptr, &facts);
  emit_warnings(facts, &t.warnings);
  t.ok = true;
  return t;
}

ExplainTree explain_tree_from_sqlite_rows(
    const std::vector<std::vector<std::string>>& rows) {
  ExplainTree t;
  if (rows.empty()) {
    t.error = "SQLite EXPLAIN QUERY PLAN 没有返回行";
    return t;
  }

  std::vector<ExplainNode> nodes;
  std::vector<long long> ids;
  std::vector<long long> parents;
  std::vector<Fact> facts;

  for (std::size_t i = 0; i < rows.size(); ++i) {
    const std::vector<std::string>& r = rows[i];
    if (r.size() < 4) continue;
    const std::string id_s = r[0] == "\\N" ? std::string() : r[0];
    const std::string parent_s = r[1] == "\\N" ? std::string() : r[1];
    const std::string cost_s = r[2] == "\\N" ? std::string() : r[2];
    const std::string detail = r[3] == "\\N" ? std::string() : r[3];

    ExplainNode n;
    n.node = sqlite_label(detail);
    if (n.node.empty()) n.node = detail.empty() ? "Step" : detail;
    n.detail = detail;

    double cost = 0;
    if (str_to_double(cost_s, &cost) && cost != 0) {
      n.cost = sqlite_logest_to_int(static_cast<long long>(cost));
      n.has_cost = true;
    }

    ids.push_back(id_s.empty() ? 0 : std::strtoll(id_s.c_str(), nullptr, 10));
    parents.push_back(parent_s.empty() ? 0
                                       : std::strtoll(parent_s.c_str(), nullptr, 10));
    nodes.push_back(n);
  }
  if (nodes.empty()) {
    t.error = "SQLite EXPLAIN QUERY PLAN 行格式不对（需要 4 列）";
    return t;
  }

  // parent → 子行。parent 指向某行的 id。
  std::multimap<long long, std::size_t> children;
  for (std::size_t i = 0; i < nodes.size(); ++i)
    children.insert(std::make_pair(parents[i], i));

  std::vector<std::size_t> top;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    if (parents[i] == 0 ||
        std::find(ids.begin(), ids.end(), parents[i]) == ids.end())
      top.push_back(i);
  }
  if (top.empty()) {
    t.error = "SQLite 计划缺少顶层节点";
    return t;
  }

  t.root.node = "Query Plan";

  // SQLite 的 EQP 是扁平的：同一层的多个 SCAN/SEARCH 是 JOIN 的循环步骤，
  // 但原生输出里没有 join 节点。为便于画树，把顶层连续的表访问归到一个
  // 合成的 Nested Loop 下（每步的 detail 原样保留）。其余顶层节点
  // （临时 B 树、子查询、协程）保持原结构。
  std::vector<std::size_t> scans, others;
  for (std::size_t k = 0; k < top.size(); ++k) {
    const std::size_t i = top[k];
    if (sqlite_is_scan(nodes[i].detail)) scans.push_back(i);
    else others.push_back(i);
  }

  if (scans.size() >= 2) {
    ExplainNode loop;
    loop.node = "Nested Loop";
    for (std::size_t k = 0; k < scans.size(); ++k)
      loop.children.push_back(oracle_build(scans[k], children, nodes, ids));
    t.root.children.push_back(loop);
    // 这里不记 nested_loop 警告：该节点是本实现为画树合成的，不是 SQLite
    // 原生输出。SQLite 的 EQP 没有 join 节点，报「Nested Loop」会误导。
  } else {
    for (std::size_t k = 0; k < scans.size(); ++k)
      t.root.children.push_back(oracle_build(scans[k], children, nodes, ids));
  }
  for (std::size_t k = 0; k < others.size(); ++k)
    t.root.children.push_back(oracle_build(others[k], children, nodes, ids));

  // warnings：按每步的 detail
  std::vector<const ExplainNode*> all;
  collect_all(t.root, &all);
  for (std::size_t i = 0; i < all.size(); ++i) {
    const std::string& d = all[i]->detail;
    if (sqlite_is_full_scan(d)) {
      const std::string table = sqlite_table_of(d);
      if (!table.empty())
        facts.push_back(Fact{"full_scan", table,
                             all[i]->has_rows ? all[i]->rows : 0});
    }
    if (d.find("USE TEMP B-TREE") != std::string::npos)
      facts.push_back(Fact{"temp_btree", d, 0});
    if (d.compare(0, 10, "CORRELATED") == 0)
      facts.push_back(Fact{"correlated_subquery", all[i]->node, 0});
  }

  // 根节点没有原生成本 / 行数（EQP 的根是合成的）。成本取各步的最大值：
  // 各步换算后的成本是「这一步每次执行的代价」，整条计划的量级由最贵一步
  // 决定，求和会把同一批行重复计几十次、失去意义。行数取最贵那一步的。
  double max_cost = 0;
  bool any = false;
  bool rows_set = false;
  for (std::size_t i = 0; i < all.size(); ++i) {
    if (!all[i]->has_cost) continue;
    if (!any || all[i]->cost > max_cost) {
      max_cost = all[i]->cost;
      if (all[i]->has_rows) { t.root.rows = all[i]->rows; rows_set = true; }
    }
    any = true;
  }
  if (any) {
    t.root.cost = max_cost;
    t.root.has_cost = true;
    if (rows_set) t.root.has_rows = true;
  }

  emit_warnings(facts, &t.warnings);
  t.ok = true;
  return t;
}

ExplainTree explain_tree_from_sqlserver_rows(
    const std::vector<std::string>& columns,
    const std::vector<std::vector<std::string>>& rows) {
  ExplainTree t;
  if (rows.empty()) {
    t.error = "SET SHOWPLAN_ALL 没有返回计划行";
    return t;
  }
  const std::map<std::string, std::size_t> idx = column_index(columns);

  std::vector<ExplainNode> nodes;
  std::vector<std::string> node_ids;
  std::vector<std::string> parent_ids;
  std::vector<Fact> facts;
  std::size_t root_index = rows.size();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const std::string node_id = row_cell(rows[i], idx, "NodeId");
    const std::string parent = row_cell(rows[i], idx, "Parent");
    std::string physical = row_cell(rows[i], idx, "PhysicalOp");
    const std::string type = row_cell(rows[i], idx, "Type");
    if (physical.empty()) physical = type.empty() ? "Statement" : type;

    ExplainNode n;
    n.node = physical;
    double v = 0;
    if (row_num(rows[i], idx, "TotalSubtreeCost", &v)) {
      n.cost = v; n.has_cost = true;
    }
    if (row_num(rows[i], idx, "EstimateRows", &v)) {
      n.rows = v; n.has_rows = true;
    }
    // 语句行（PhysicalOp 为空、Type 是 SELECT/INSERT…）的 Argument 只是
    // 语句编号，没有展示价值；只对真正的算子取 Argument。
    const std::string arg = row_cell(rows[i], idx, "Argument");
    if (!arg.empty() && !row_cell(rows[i], idx, "PhysicalOp").empty())
      n.detail = arg;
    const std::string warn = row_cell(rows[i], idx, "Warnings");
    if (!warn.empty()) append_detail(&n.detail, "warnings=" + warn);

    const std::string table = mssql_object_table(arg);
    const double nrows = n.has_rows ? n.rows : 0;
    if (physical == "Table Scan") facts.push_back(Fact{"table_scan", table, nrows});
    else if (physical == "Clustered Index Scan" || physical == "Index Scan")
      facts.push_back(Fact{"clustered_scan", table, nrows});
    else if (physical == "Sort") facts.push_back(Fact{"sort", "", 0});
    else if (physical == "Nested Loops") facts.push_back(Fact{"nested_loop", "", 0});
    else if (physical == "Hash Match") facts.push_back(Fact{"hash_match", "", 0});
    if (arg.find("Key Lookup") != std::string::npos)
      facts.push_back(Fact{"key_lookup", table, 0});

    if (parent == "0" && root_index == rows.size()) root_index = i;
    node_ids.push_back(node_id);
    parent_ids.push_back(parent);
    nodes.push_back(n);
  }
  if (root_index == rows.size()) root_index = 0;

  std::multimap<std::string, std::size_t> children;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    if (i == root_index) continue;
    children.insert(std::make_pair(parent_ids[i], i));
  }
  t.root = mssql_build(root_index, children, nodes, node_ids);

  // 语句行的 TotalSubtreeCost 可能为空；用第一个子节点的成本补上。
  if (!t.root.has_cost) {
    for (std::size_t i = 0; i < t.root.children.size(); ++i) {
      if (t.root.children[i].has_cost) {
        t.root.cost = t.root.children[i].cost;
        t.root.has_cost = true;
        break;
      }
    }
  }

  emit_warnings(facts, &t.warnings);
  t.ok = true;
  return t;
}

ExplainTree explain_tree_from_oracle_rows(
    const std::vector<std::string>& columns,
    const std::vector<std::vector<std::string>>& rows) {
  ExplainTree t;
  if (rows.empty()) {
    t.error = "PLAN_TABLE 没有返回计划行";
    return t;
  }
  const std::map<std::string, std::size_t> idx = column_index(columns);

  std::vector<ExplainNode> nodes;
  std::vector<long long> ids;
  std::vector<long long> parents;
  std::vector<Fact> facts;
  std::size_t root_index = rows.size();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    double id = 0;
    const long long id_v = row_num(rows[i], idx, "ID", &id)
                               ? static_cast<long long>(id) : -1;
    double parent = 0;
    const bool has_parent = row_num(rows[i], idx, "PARENT_ID", &parent);
    const long long parent_v = has_parent ? static_cast<long long>(parent) : -1;

    const std::string op = row_cell(rows[i], idx, "OPERATION");
    const std::string options = row_cell(rows[i], idx, "OPTIONS");
    ExplainNode n;
    n.node = op.empty() ? "Row" : op;
    if (!options.empty()) n.node += " " + options;

    double v = 0;
    if (row_num(rows[i], idx, "COST", &v)) { n.cost = v; n.has_cost = true; }
    if (row_num(rows[i], idx, "CARDINALITY", &v)) {
      n.rows = v; n.has_rows = true;
    }

    const std::string obj = row_cell(rows[i], idx, "OBJECT_NAME");
    const std::string obj_type = row_cell(rows[i], idx, "OBJECT_TYPE");
    std::string d;
    if (!obj.empty()) {
      d = "object=" + obj;
      if (!obj_type.empty()) d += " (" + obj_type + ")";
    }
    const std::string access = row_cell(rows[i], idx, "ACCESS_PREDICATES");
    if (!access.empty()) append_detail(&d, "access=" + access);
    const std::string filter = row_cell(rows[i], idx, "FILTER_PREDICATES");
    if (!filter.empty()) append_detail(&d, "filter=" + filter);
    n.detail = d;

    if (op == "TABLE ACCESS" && options == "FULL")
      facts.push_back(Fact{"full_scan_tab", obj, n.has_rows ? n.rows : 0});
    else if (op == "SORT") facts.push_back(Fact{"sort", "", 0});
    else if (op == "HASH JOIN") facts.push_back(Fact{"hash_join", "", 0});
    else if (op == "NESTED LOOPS") facts.push_back(Fact{"nested_loop", "", 0});

    if (parent_v < 0 && root_index == rows.size()) root_index = i;
    ids.push_back(id_v);
    parents.push_back(parent_v);
    nodes.push_back(n);
  }
  if (root_index == rows.size()) root_index = 0;

  std::multimap<long long, std::size_t> children;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    if (i == root_index) continue;
    children.insert(std::make_pair(parents[i], i));
  }
  t.root = oracle_build(root_index, children, nodes, ids);

  emit_warnings(facts, &t.warnings);
  t.ok = true;
  return t;
}

}  // namespace uvcat
