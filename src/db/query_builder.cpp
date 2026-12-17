/**
 * 查询构建器实现 —— 见 include/uvcat/db/query_builder.h。
 */
#include "uvcat/db/query_builder.h"

#include <cctype>
#include <set>
#include <sstream>

namespace uvcat {

namespace {

std::string upper_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
  return s;
}

/// 列/表引用：`alias.col` / `col` / `*` / `alias.*` / `schema.table.col`。
/// 带别名前缀时校验别名存在（避免拼出打到别的表的列）。
bool format_ref(MetadataProvider& meta, const std::string& ref,
                const std::set<std::string>& aliases, std::string* out,
                std::string* err) {
  if (ref.empty()) {
    if (err) *err = "引用不能为空";
    return false;
  }
  if (ref == "*") {
    *out = "*";
    return true;
  }
  std::vector<std::string> parts;
  size_t start = 0;
  while (true) {
    const size_t dot = ref.find('.', start);
    if (dot == std::string::npos) {
      parts.push_back(ref.substr(start));
      break;
    }
    parts.push_back(ref.substr(start, dot - start));
    start = dot + 1;
  }
  for (const auto& p : parts) {
    if (p.empty()) {
      if (err) *err = "非法引用: " + ref;
      return false;
    }
  }
  if (parts.size() == 2 && !aliases.empty()) {
    if (aliases.find(parts[0]) == aliases.end()) {
      if (err) *err = "未知表别名: " + parts[0];
      return false;
    }
  }
  std::string o;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i) o += ".";
    if (parts[i] == "*") o += "*";
    else o += meta.quote_ident(parts[i]);
  }
  *out = o;
  return true;
}

std::string format_value(MetadataProvider& meta, DbKind kind,
                         const QueryBuildValue& v, bool* ok, std::string* err) {
  switch (v.type) {
    case QueryBuildValue::String:
      return meta.quote_literal(v.text);
    case QueryBuildValue::Number: {
      // 只允许数字字面量（含符号/小数点/指数），不接受 SQL 片段
      if (v.text.empty()) { *ok = false; if (err) *err = "数字值不能为空"; return {}; }
      for (char c : v.text) {
        const bool good = (c >= '0' && c <= '9') || c == '-' || c == '+' ||
                          c == '.' || c == 'e' || c == 'E';
        if (!good) {
          *ok = false;
          if (err) *err = "非法数字字面量: " + v.text;
          return {};
        }
      }
      return v.text;
    }
    case QueryBuildValue::Bool:
      if (kind == DbKind::PostgreSQL || kind == DbKind::MySQL ||
          kind == DbKind::MariaDB) {
        const std::string low = [&]() {
          std::string x = v.text;
          for (char& c : x)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
          return x;
        }();
        return (low == "1" || low == "true") ? "TRUE" : "FALSE";
      }
      return (v.text == "1" || v.text == "true" || v.text == "TRUE") ? "1"
                                                                     : "0";
    case QueryBuildValue::Null:
      return "NULL";
  }
  return "NULL";
}

bool format_condition(MetadataProvider& meta, DbKind kind,
                      const QueryBuildCondition& c,
                      const std::set<std::string>& aliases, std::string* out,
                      std::string* err) {
  std::string col;
  if (!format_ref(meta, c.column, aliases, &col, err)) return false;
  std::string op = upper_ascii(c.op);
  if (!c.compare_to.empty()) {
    static const char* kCmp[] = {"=", "!=", "<>", "<", "<=", ">", ">="};
    bool okop = false;
    for (const char* x : kCmp) if (op == x) okop = true;
    if (!okop) {
      if (err) *err = "列比较只支持 = != <> < <= > >=，收到: " + c.op;
      return false;
    }
    std::string rhs;
    if (!format_ref(meta, c.compare_to, aliases, &rhs, err)) return false;
    *out = col + " " + op + " " + rhs;
    return true;
  }
  if (op == "IS NULL" || op == "IS NOT NULL") {
    *out = col + " " + op;
    return true;
  }
  if (op == "IN" || op == "NOT IN") {
    if (c.values.empty()) {
      if (err) *err = op + " 需要非空 values";
      return false;
    }
    bool ok = true;
    std::string inner;
    for (size_t i = 0; i < c.values.size(); ++i) {
      if (i) inner += ", ";
      const std::string lit = format_value(meta, kind, c.values[i], &ok, err);
      if (!ok) return false;
      inner += lit;
    }
    *out = col + " " + op + " (" + inner + ")";
    return true;
  }
  if (op == "BETWEEN") {
    if (c.values.size() != 2) {
      if (err) *err = "BETWEEN 需要两个值";
      return false;
    }
    bool ok = true;
    const std::string a = format_value(meta, kind, c.values[0], &ok, err);
    if (!ok) return false;
    const std::string b = format_value(meta, kind, c.values[1], &ok, err);
    if (!ok) return false;
    *out = col + " BETWEEN " + a + " AND " + b;
    return true;
  }
  static const char* kOps[] = {"=", "!=", "<>", "<", "<=", ">", ">=", "LIKE",
                               "NOT LIKE"};
  bool okop = false;
  for (const char* x : kOps) if (op == x) okop = true;
  if (!okop) {
    if (err) *err = "不支持的操作符: " + c.op;
    return false;
  }
  if (c.value.type == QueryBuildValue::Null) {
    if (err) *err = "NULL 只能用 IS NULL / IS NOT NULL";
    return false;
  }
  bool ok = true;
  const std::string lit = format_value(meta, kind, c.value, &ok, err);
  if (!ok) return false;
  *out = col + " " + op + " " + lit;
  return true;
}

std::string table_ref(MetadataProvider& meta, const std::string& schema,
                      const QueryBuildTable& t, std::string* alias_out) {
  const std::string s = t.schema.empty() ? schema : t.schema;
  std::string o;
  if (!s.empty()) o += meta.quote_ident(s) + ".";
  o += meta.quote_ident(t.table);
  const std::string alias = t.alias.empty() ? t.table : t.alias;
  o += " " + meta.quote_ident(alias);
  if (alias_out) *alias_out = alias;
  return o;
}

}  // namespace

bool build_query_sql(DbKind kind, MetadataProvider& meta,
                     const QueryBuildOptions& opt, std::string* sql,
                     std::string* err) {
  auto fail = [err](const std::string& msg) {
    if (err) *err = msg;
    return false;
  };
  if (opt.tables.empty()) return fail("tables 不能为空（至少需要一个表）");
  if (opt.limit > 1000000 || opt.offset > 1000000) {
    return fail("limit / offset 不能超过 1000000");
  }
  if (opt.offset > 0 && opt.limit == 0) {
    return fail("offset > 0 时必须同时给出 limit");
  }
  if (kind == DbKind::SQLServer && opt.offset > 0 && opt.order_by.empty()) {
    return fail("SQL Server 的 OFFSET 分页需要 ORDER BY");
  }

  std::set<std::string> aliases;
  std::ostringstream from;
  for (size_t i = 0; i < opt.tables.size(); ++i) {
    std::string alias;
    const std::string tref = table_ref(meta, opt.schema, opt.tables[i], &alias);
    if (!aliases.insert(alias).second) {
      return fail("表别名重复: " + alias);
    }
    if (i == 0) {
      from << " FROM " << tref;
    } else {
      from << ", " << tref;  // 未指定 JOIN 的多表（笛卡尔/逗号连接）
    }
  }
  for (const auto& j : opt.joins) {
    std::string alias;
    const std::string tref = table_ref(meta, opt.schema, j.table, &alias);
    if (!aliases.insert(alias).second) {
      return fail("表别名重复: " + alias);
    }
    const std::string jt = upper_ascii(j.type);
    if (jt != "INNER" && jt != "LEFT" && jt != "RIGHT" && jt != "FULL" &&
        jt != "CROSS") {
      return fail("不支持的 JOIN 类型: " + j.type);
    }
    if (jt == "CROSS") {
      from << " CROSS JOIN " << tref;
      continue;
    }
    if (j.on.empty()) return fail(jt + " JOIN 需要 ON 条件");
    std::string ons;
    for (size_t k = 0; k < j.on.size(); ++k) {
      const auto& o = j.on[k];
      std::string l, r;
      if (!format_ref(meta, o.left, aliases, &l, err)) return false;
      if (!format_ref(meta, o.right, aliases, &r, err)) return false;
      const std::string op = upper_ascii(o.op);
      static const char* kCmp[] = {"=", "!=", "<>", "<", "<=", ">", ">="};
      bool okop = false;
      for (const char* x : kCmp) if (op == x) okop = true;
      if (!okop) return fail("JOIN ON 不支持的操作符: " + o.op);
      if (k) ons += " AND ";
      ons += l + " " + op + " " + r;
    }
    if (jt == "INNER") from << " JOIN ";
    else from << " " << jt << " JOIN ";
    from << tref << " ON " << ons;
  }

  std::ostringstream sel;
  if (opt.columns.empty()) {
    sel << "*";
  } else {
    static const char* kFns[] = {"COUNT", "SUM", "AVG", "MIN", "MAX"};
    for (size_t i = 0; i < opt.columns.size(); ++i) {
      const auto& c = opt.columns[i];
      if (i) sel << ", ";
      std::string item;
      if (!c.function.empty()) {
        const std::string fn = upper_ascii(c.function);
        bool okfn = false;
        for (const char* x : kFns) if (fn == x) okfn = true;
        if (!okfn) return fail("未知聚合函数: " + c.function + "（支持 COUNT/SUM/AVG/MIN/MAX）");
        std::string cref;
        // 列引用由 table + column 拼出（table 可为别名）
        std::string full = c.column;
        if (!c.table.empty()) full = c.table + "." + c.column;
        if (full.empty()) return fail("聚合函数需要 column");
        if (!format_ref(meta, full, aliases, &cref, err)) return false;
        item = fn + "(" + (c.distinct ? "DISTINCT " : "") + cref + ")";
      } else {
        if (c.column.empty()) return fail("列需要 column 或 function");
        std::string full = c.column;
        if (!c.table.empty()) full = c.table + "." + c.column;
        if (!format_ref(meta, full, aliases, &item, err)) return false;
      }
      if (!c.alias.empty()) item += " AS " + meta.quote_ident(c.alias);
      sel << item;
    }
  }

  std::ostringstream q;
  q << "SELECT ";
  if (opt.distinct) q << "DISTINCT ";
  if (kind == DbKind::SQLServer && opt.offset == 0 && opt.limit > 0) {
    q << "TOP (" << opt.limit << ") ";
  }
  q << sel.str() << from.str();

  if (!opt.where.empty()) {
    std::string ws;
    for (size_t i = 0; i < opt.where.size(); ++i) {
      std::string one;
      if (!format_condition(meta, kind, opt.where[i], aliases, &one, err))
        return false;
      if (i) ws += " AND ";
      ws += one;
    }
    q << " WHERE " << ws;
  }
  if (!opt.group_by.empty()) {
    q << " GROUP BY ";
    for (size_t i = 0; i < opt.group_by.size(); ++i) {
      std::string r;
      if (!format_ref(meta, opt.group_by[i], aliases, &r, err)) return false;
      if (i) q << ", ";
      q << r;
    }
  }
  if (!opt.having.empty()) {
    std::string hs;
    for (size_t i = 0; i < opt.having.size(); ++i) {
      std::string one;
      if (!format_condition(meta, kind, opt.having[i], aliases, &one, err))
        return false;
      if (i) hs += " AND ";
      hs += one;
    }
    q << " HAVING " << hs;
  }
  if (!opt.order_by.empty()) {
    q << " ORDER BY ";
    for (size_t i = 0; i < opt.order_by.size(); ++i) {
      const auto& ob = opt.order_by[i];
      std::string r;
      if (!format_ref(meta, ob.column, aliases, &r, err)) return false;
      const std::string dir = upper_ascii(ob.dir.empty() ? "ASC" : ob.dir);
      if (dir != "ASC" && dir != "DESC") {
        return fail("order_by dir 只支持 ASC / DESC: " + ob.dir);
      }
      if (i) q << ", ";
      q << r << " " << dir;
    }
  }

  std::string out = q.str();
  if (kind == DbKind::SQLServer) {
    if (opt.offset > 0) {
      out += " OFFSET " + std::to_string(opt.offset) + " ROWS FETCH NEXT " +
             std::to_string(opt.limit) + " ROWS ONLY";
    }
  } else if (kind == DbKind::Oracle) {
    if (opt.offset > 0) {
      out += " OFFSET " + std::to_string(opt.offset) + " ROWS";
      if (opt.limit > 0)
        out += " FETCH NEXT " + std::to_string(opt.limit) + " ROWS ONLY";
    } else if (opt.limit > 0) {
      out = "SELECT * FROM (" + out + ") uv_qb WHERE ROWNUM <= " +
            std::to_string(opt.limit);
    }
  } else {
    if (opt.limit > 0) out += " LIMIT " + std::to_string(opt.limit);
    if (opt.offset > 0) out += " OFFSET " + std::to_string(opt.offset);
  }
  *sql = out;
  return true;
}

}  // namespace uvcat
