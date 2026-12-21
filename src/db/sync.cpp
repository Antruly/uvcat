#include "uvcat/db/sync.h"
#include "uvcat/db/type_map.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace uvcat {

namespace {

std::string lower_s(const std::string& s) {
  std::string o = s;
  for (char& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return o;
}

bool ieq(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  return true;
}


std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}

/// 跳过 DDL 前部的空白与注释
void ddl_skip_ws(const std::string& s, size_t& i) {
  while (i < s.size()) {
    char c = s[i];
    if (std::isspace((unsigned char)c)) { ++i; continue; }
    if (c == '-' && i + 1 < s.size() && s[i + 1] == '-') {
      while (i < s.size() && s[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') {
      i += 2;
      while (i + 1 < s.size() && !(s[i] == '*' && s[i + 1] == '/')) ++i;
      i = (i + 1 < s.size()) ? i + 2 : s.size();
      continue;
    }
    break;
  }
}

/// 读取一个 DDL 词元：带引号标识符（"x" / `x` / [x]）或裸词；标点返回 false 并前进一格
bool ddl_read_unit(const std::string& s, size_t& i, std::string* text, bool* quoted) {
  ddl_skip_ws(s, i);
  if (i >= s.size()) return false;
  char c = s[i];
  if (c == '\'' || c == '"' || c == '`') {
    char q = c;
    ++i;
    std::string v;
    while (i < s.size()) {
      if (s[i] == q) {
        if (i + 1 < s.size() && s[i + 1] == q) { v.push_back(q); i += 2; continue; }
        ++i;
        *text = v;
        *quoted = true;
        return true;
      }
      v.push_back(s[i++]);
    }
    *text = v;
    *quoted = true;
    return true;
  }
  if (c == '[') {
    ++i;
    std::string v;
    while (i < s.size() && s[i] != ']') v.push_back(s[i++]);
    if (i < s.size()) ++i;
    *text = v;
    *quoted = true;
    return true;
  }
  if (std::isalnum((unsigned char)c) || c == '_' || c == '$' || c == '#') {
    size_t st = i;
    while (i < s.size() &&
           (std::isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '$' || s[i] == '#'))
      ++i;
    *text = s.substr(st, i - st);
    *quoted = false;
    return true;
  }
  ++i;
  return false;
}

/// 把 CREATE TABLE / VIEW / PROCEDURE / FUNCTION 语句里的对象名改写成 dst_schema 限定。
/// 同后端复用源库 DDL 时，MySQL 的 SHOW CREATE 不带库名、PG/Oracle 带的是源 schema，
/// 直接执行会落到会话默认库或源 schema，而不是 dst_schema。
bool ddl_qualify_object(const std::string& ddl, const std::string& dst_schema,
                        MetadataProvider& dst_meta, std::string* out) {
  if (dst_schema.empty()) return false;
  const size_t n = ddl.size();
  size_t i = 0;
  bool have_create = false;
  while (i < n) {
    size_t before = i;
    std::string tok;
    bool quoted = false;
    bool ok_unit = ddl_read_unit(ddl, i, &tok, &quoted);
    if (!ok_unit) {
      if (i == before) ++i;
      continue;
    }
    if (!quoted && lower_s(tok) == "create") { have_create = true; break; }
  }
  if (!have_create) return false;

  std::string kind;
  while (i < n) {
    size_t before = i;
    std::string tok;
    bool quoted = false;
    bool ok_unit = ddl_read_unit(ddl, i, &tok, &quoted);
    if (!ok_unit) {
      if (i == before) ++i;
      continue;
    }
    if (quoted) continue;
    const std::string lt = lower_s(tok);
    if (lt == "table" || lt == "view" || lt == "procedure" || lt == "function") {
      kind = lt;
      break;
    }
  }
  if (kind.empty()) return false;

  // 可选 IF NOT EXISTS / IF EXISTS
  {
    size_t probe = i;
    std::string t1, t2, t3;
    bool q1 = false, q2 = false, q3 = false;
    size_t p1 = probe;
    bool u1 = ddl_read_unit(ddl, p1, &t1, &q1);
    if (u1 && !q1 && lower_s(t1) == "if") {
      size_t p2 = p1;
      bool u2 = ddl_read_unit(ddl, p2, &t2, &q2);
      if (u2 && !q2 && lower_s(t2) == "not") {
        size_t p3 = p2;
        bool u3 = ddl_read_unit(ddl, p3, &t3, &q3);
        if (u3 && !q3 && lower_s(t3) == "exists") { i = p3; }
      } else if (u2 && !q2 && lower_s(t2) == "exists") {
        i = p2;
      }
    }
  }

  ddl_skip_ws(ddl, i);
  const size_t id_start = i;
  std::string name1;
  bool q_first = false;
  if (!ddl_read_unit(ddl, i, &name1, &q_first)) return false;
  (void)q_first;
  const size_t after1 = i;
  ddl_skip_ws(ddl, i);
  std::string obj;
  if (i < n && ddl[i] == '.') {
    ++i;
    std::string name2;
    bool q2 = false;
    if (!ddl_read_unit(ddl, i, &name2, &q2)) return false;
    obj = name2;
  } else {
    i = after1;
    obj = name1;
  }
  if (obj.empty()) return false;
  *out = ddl.substr(0, id_start) + dst_meta.quote_ident(dst_schema) + "." +
         dst_meta.quote_ident(obj) + ddl.substr(i);
  return true;
}

/// 去掉视图定义末尾的分号/空白，避免拼出 `;;`
std::string trim_view_definition(const std::string& def) {
  size_t e = def.size();
  while (e > 0 && (std::isspace((unsigned char)def[e - 1]) || def[e - 1] == ';')) --e;
  return def.substr(0, e);
}

/// 从列信息推断主键列
std::vector<std::string> primary_key_columns(MetadataProvider& meta,
                                             const std::string& schema,
                                             const std::string& table) {
  std::vector<std::string> keys;
  std::vector<ColumnInfo> cols;
  std::string err;
  if (!meta.list_columns(schema, table, &cols, &err)) return keys;
  for (const auto& c : cols) if (c.column_key == "PRI") keys.push_back(c.name);
  return keys;
}

/// 把各后端的类型名规范化成可比形式（跨后端比较用）。
/// 例：MySQL "int" / PG "integer" → "int"
///     MySQL "varchar(50)" / PG "character varying(50)" → "varchar(50)"
///     MySQL "decimal(8,2)" / PG "numeric(8,2)" → "decimal(8,2)"
std::string normalize_type(const std::string& t) {
  std::string s = t;
  // 转小写
  for (char& c : s) c = (char)std::tolower((unsigned char)c);

  // 提取括号内的精度
  std::string base = s, args;
  auto lp = s.find('(');
  if (lp != std::string::npos) {
    base = s.substr(0, lp);
    args = s.substr(lp);   // 含括号
  }
  while (!base.empty() && base.back() == ' ') base.pop_back();

  // 等价名映射
  static const struct { const char* from; const char* to; } kMap[] = {
    {"integer", "int"}, {"int4", "int"}, {"int8", "bigint"},
    {"int2", "smallint"}, {"character varying", "varchar"},
    {"character", "char"}, {"numeric", "decimal"}, {"bool", "boolean"},
    {"float8", "double"}, {"float4", "float"}, {"double precision", "double"},
    {"timestamp without time zone", "datetime"},
    {"timestamp", "datetime"},
    {"datetime2", "datetime"},
    {"number", "decimal"},
    {"timestamp with time zone", "timestamptz"},
    {"bytea", "blob"}, {"text[]", "text"},
  };
  for (const auto& m : kMap) {
    if (base == m.from) { base = m.to; break; }
  }
  // 去掉 MySQL 的 unsigned 修饰（PG 无对应，视为等价）
  auto upos = base.find(" unsigned");
  if (upos != std::string::npos) base = base.substr(0, upos);

  // 时间类型跨后端比较时忽略小数秒精度（如 PG timestamp(6) / Oracle TIMESTAMP(6)）
  if (base == "datetime" || base == "time") args.clear();
  return base + args;
}

/// 列类型是否数值型（用 normalize_type 后的类型名判断）。
bool is_numeric_type(const std::string& t) {
  std::string n = normalize_type(t);
  auto lp = n.find('(');
  if (lp != std::string::npos) n = n.substr(0, lp);
  static const char* kNumeric[] = {
    "int", "bigint", "smallint", "tinyint", "mediumint",
    "decimal", "numeric", "number", "float", "double", "real",
  };
  for (const char* k : kNumeric) if (n == k) return true;
  return false;
}

/// 把数值文本规范化成精确的可比形式（不使用浮点，避免精度丢失）：
/// 符号 + 去掉前导零和末尾零的有效数字 + "e" + 指数。
/// 例："10.10" / "10.1" → "101e-1"；"0.00" / "-0" → "0"；
///     "1e+20" / "100000000000000000000" → "1e20"。
///
/// SQLite 的 NUMERIC 亲和列把 DECIMAL 存成 REAL，读回是 "10.1"，
/// 而 MySQL / PG 的 DECIMAL 读回是 "10.10"。两者数值相同，必须按数值比较，
/// 否则二次同步会把同一行永远判为「不同」。
bool canonical_numeric(const std::string& s, std::string* out) {
  size_t i = 0, n = s.size();
  bool neg = false;
  if (i < n && (s[i] == '+' || s[i] == '-')) { neg = (s[i] == '-'); ++i; }
  std::string digits, frac;
  while (i < n && std::isdigit((unsigned char)s[i])) digits.push_back(s[i++]);
  if (i < n && s[i] == '.') {
    ++i;
    while (i < n && std::isdigit((unsigned char)s[i])) frac.push_back(s[i++]);
  }
  if (digits.empty() && frac.empty()) return false;
  long exp = 0;
  if (i < n && (s[i] == 'e' || s[i] == 'E')) {
    ++i;
    bool eneg = false;
    if (i < n && (s[i] == '+' || s[i] == '-')) { eneg = (s[i] == '-'); ++i; }
    if (i >= n || !std::isdigit((unsigned char)s[i])) return false;
    long e = 0;
    while (i < n && std::isdigit((unsigned char)s[i])) {
      e = e * 10 + (s[i++] - '0');
      if (e > 100000) return false;   // 超出合理范围，放弃规范化
    }
    exp = eneg ? -e : e;
  }
  if (i != n) return false;           // 末尾还有非数值字符（如 "1abc"）

  // value = digits * 10^(exp - frac.size())
  long exp10 = exp - (long)frac.size();
  std::string all = digits + frac;

  // 去掉前导零（不影响数值）
  size_t lead = 0;
  while (lead < all.size() && all[lead] == '0') ++lead;
  all.erase(0, lead);

  // 去掉末尾零，每去掉一个指数 +1
  size_t trail = 0;
  while (!all.empty() && all.back() == '0') { all.pop_back(); ++trail; }
  exp10 += (long)trail;

  if (all.empty()) { *out = "0"; return true; }   // 零（含 -0 / 0.00）
  *out = (neg ? "-" : "") + all + "e" + std::to_string(exp10);
  return true;
}

std::string temporal_base(const std::string& type) {
  std::string n = normalize_type(type);
  const size_t lp = n.find('(');
  if (lp != std::string::npos) n = n.substr(0, lp);
  return n;
}

bool is_temporal_type(const std::string& type) {
  const std::string n = temporal_base(type);
  return n == "date" || n == "datetime" || n == "time";
}

/// 跨后端日期/时间文本归一化：忽略 'T' 分隔、时区尾巴与小数秒末尾 0
/// （如 Oracle TIMESTAMP "2025-01-01 10:00:00.000000" == MySQL datetime
/// "2025-01-01 10:00:00"；Oracle DATE 带 00:00:00 与 date 比较）。
std::string canonical_temporal(const std::string& s, const std::string& type) {
  std::string v = s;
  while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.erase(v.begin());
  while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
  for (char& c : v) if (c == 'T') c = ' ';
  std::string date = v, rest;
  const size_t sp = v.find(' ');
  if (sp != std::string::npos) { date = v.substr(0, sp); rest = v.substr(sp + 1); }
  const std::string tb = temporal_base(type);
  if (tb == "date") return date.size() >= 10 ? date.substr(0, 10) : date;
  // 去掉时区尾巴
  const size_t tz = rest.find_first_of("+-Z");
  if (tz != std::string::npos && tz > 0) rest = rest.substr(0, tz);
  std::string frac;
  const size_t dot = rest.find('.');
  if (dot != std::string::npos) {
    frac = rest.substr(dot + 1);
    rest = rest.substr(0, dot);
  }
  while (!frac.empty() && frac.back() == '0') frac.pop_back();
  int colons = 0;
  for (char c : rest) if (c == ':') ++colons;
  if (!rest.empty()) {
    if (colons == 0) rest += ":00:00";
    else if (colons == 1) rest += ":00";
  }
  std::string out = date;
  if (!rest.empty()) out += " " + rest;
  if (!frac.empty()) out += "." + frac;
  return out;
}

/// 两个单元格值是否相等：数值列按数值比较；日期/时间列按归一化文本比较；
/// 其余按原文比较。
bool values_equal(const std::string& a, const std::string& b,
                  const std::string& type) {
  if (a == b) return true;
  if (is_numeric_type(type)) {
    std::string ca, cb;
    if (canonical_numeric(a, &ca) && canonical_numeric(b, &cb)) return ca == cb;
    return false;
  }
  if (is_temporal_type(type)) {
    return canonical_temporal(a, type) == canonical_temporal(b, type);
  }
  return false;
}

/// 两行是否相等（逐列，按各列的数值/文本语义）。
bool rows_equal(const std::vector<std::string>& a,
                const std::vector<std::string>& b,
                const std::vector<ColumnInfo>& cols) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const std::string type = i < cols.size() ? cols[i].column_type : std::string();
    if (!values_equal(a[i], b[i], type)) return false;
  }
  return true;
}

/// 规范化列名用于自动映射：小写并去掉 _ - 空格 等分隔符
std::string norm_col_name(const std::string& s) {
  std::string out;
  for (unsigned char c : s) {
    if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

/// 跨后端索引名去重/截断：PG/Oracle 索引名在 schema 内必须唯一，Oracle
/// 旧版标识符上限 30 字符。冲突时用 table 前缀 + 短哈希。
std::string unique_index_name(const std::string& backend,
                              const std::string& table,
                              const std::string& name,
                              std::set<std::string>* used) {
  const size_t max_len = (backend == "oracle") ? 30 : 63;
  auto norm = [](std::string x) {
    for (char& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return x;
  };
  std::string cand = name;
  if (cand.empty()) cand = "idx";
  bool conflict = used->count(norm(cand)) > 0 || cand.size() > max_len;
  if (conflict) {
    std::string base = table + "_" + name;
    size_t h = 1469598103934665603ULL;
    for (char c : base) { h ^= static_cast<unsigned char>(c); h *= 1099511628211ULL; }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%08x", static_cast<unsigned>(h & 0xffffffffULL));
    std::string suffix = "_" + std::string(buf);
    if (base.size() + suffix.size() > max_len) base = base.substr(0, max_len - suffix.size());
    cand = base + suffix;
    int n = 2;
    while (used->count(norm(cand)) > 0) {
      cand = base + "_" + std::to_string(n++);
    }
  }
  used->insert(norm(cand));
  return cand;
}

bool build_auto_column_map(const std::vector<ColumnInfo>& src_cols,
                           const std::vector<ColumnInfo>& dst_cols,
                           std::map<std::string, std::string>* col_map,
                           std::vector<std::string>* unmatched) {
  // 可用的目标列（排除已精确/忽略大小写/规范名匹配过的重复）
  auto lower_ascii_std = [](const std::string& x) {
    std::string o = x;
    for (char& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
  };
  std::vector<bool> used(dst_cols.size(), false);
  auto find_target = [&](const std::string& src_name) -> int {
    const std::string lname = lower_ascii_std(src_name);
    const std::string nname = norm_col_name(src_name);
    for (size_t i = 0; i < dst_cols.size(); ++i) {
      if (!used[i] && dst_cols[i].name == src_name) return static_cast<int>(i);
    }
    for (size_t i = 0; i < dst_cols.size(); ++i) {
      if (!used[i] && lower_ascii_std(dst_cols[i].name) == lname)
        return static_cast<int>(i);
    }
    if (!nname.empty()) {
      for (size_t i = 0; i < dst_cols.size(); ++i) {
        if (!used[i] && norm_col_name(dst_cols[i].name) == nname)
          return static_cast<int>(i);
      }
    }
    return -1;
  };
  for (const auto& sc : src_cols) {
    const int idx = find_target(sc.name);
    if (idx >= 0) {
      used[static_cast<size_t>(idx)] = true;
      (*col_map)[sc.name] = dst_cols[static_cast<size_t>(idx)].name;
    } else if (unmatched) {
      unmatched->push_back(sc.name);
    }
  }
  return unmatched ? unmatched->empty() : true;
}

}  // namespace

// ==================== 结构同步 ====================

bool StructSyncService::diff(const std::string& src_schema,
                             const std::string& dst_schema,
                             const StructSyncOptions& opt,
                             StructSyncReport* report, std::string* err) {
  std::vector<TableInfo> src_tables, dst_tables;
  if (!src_meta_.list_tables(src_schema, &src_tables, err)) return false;
  if (!dst_meta_.list_tables(dst_schema, &dst_tables, err)) return false;

  std::map<std::string, TableInfo> src_map, dst_map;
  for (const auto& t : src_tables) src_map[t.name] = t;
  for (const auto& t : dst_tables) dst_map[t.name] = t;

  std::ostringstream script;
  std::set<std::string> used_cross_idx;

  // 1. 表级差异
  for (const auto& kv : src_map) {
    const std::string& name = kv.first;
    const auto& st = kv.second;
    // 视图不算表结构：缺视图/视图变更交给视图逻辑处理，避免在目标库建出同名表
    if (st.type.find("VIEW") != std::string::npos) continue;
    auto it = dst_map.find(name);
    if (it == dst_map.end()) {
      // 目标缺表 → 生成 CREATE TABLE
      report->diffs.push_back({StructDiffKind::TableMissing, name, "", "", "",
                               "目标库缺此表"});
      const bool same_backend = (src_sess_.backend() == dst_sess_.backend());
      if (same_backend) {
        // 同后端：直接复用源库 DDL（保真度最高）
        std::string ddl;
        if (src_meta_.show_create_table(src_schema, name, &ddl, err)) {
          if (dst_sess_.backend() != "sqlite") {
            std::string qualified;
            if (ddl_qualify_object(ddl, dst_schema, dst_meta_, &qualified)) ddl = qualified;
          }
          script << "-- 表 " << name << " 在目标库不存在\n";
          script << ddl << ";\n\n";
          ++report->changes;
          // SQLite 的 sqlite_master 建表语句不含独立索引，同后端搬结构时
          // 需要把源库显式索引一并重建，否则目标库会缺索引（二次 diff 仍报差异）。
          if (dst_sess_.backend() == "sqlite") {
            std::vector<IndexInfo> idxs;
            std::string ierr;
            if (src_meta_.list_indexes(src_schema, name, &idxs, &ierr)) {
              std::map<std::string,
                       std::pair<std::vector<std::pair<uint32_t, std::string>>,
                                 bool>> by_idx;
              for (const auto& x : idxs) {
                if (x.name.rfind("sqlite_autoindex", 0) == 0) continue;
                by_idx[x.name].first.push_back({x.seq, x.column});
                by_idx[x.name].second = x.unique;
              }
              for (auto& ikv : by_idx) {
                auto& icols = ikv.second.first;
                std::sort(icols.begin(), icols.end());
                script << "CREATE " << (ikv.second.second ? "UNIQUE " : "")
                       << "INDEX " << dst_meta_.quote_ident(ikv.first)
                       << " ON " << dst_meta_.quote_ident(name) << " (";
                for (size_t ii = 0; ii < icols.size(); ++ii) {
                  if (ii) script << ", ";
                  script << dst_meta_.quote_ident(icols[ii].second);
                }
                script << ");\n";
                ++report->changes;
              }
              script << "\n";
            }
          }
        } else {
          report->warnings.push_back("取 " + name + " 的 DDL 失败: " + *err);
        }
      } else {
        // 跨后端：按目标方言重建（源 DDL 语法不兼容）
        std::vector<ColumnInfo> cols;
        if (src_meta_.list_columns(src_schema, name, &cols, err)) {
          std::vector<std::string> pk;
          for (const auto& c : cols) if (c.column_key == "PRI") pk.push_back(c.name);
          script << "-- 表 " << name << " 在目标库不存在（跨后端重建）\n";
          const bool dst_sqlite3 = (dst_sess_.backend() == "sqlite");
          script << "CREATE TABLE ";
          if (!dst_sqlite3) script << dst_meta_.quote_ident(dst_schema) << ".";
          script << dst_meta_.quote_ident(name) << " (\n";
          const std::string dst_be = dst_sess_.backend();
          for (size_t ci = 0; ci < cols.size(); ++ci) {
            if (ci) script << ",\n";
            script << "  " << dst_meta_.quote_ident(cols[ci].name) << " "
                   << translate_column_type_for_backend(dst_be, cols[ci].column_type);
            if (cols[ci].is_nullable == "NO") script << " NOT NULL";
          }
          if (!pk.empty()) {
            script << ",\n  PRIMARY KEY (";
            for (size_t pi = 0; pi < pk.size(); ++pi) {
              if (pi) script << ", ";
              script << dst_meta_.quote_ident(pk[pi]);
            }
            script << ")";
          }
          script << "\n);\n";
          // 跨后端索引也要单独建
          std::vector<IndexInfo> idxs;
          if (src_meta_.list_indexes(src_schema, name, &idxs, err)) {
            std::map<std::string, std::vector<std::pair<uint32_t,std::string>>> by_idx;
            std::map<std::string, bool> uniq;
            std::set<std::string> pk_cols;
            for (const auto& c : cols) if (c.column_key == "PRI") pk_cols.insert(lower_s(c.name));
            for (const auto& x : idxs) {
              if (x.name == "PRIMARY") continue;
              by_idx[x.name].push_back({x.seq, x.column});
              uniq[x.name] = x.unique;
            }
            std::set<std::string> seen_col_sets;
            if (!pk_cols.empty()) {
              std::string sig;
              for (auto& pc : pk_cols) { if (!sig.empty()) sig += "\x1f"; sig += pc; }
              seen_col_sets.insert(sig);
            }
            for (auto& kv : by_idx) {
              const std::string& iname_src = kv.first;
              auto& icols = kv.second;
              std::sort(icols.begin(), icols.end());
              {
                std::vector<std::string> cn;
                for (size_t k = 0; k < icols.size(); ++k) cn.push_back(lower_s(icols[k].second));
                std::sort(cn.begin(), cn.end());
                std::string sig;
                for (size_t k = 0; k < cn.size(); ++k) { if (k) sig += "\x1f"; sig += cn[k]; }
                if (!seen_col_sets.insert(sig).second) continue;
              }
              const std::string iname = unique_index_name(
                  dst_be, name, iname_src, &used_cross_idx);
              const bool dst_sqlite2 = (dst_be == "sqlite");
              script << "CREATE " << (uniq[iname_src] ? "UNIQUE " : "") << "INDEX ";
              if (dst_be == "oracle")
                script << dst_meta_.quote_ident(dst_schema) << ".";
              script << dst_meta_.quote_ident(iname) << " ON ";
              if (!dst_sqlite2) script << dst_meta_.quote_ident(dst_schema) << ".";
              script << dst_meta_.quote_ident(name) << " (";
              for (size_t ii = 0; ii < icols.size(); ++ii) {
                if (ii) script << ", ";
                script << dst_meta_.quote_ident(icols[ii].second);
              }
              script << ");\n";
            }
          }
          script << "\n";
          ++report->changes;
        } else {
          report->warnings.push_back("取 " + name + " 的列信息失败: " + *err);
        }
      }
      continue;
    }

    // 视图不算"表结构"，交给视图逻辑（只比较定义）
    if (it->second.type.find("VIEW") != std::string::npos) continue;

    // 表都在 → 比较列
    std::vector<ColumnInfo> sc, dc;
    if (!src_meta_.list_columns(src_schema, name, &sc, err)) continue;
    if (!dst_meta_.list_columns(dst_schema, name, &dc, err)) continue;

    std::map<std::string, ColumnInfo> scm, dcm;
    for (const auto& c : sc) scm[c.name] = c;
    for (const auto& c : dc) dcm[c.name] = c;

    for (const auto& kv : scm) {
      const std::string& cn = kv.first;
      const auto& col = kv.second;
      auto cit = dcm.find(cn);
      if (cit == dcm.end()) {
        report->diffs.push_back({StructDiffKind::ColumnMissing, name, cn,
                                 col.column_type, "", "目标缺列"});
        const std::string add_type = (src_sess_.backend() == dst_sess_.backend())
            ? col.column_type
            : translate_column_type_for_backend(dst_sess_.backend(), col.column_type);
        script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
               << dst_meta_.quote_ident(name) << " ADD COLUMN "
               << dst_meta_.quote_ident(cn) << " " << add_type;
        if (col.is_nullable == "NO") script << " NOT NULL";
        if (!col.column_default.empty())
          script << " DEFAULT " << col.column_default;
        script << ";\n";
        ++report->changes;
      } else {
        const ColumnInfo& d = cit->second;
        const bool cross = (src_sess_.backend() != dst_sess_.backend());
        const std::string dst_be = dst_sess_.backend();
        const std::string src_type_for_dst = cross
            ? translate_column_type_for_backend(dst_be, col.column_type)
            : col.column_type;
        const bool type_differs = cross
            ? (normalize_type(src_type_for_dst) != normalize_type(d.column_type))
            : (col.column_type != d.column_type);
        if (type_differs) {
          report->diffs.push_back({StructDiffKind::ColumnTypeDiff, name, cn,
                                   col.column_type, d.column_type, ""});
          if (!cross || dst_be == "mysql" || dst_be == "mariadb") {
            script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                   << dst_meta_.quote_ident(name) << " MODIFY COLUMN "
                   << dst_meta_.quote_ident(cn) << " " << src_type_for_dst << ";\n";
          } else if (dst_be == "postgres") {
            script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                   << dst_meta_.quote_ident(name) << " ALTER COLUMN "
                   << dst_meta_.quote_ident(cn) << " TYPE " << src_type_for_dst
                   << " USING " << dst_meta_.quote_ident(cn) << "::"
                   << src_type_for_dst << ";\n";
          } else if (dst_be == "sqlserver") {
            script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                   << dst_meta_.quote_ident(name) << " ALTER COLUMN "
                   << dst_meta_.quote_ident(cn) << " " << src_type_for_dst << ";\n";
          } else if (dst_be == "oracle") {
            script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                   << dst_meta_.quote_ident(name) << " MODIFY ("
                   << dst_meta_.quote_ident(cn) << " " << src_type_for_dst << ");\n";
          }
          ++report->changes;
        }
        if (col.is_nullable != d.is_nullable) {
          report->diffs.push_back({StructDiffKind::ColumnNullDiff, name, cn,
                                   col.is_nullable, d.is_nullable, ""});
          const std::string dst_be_null = dst_sess_.backend();
          if (dst_be_null == "postgres") {
            script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                   << dst_meta_.quote_ident(name) << " ALTER COLUMN "
                   << dst_meta_.quote_ident(cn)
                   << (col.is_nullable == "NO" ? " SET NOT NULL" : " DROP NOT NULL")
                   << ";\n";
          } else if (dst_be_null == "sqlserver") {
            script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                   << dst_meta_.quote_ident(name) << " ALTER COLUMN "
                   << dst_meta_.quote_ident(cn) << " " << col.column_type
                   << (col.is_nullable == "NO" ? " NOT NULL" : " NULL") << ";\n";
          } else if (dst_be_null == "oracle") {
            script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                   << dst_meta_.quote_ident(name) << " MODIFY ("
                   << dst_meta_.quote_ident(cn) << " " << col.column_type
                   << (col.is_nullable == "NO" ? " NOT NULL" : " NULL") << ");\n";
          } else {
            script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                   << dst_meta_.quote_ident(name) << " MODIFY COLUMN "
                   << dst_meta_.quote_ident(cn) << " " << col.column_type;
            if (col.is_nullable == "NO") script << " NOT NULL";
            if (!col.column_default.empty())
              script << " DEFAULT " << col.column_default;
            script << ";\n";
          }
          ++report->changes;
        }
        if (col.column_default != d.column_default) {
          report->diffs.push_back({StructDiffKind::ColumnDefaultDiff, name, cn,
                                   col.column_default, d.column_default, ""});
        }
      }
    }
    if (opt.include_drops) {
      for (const auto& kv : dcm) {
      const std::string& cn = kv.first;
      const auto& col = kv.second;
        if (scm.find(cn) == scm.end()) {
          report->diffs.push_back({StructDiffKind::ColumnExtra, name, cn,
                                   "", col.column_type, "目标多列"});
          script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(name) << " DROP COLUMN "
                 << dst_meta_.quote_ident(cn) << ";\n";
          ++report->changes;
        }
      }
    }
  }

  if (opt.include_drops) {
    for (const auto& kv : dst_map) {
    const std::string& name = kv.first;
    const auto& dt = kv.second;
      if (dt.type.find("VIEW") != std::string::npos) continue;
      if (src_map.find(name) == src_map.end()) {
        report->diffs.push_back({StructDiffKind::TableExtra, name, "", "",
                                 dt.type, "目标多出此表"});
        script << "DROP TABLE " << dst_meta_.quote_ident(dst_schema) << "."
               << dst_meta_.quote_ident(name) << ";\n";
        ++report->changes;
      }
    }
  }

  // 2. 索引
  if (opt.include_indexes) {
    for (const auto& kv : src_map) {
    const std::string& name = kv.first;
    const auto& st = kv.second;
      if (dst_map.find(name) == dst_map.end()) continue;
      std::vector<IndexInfo> si, di;
      if (!src_meta_.list_indexes(src_schema, name, &si, err)) continue;
      if (!dst_meta_.list_indexes(dst_schema, name, &di, err)) continue;
      std::set<std::string> si_names, di_names;
      for (const auto& x : si) si_names.insert(x.name);
      for (const auto& x : di) di_names.insert(x.name);
      for (const auto& n : si_names) {
        if (di_names.find(n) == di_names.end() && n != "PRIMARY") {
          // 收集该索引的列
          std::vector<std::pair<uint32_t, std::string>> cols_of_idx;
          bool unique = false;
          for (const auto& x : si) {
            if (x.name == n) {
              cols_of_idx.push_back({x.seq, x.column});
              unique = x.unique;
            }
          }
          std::sort(cols_of_idx.begin(), cols_of_idx.end());
          report->diffs.push_back({StructDiffKind::IndexMissing, name, n, "", "",
                                   "目标缺索引"});
          // SQLite 的 CREATE INDEX 不能带 schema 限定符
          const bool dst_sqlite = (dst_sess_.backend() == "sqlite");
          script << "CREATE " << (unique ? "UNIQUE " : "") << "INDEX "
                 << dst_meta_.quote_ident(n) << " ON ";
          if (!dst_sqlite) script << dst_meta_.quote_ident(dst_schema) << ".";
          script << dst_meta_.quote_ident(name) << " (";
          for (size_t ci = 0; ci < cols_of_idx.size(); ++ci) {
            if (ci) script << ", ";
            script << dst_meta_.quote_ident(cols_of_idx[ci].second);
          }
          script << ");\n";
          ++report->changes;
        }
      }
      if (opt.include_drops) {
        for (const auto& n : di_names) {
          if (si_names.find(n) == si_names.end() && n != "PRIMARY") {
            report->diffs.push_back({StructDiffKind::IndexExtra, name, n, "",
                                     "", "目标多索引"});
            const bool dsql = (dst_sess_.backend() == "sqlite");
            if (dsql) {
              script << "DROP INDEX " << dst_meta_.quote_ident(n) << ";\n";
            } else {
              script << "DROP INDEX " << dst_meta_.quote_ident(n) << " ON "
                     << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(name) << ";\n";
            }
            ++report->changes;
          }
        }
      }
    }
  }

  // 3. 外键
  if (opt.include_foreign_keys) {
    for (const auto& kv : src_map) {
    const std::string& name = kv.first;
    const auto& st = kv.second;
      if (dst_map.find(name) == dst_map.end()) continue;
      std::vector<ForeignKeyInfo> sf, df;
      if (!src_meta_.list_foreign_keys(src_schema, name, &sf, err)) continue;
      if (!dst_meta_.list_foreign_keys(dst_schema, name, &df, err)) continue;
      std::set<std::string> sf_names, df_names;
      for (const auto& x : sf) sf_names.insert(x.name);
      for (const auto& x : df) df_names.insert(x.name);
      for (const auto& n : sf_names) {
        if (df_names.find(n) == df_names.end()) {
          report->diffs.push_back({StructDiffKind::ForeignKeyMissing, name, n,
                                   "", "", "目标缺外键"});
          ++report->changes;
        }
      }
      if (opt.include_drops) {
        for (const auto& n : df_names) {
          if (sf_names.find(n) == sf_names.end()) {
            report->diffs.push_back({StructDiffKind::ForeignKeyExtra, name, n,
                                     "", "", "目标多外键"});
          }
        }
      }
    }
  }

  // 4. 视图
  if (opt.include_views) {
    std::vector<ViewInfo> sv, dv;
    if (src_meta_.list_views(src_schema, &sv, err)) {
      if (dst_meta_.list_views(dst_schema, &dv, err)) {
        std::set<std::string> svn, dvn;
        for (const auto& v : sv) svn.insert(v.name);
        for (const auto& v : dv) dvn.insert(v.name);
        // 视图定义变更 → CREATE OR REPLACE VIEW
        for (const auto& v : sv) {
          if (dvn.find(v.name) == dvn.end()) continue;
          for (const auto& dv : dv) {
            if (dv.name != v.name) continue;
            auto norm = [&](std::string x) {
              // 去掉空白，并去掉 schema 限定符
              //（INFORMATION_SCHEMA.VIEWS 的定义含完整库名，源/目标库名不同）
              std::string o;
              for (char c : x) if (!std::isspace((unsigned char)c)) o.push_back(c);
              auto strip = [&](const std::string& prefix) {
                size_t p = 0;
                while ((p = o.find(prefix, p)) != std::string::npos) o.erase(p, prefix.size());
              };
              strip("`" + src_schema + "`.");
              strip("`" + dst_schema + "`.");
              strip("\"" + src_schema + "\".");
              strip("\"" + dst_schema + "\".");
              strip(src_schema + ".");
              strip(dst_schema + ".");
              return o;
            };
            if (norm(v.definition) != norm(dv.definition)) {
              report->diffs.push_back({StructDiffKind::ViewChanged, v.name,
                                       "", v.definition, dv.definition,
                                       "视图定义不同"});
              std::string ddl;
              const std::string be = dst_sess_.backend();
              bool ddl_ok = false;
              if (be == "postgres" && !v.definition.empty()) {
                // PG 的 show_create_table 只按列重建表，视图必须用视图定义生成
                ddl = "CREATE OR REPLACE VIEW " +
                      dst_meta_.quote_ident(dst_schema) + "." +
                      dst_meta_.quote_ident(v.name) + " AS " +
                      trim_view_definition(v.definition);
                ddl_ok = true;
              } else if (src_meta_.show_create_table(src_schema, v.name, &ddl, err)) {
                if (be != "sqlite") {
                  std::string qualified;
                  if (ddl_qualify_object(ddl, dst_schema, dst_meta_, &qualified)) ddl = qualified;
                }
                ddl_ok = true;
              }
              if (ddl_ok) {
                const bool pg_like = (be == "postgres");
                if (pg_like) {
                  // PG 支持 CREATE OR REPLACE VIEW
                  if (ddl.find("OR REPLACE") == std::string::npos) {
                    auto cpos = ddl.find("CREATE");
                    if (cpos != std::string::npos) {
                      auto l = ddl.find_first_of(" \t", cpos + 6);
                      auto pos = (l != std::string::npos) ? l : cpos + 6;
                      ddl.insert(pos, " OR REPLACE");
                    }
                  }
                  script << ddl << ";\n";
                } else {
                  // MySQL/MariaDB/SQLite：DROP + CREATE（OR REPLACE 与
                  // ALGORITHM/DEFINER 子句顺序冲突，兼容性差）
                  script << "DROP VIEW IF EXISTS "
                         << dst_meta_.quote_ident(dst_schema) << "."
                         << dst_meta_.quote_ident(v.name) << ";\n";
                  script << ddl << ";\n";
                }
                ++report->changes;
              }
            }
            break;
          }
        }

        for (const auto& n : svn) {
          if (dvn.find(n) == dvn.end()) {
            report->diffs.push_back({StructDiffKind::ViewMissing, n, "", "", "",
                                     "目标缺视图"});
            std::string ddl;
            bool ddl_ok = false;
            std::string vdef;
            for (const auto& vv : sv) {
              if (vv.name == n) { vdef = vv.definition; break; }
            }
            if (dst_sess_.backend() == "postgres" && !vdef.empty()) {
              ddl = "CREATE OR REPLACE VIEW " +
                    dst_meta_.quote_ident(dst_schema) + "." +
                    dst_meta_.quote_ident(n) + " AS " + trim_view_definition(vdef);
              ddl_ok = true;
            } else if (src_meta_.show_create_table(src_schema, n, &ddl, err)) {
              if (dst_sess_.backend() != "sqlite") {
                std::string qualified;
                if (ddl_qualify_object(ddl, dst_schema, dst_meta_, &qualified)) ddl = qualified;
              }
              ddl_ok = true;
            }
            if (ddl_ok) script << ddl << ";\n\n";
            ++report->changes;
          }
        }
        if (opt.include_drops) {
          for (const auto& n : dvn) {
            if (svn.find(n) == svn.end()) {
              report->diffs.push_back({StructDiffKind::ViewExtra, n, "", "", "",
                                       "目标多视图"});
              script << "DROP VIEW " << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(n) << ";\n";
              ++report->changes;
            }
          }
        }
      }
    }
  }

  // 5. 存储过程 / 函数
  if (opt.include_routines) {
    std::vector<RoutineInfo> sr, dr;
    std::string rerr;
    if (src_meta_.list_routines(src_schema, &sr, &rerr)) {
      if (dst_meta_.list_routines(dst_schema, &dr, &rerr)) {
        std::map<std::string, std::string> dmap;   // name -> ddl
        for (const auto& r : dr) dmap[r.name] = r.ddl;
        auto norm = [](std::string x) {
          std::string o;
          for (char c : x) if (!std::isspace((unsigned char)c)) o.push_back(c);
          return o;
        };
        for (const auto& r : sr) {
          auto it = dmap.find(r.name);
          const bool is_func = (r.type.find("FUNCTION") != std::string::npos);
          if (it == dmap.end()) {
            report->diffs.push_back({StructDiffKind::RoutineMissing, r.name,
                                     "", r.type, "", "目标缺" + r.type});
            if (!r.ddl.empty()) {
              std::string ddl = r.ddl;
              if (dst_sess_.backend() != "sqlite") {
                std::string qualified;
                if (ddl_qualify_object(ddl, dst_schema, dst_meta_, &qualified)) ddl = qualified;
              }
              // MySQL 支持 CREATE OR REPLACE 不需要；先 DROP 再建更稳
              if (dst_sess_.backend() == "mysql" || dst_sess_.backend() == "mariadb")
                script << "DROP " << r.type << " IF EXISTS "
                       << dst_meta_.quote_ident(dst_schema) << "."
                       << dst_meta_.quote_ident(r.name) << ";\n";
              script << ddl << ";\n";
              ++report->changes;
            }
          } else if (norm(r.ddl) != norm(it->second)) {
            report->diffs.push_back({StructDiffKind::RoutineChanged, r.name,
                                     "", r.type, "", "定义不同"});
            std::string ddl = r.ddl;
            if (dst_sess_.backend() != "sqlite") {
              std::string qualified;
              if (ddl_qualify_object(ddl, dst_schema, dst_meta_, &qualified)) ddl = qualified;
            }
            if (dst_sess_.backend() == "mysql" || dst_sess_.backend() == "mariadb")
              script << "DROP " << r.type << " IF EXISTS "
                     << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(r.name) << ";\n";
            else if (dst_sess_.backend() == "postgres")
              script << "DROP " << r.type << " IF EXISTS "
                     << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(r.name) << ";\n";
            script << ddl << ";\n";
            ++report->changes;
          }
        }
        if (opt.include_drops) {
          for (const auto& r : dr) {
            bool in_src = false;
            for (const auto& x : sr) if (x.name == r.name) { in_src = true; break; }
            if (!in_src) {
              report->diffs.push_back({StructDiffKind::RoutineExtra, r.name,
                                       "", r.type, "", "目标多出" + r.type});
              script << "DROP " << r.type << " "
                     << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(r.name) << ";\n";
              ++report->changes;
            }
          }
        }
      }
    }
  }

  report->ddl_script = script.str();
  return true;
}

bool StructSyncService::apply(const std::string& ddl_script,
                              std::vector<std::string>* failures,
                              std::string* err) {
  (void)err;
  // 按分号切分语句（够用于生成脚本的结构）
  std::istringstream in(ddl_script);
  std::string line, stmt;
  while (std::getline(in, line)) {
    // 跳过注释行
    size_t p = line.find_first_not_of(" \t");
    if (p != std::string::npos && line.compare(p, 2, "--") == 0) continue;
    stmt += line + "\n";
    if (!line.empty() && line.back() == ';') {
      ResultSet rs = dst_sess_.query(stmt);
      if (!rs.ok) failures->push_back("执行失败: " + rs.error);
      stmt.clear();
    }
  }
  return failures->empty();
}

// ==================== 数据同步 ====================

bool DataSyncService::diff(const std::string& src_schema,
                           const std::string& dst_schema,
                           const DataSyncOptions& opt,
                           DataSyncReport* report, std::string* err) {
  std::vector<TableInfo> src_tables;
  if (!src_meta_.list_tables(src_schema, &src_tables, err)) return false;

  std::ostringstream script;

  for (const auto& t : src_tables) {
    if (t.type != "BASE TABLE") continue;
    if (!opt.tables.empty() &&
        std::find(opt.tables.begin(), opt.tables.end(), t.name) == opt.tables.end())
      continue;

    auto tm_it = opt.table_map.find(t.name);
    const std::string dst_table_name =
        tm_it == opt.table_map.end() ? t.name : tm_it->second;

    auto keys = primary_key_columns(src_meta_, src_schema, t.name);
    if (keys.empty()) {
      report->warnings.push_back("表 " + t.name + " 无主键，跳过数据比较");
      continue;
    }

    std::vector<ColumnInfo> cols;
    if (!src_meta_.list_columns(src_schema, t.name, &cols, err)) continue;

    // 目标列名映射（column_map: 源列 -> 目标列）；未配置时与源同名；
    // auto_column_map 开启且目标表存在时按精确/大小写不敏感/规范名自动匹配。
    std::vector<std::string> dst_names;
    bool map_ok = true;
    if (opt.column_map.empty() && !opt.auto_column_map) {
      for (const auto& c : cols) dst_names.push_back(c.name);
    } else {
      std::vector<ColumnInfo> dst_table_cols;
      std::string derr;
      const bool have_dst_cols =
          dst_meta_.list_columns(dst_schema, dst_table_name, &dst_table_cols, &derr);
      if (opt.column_map.empty() && opt.auto_column_map) {
        if (have_dst_cols) {
          std::map<std::string, std::string> auto_map;
          std::vector<std::string> unmatched;
          build_auto_column_map(cols, dst_table_cols, &auto_map, &unmatched);
          for (const auto& c : cols) {
            auto it = auto_map.find(c.name);
            if (it == auto_map.end()) {
              report->warnings.push_back(
                  "表 " + t.name + " 的源列在目标表未找到自动映射: " + c.name +
                  "，跳过数据同步");
              map_ok = false;
              break;
            }
            dst_names.push_back(it->second);
          }
        } else {
          for (const auto& c : cols) dst_names.push_back(c.name);
        }
      } else {
        for (const auto& c : cols) {
          std::string mapped = c.name;
          for (const auto& kv : opt.column_map) {
            if (ieq(kv.first, c.name)) { mapped = kv.second; break; }
          }
          if (have_dst_cols) {
            std::string actual;
            for (const auto& dc : dst_table_cols) {
              if (ieq(dc.name, mapped)) { actual = dc.name; break; }
            }
            if (actual.empty()) {
              report->warnings.push_back(
                  "表 " + t.name + " 的目标列不存在: " + mapped + "，跳过数据同步");
              map_ok = false;
              break;
            }
            mapped = actual;
          }
          dst_names.push_back(mapped);
        }
      }
    }
    if (!map_ok) continue;

    // ---------------- 流式比对 / 同步（单列主键 + conflict=Update） ----------------
    // 按主键 keyset 分批读取源表；每批只按主键 IN 查询目标对应行，生成该批
    // DataSyncBatch 并交给 on_batches（可直接应用），不把整表读入内存。
    if (opt.streaming && keys.size() == 1 && opt.conflict == ConflictMode::Update) {
      size_t key_i = cols.size();
      for (size_t i = 0; i < cols.size(); ++i)
        if (cols[i].name == keys[0]) { key_i = i; break; }
      if (key_i < cols.size()) {
        const std::string src_be = src_sess_.backend();
        const std::string dst_be = dst_sess_.backend();
        const std::string qsrc = src_meta_.quote_ident(src_schema) + "." +
                                 src_meta_.quote_ident(t.name);
        const std::string qtgt = dst_meta_.quote_ident(dst_schema) + "." +
                                 dst_meta_.quote_ident(dst_table_name);
        std::string src_cols_q, dst_cols_q;
        for (size_t i = 0; i < cols.size(); ++i) {
          if (i) { src_cols_q += ", "; dst_cols_q += ", "; }
          src_cols_q += src_meta_.quote_ident(cols[i].name);
          dst_cols_q += dst_meta_.quote_ident(dst_names[i]);
        }
        // 写 SQL 模板（与整表路径一致）
        std::string ins_sql = "INSERT INTO " + qtgt + " (" + dst_cols_q + ") VALUES (";
        for (size_t i = 0; i < cols.size(); ++i) {
          if (i) ins_sql += ", ";
          ins_sql += dst_meta_.placeholder(i + 1);
        }
        ins_sql += ")";
        std::string set_part;
        size_t ph = 0;
        for (size_t i = 0; i < cols.size(); ++i) {
          if (i == key_i) continue;
          if (!set_part.empty()) set_part += ", ";
          set_part += dst_meta_.quote_ident(dst_names[i]) + " = " +
                      dst_meta_.placeholder(++ph);
        }
        std::string upd_sql;
        if (!set_part.empty()) {
          upd_sql = "UPDATE " + qtgt + " SET " + set_part + " WHERE " +
                    dst_meta_.quote_ident(dst_names[key_i]) + " = " +
                    dst_meta_.placeholder(++ph);
        }
        std::string del_sql = "DELETE FROM " + qtgt + " WHERE " +
                              dst_meta_.quote_ident(dst_names[key_i]) + " = " +
                              dst_meta_.placeholder(1);
        std::vector<std::string> ins_types, upd_types, del_types;
        auto ttype = [&](size_t i) {
          return translate_column_type_for_backend(dst_be, cols[i].column_type);
        };
        for (size_t i = 0; i < cols.size(); ++i) ins_types.push_back(ttype(i));
        for (size_t i = 0; i < cols.size(); ++i)
          if (i != key_i) upd_types.push_back(ttype(i));
        upd_types.push_back(ttype(key_i));
        del_types.push_back(ttype(key_i));

        auto to_bv = [](const std::string& v) {
          if (v == "\\N") return DbSession::BatchValue();
          return DbSession::BatchValue(v);
        };
        auto make_key1 = [&](const std::vector<std::string>& row) {
          std::string v = key_i < row.size() ? row[key_i] : std::string();
          std::string canon;
          if (is_numeric_type(cols[key_i].column_type) &&
              canonical_numeric(v, &canon))
            v = canon;
          return v;
        };
        auto ins_params = [&](const std::vector<std::string>& r) {
          std::vector<DbSession::BatchValue> row;
          row.reserve(cols.size());
          for (size_t i = 0; i < cols.size(); ++i)
            row.push_back(to_bv(i < r.size() ? r[i] : std::string()));
          return row;
        };
        auto upd_params = [&](const std::vector<std::string>& r) {
          std::vector<DbSession::BatchValue> row;
          row.reserve(cols.size());
          for (size_t i = 0; i < cols.size(); ++i)
            if (i != key_i)
              row.push_back(to_bv(i < r.size() ? r[i] : std::string()));
          row.push_back(to_bv(key_i < r.size() ? r[key_i] : std::string()));
          return row;
        };
        auto key_p = [&](const std::vector<std::string>& r) {
          std::vector<DbSession::BatchValue> row;
          row.push_back(to_bv(key_i < r.size() ? r[key_i] : std::string()));
          return row;
        };
        auto append_script = [&](const std::string& st) {
          if (report->script_truncated) return;
          if (script.tellp() + static_cast<std::streamoff>(st.size()) >
              4 * 1024 * 1024) {
            report->script_truncated = true;
            return;
          }
          script << st;
        };
        auto emit_batches = [&](std::vector<DataSyncBatch>& bs) -> bool {
          if (bs.empty()) return true;
          if (opt.on_batches) {
            if (!opt.on_batches(bs)) {
              if (err) *err = "同步批次被中止（取消或写入失败）";
              return false;
            }
          }
          // 无 on_batches 时不保留批次（流式大表内存有界）
          return true;
        };

        size_t chunk_rows = opt.stream_chunk_rows ? opt.stream_chunk_rows : 2000;
        if (src_be == "oracle" || dst_be == "oracle")
          chunk_rows = std::min<size_t>(chunk_rows, 900);
        if (chunk_rows < 1) chunk_rows = 1;

        bool stop = false;
        std::string last_pk;
        bool first_batch = true;
        uint64_t src_seen = 0;
        bool dst_missing_warned = false;
        const uint64_t stat_cmp0 = report->rows_compared;
        const uint64_t stat_ins0 = report->inserts;
        const uint64_t stat_upd0 = report->updates;
        const uint64_t stat_del0 = report->deletes;

        while (!stop) {
          if (opt.is_cancelled && opt.is_cancelled()) {
            report->cancelled = true;
            stop = true;
            break;
          }
          if (opt.max_rows > 0 && src_seen >= opt.max_rows) break;
          size_t fetch = chunk_rows;
          if (opt.max_rows > 0)
            fetch = static_cast<size_t>(std::min<uint64_t>(
                fetch, opt.max_rows - src_seen));
          if (fetch == 0) break;
          std::string cond = opt.where;
          if (!first_batch) {
            std::string pkc = src_meta_.quote_ident(cols[key_i].name) + " > " +
                              src_meta_.quote_literal(last_pk);
            if (!cond.empty()) cond += " AND (" + pkc + ")";
            else cond = pkc;
          }
          const std::string w = cond.empty() ? std::string() : (" WHERE " + cond);
          std::ostringstream q;
          if (src_be == "sqlserver") {
            q << "SELECT TOP " << fetch << " " << src_cols_q << " FROM " << qsrc
              << w << " ORDER BY " << src_meta_.quote_ident(cols[key_i].name);
          } else if (src_be == "oracle") {
            q << "SELECT * FROM (SELECT " << src_cols_q << " FROM " << qsrc << w
              << " ORDER BY " << src_meta_.quote_ident(cols[key_i].name)
              << ") WHERE ROWNUM <= " << fetch;
          } else {
            q << "SELECT " << src_cols_q << " FROM " << qsrc << w
              << " ORDER BY " << src_meta_.quote_ident(cols[key_i].name)
              << " LIMIT " << fetch;
          }
          ResultSet srs = src_sess_.query(q.str());
          if (!srs.ok) {
            report->warnings.push_back("读源表 " + t.name + " 失败: " + srs.error);
            break;
          }
          if (srs.rows.empty()) break;
          src_seen += srs.rows.size();

          // 只取本批主键对应的目标行
          std::string in_list;
          {
            std::set<std::string> seen_vals;
            for (size_t r = 0; r < srs.rows.size(); ++r) {
              const std::string& pv = srs.rows[r][key_i];
              if (pv == "\\N") continue;
              if (!seen_vals.insert(pv).second) continue;
              if (!in_list.empty()) in_list += ", ";
              in_list += dst_meta_.quote_literal(pv);
            }
          }
          std::unordered_map<std::string, std::vector<std::string>> dst_rows;
          if (!in_list.empty()) {
            std::string tw = dst_meta_.quote_ident(dst_names[key_i]) + " IN (" +
                             in_list + ")";
            if (!opt.where.empty()) tw = "(" + opt.where + ") AND (" + tw + ")";
            ResultSet trs = dst_sess_.query("SELECT " + dst_cols_q + " FROM " + qtgt +
                                            " WHERE " + tw);
            if (trs.ok) {
              dst_rows.reserve(trs.rows.size() * 2 + 1);
              for (const auto& r : trs.rows) dst_rows.emplace(make_key1(r), r);
            } else if (!dst_missing_warned) {
              dst_missing_warned = true;
              report->warnings.push_back("目标表 " + t.name +
                                         " 不存在或读取失败，全部行按新增处理");
            }
          } else {
            // 没有可用主键值（NULL 主键），目标侧视为无匹配
          }

          std::vector<std::vector<DbSession::BatchValue>> ins_rows, upd_rows;
          for (const auto& r : srs.rows) {
            ++report->rows_compared;
            const std::string k = make_key1(r);
            auto it = dst_rows.find(k);
            if (it == dst_rows.end()) {
              ++report->inserts;
              ins_rows.push_back(ins_params(r));
              std::string st = "INSERT INTO " + qtgt + " (" + dst_cols_q + ") VALUES (";
              for (size_t i = 0; i < r.size(); ++i) {
                if (i) st += ", ";
                if (r[i] == "\\N") st += "NULL";
                else st += dst_meta_.quote_literal(r[i]);
              }
              st += ");\n";
              append_script(st);
            } else if (!rows_equal(r, it->second, cols)) {
              ++report->updates;
              upd_rows.push_back(upd_params(r));
              if (!upd_sql.empty()) {
                std::string st = "UPDATE " + qtgt + " SET ";
                bool first_set = true;
                for (size_t i = 0; i < cols.size(); ++i) {
                  if (i == key_i) continue;
                  if (!first_set) st += ", ";
                  first_set = false;
                  st += dst_meta_.quote_ident(dst_names[i]) + " = ";
                  if (r[i] == "\\N") st += "NULL";
                  else st += dst_meta_.quote_literal(r[i]);
                }
                st += " WHERE " + dst_meta_.quote_ident(dst_names[key_i]) + " = ";
                st += (r[key_i] == "\\N") ? "NULL"
                                          : dst_meta_.quote_literal(r[key_i]);
                st += ";\n";
                append_script(st);
              }
            }
          }
          if (!ins_rows.empty() || !upd_rows.empty()) {
            std::vector<DataSyncBatch> bs;
            if (!ins_rows.empty()) {
              DataSyncBatch b;
              b.sql = ins_sql;
              b.rows = std::move(ins_rows);
              b.cols = cols.size();
              b.insert = true;
              b.col_types = ins_types;
              bs.push_back(std::move(b));
            }
            if (!upd_rows.empty() && !upd_sql.empty()) {
              DataSyncBatch b;
              b.sql = upd_sql;
              b.rows = std::move(upd_rows);
              b.cols = cols.size();
              b.col_types = upd_types;
              bs.push_back(std::move(b));
            }
            if (!emit_batches(bs)) return false;
          }
          if (opt.on_progress)
            opt.on_progress(t.name, report->rows_compared, report->inserts,
                            report->updates, report->deletes);
          last_pk = srs.rows.back()[key_i];
          first_batch = false;
          if (srs.rows.size() < fetch) break;
        }

        // 删除目标多余行：按目标主键 keyset 分批，查源端是否存在同主键
        if (!stop && opt.include_deletes && !report->cancelled) {
          std::string last_dpk;
          bool first_del = true;
          for (;;) {
            if (opt.is_cancelled && opt.is_cancelled()) {
              report->cancelled = true;
              break;
            }
            std::string cond = opt.where;
            if (!first_del) {
              std::string pkc = dst_meta_.quote_ident(dst_names[key_i]) + " > " +
                                dst_meta_.quote_literal(last_dpk);
              if (!cond.empty()) cond += " AND (" + pkc + ")";
              else cond = pkc;
            }
            const std::string w = cond.empty() ? std::string() : (" WHERE " + cond);
            std::ostringstream dq;
            if (dst_be == "sqlserver") {
              dq << "SELECT TOP " << chunk_rows << " " << dst_cols_q << " FROM " << qtgt
                 << w << " ORDER BY " << dst_meta_.quote_ident(dst_names[key_i]);
            } else if (dst_be == "oracle") {
              dq << "SELECT * FROM (SELECT " << dst_cols_q << " FROM " << qtgt << w
                 << " ORDER BY " << dst_meta_.quote_ident(dst_names[key_i])
                 << ") WHERE ROWNUM <= " << chunk_rows;
            } else {
              dq << "SELECT " << dst_cols_q << " FROM " << qtgt << w
                 << " ORDER BY " << dst_meta_.quote_ident(dst_names[key_i])
                 << " LIMIT " << chunk_rows;
            }
            ResultSet drs = dst_sess_.query(dq.str());
            if (!drs.ok || drs.rows.empty()) break;
            std::string tin;
            {
              std::set<std::string> seenv;
              for (size_t r = 0; r < drs.rows.size(); ++r) {
                const std::string& pv = drs.rows[r][key_i];
                if (pv == "\\N") continue;
                if (!seenv.insert(pv).second) continue;
                if (!tin.empty()) tin += ", ";
                tin += src_meta_.quote_literal(pv);
              }
            }
            std::set<std::string> src_keys;
            if (!tin.empty()) {
              std::string sw = src_meta_.quote_ident(cols[key_i].name) + " IN (" + tin + ")";
              if (!opt.where.empty()) sw = "(" + opt.where + ") AND (" + sw + ")";
              ResultSet sks = src_sess_.query(
                  "SELECT " + src_meta_.quote_ident(cols[key_i].name) + " FROM " + qsrc +
                  " WHERE " + sw);
              if (sks.ok) {
                for (const auto& kr : sks.rows) {
                  if (kr.empty()) continue;
                  std::string v = kr[0];
                  std::string canon;
                  if (is_numeric_type(cols[key_i].column_type) &&
                      canonical_numeric(v, &canon))
                    v = canon;
                  src_keys.insert(v);
                }
              }
            }
            std::vector<std::vector<DbSession::BatchValue>> del_rows;
            for (const auto& r : drs.rows) {
              const std::string k = make_key1(r);
              if (src_keys.find(k) != src_keys.end()) continue;
              ++report->deletes;
              del_rows.push_back(key_p(r));
              std::string st = "DELETE FROM " + qtgt + " WHERE " +
                               dst_meta_.quote_ident(dst_names[key_i]) + " = ";
              st += (r[key_i] == "\\N") ? "NULL"
                                        : dst_meta_.quote_literal(r[key_i]);
              st += ";\n";
              append_script(st);
            }
            if (!del_rows.empty()) {
              std::vector<DataSyncBatch> bs;
              DataSyncBatch b;
              b.sql = del_sql;
              b.rows = std::move(del_rows);
              b.cols = 1;
              b.col_types = del_types;
              bs.push_back(std::move(b));
              if (!emit_batches(bs)) return false;
            }
            if (opt.on_progress)
              opt.on_progress(t.name, report->rows_compared, report->inserts,
                              report->updates, report->deletes);
            last_dpk = drs.rows.back()[key_i];
            first_del = false;
            if (drs.rows.size() < chunk_rows) break;
          }
        }
        if (report->cancelled) return true;
        {
          DataSyncTableStat ts;
          ts.table = t.name;
          ts.compared = report->rows_compared - stat_cmp0;
          ts.inserts = report->inserts - stat_ins0;
          ts.updates = report->updates - stat_upd0;
          ts.deletes = report->deletes - stat_del0;
          report->table_stats.push_back(ts);
        }
        report->warnings.push_back("表 " + t.name + ": 比较 " +
                                   std::to_string(src_seen) + " 行");
        continue;
      }
    }

    // 读源表（按源后端方言限制行数）
    const std::string src_be = src_sess_.backend();
    const std::string dst_be2 = dst_sess_.backend();
    std::ostringstream sq;
    sq << "SELECT ";
    if (src_be == "sqlserver" && opt.max_rows > 0)
      sq << "TOP " << opt.max_rows << " ";
    for (size_t i = 0; i < cols.size(); ++i) {
      if (i) sq << ", ";
      sq << src_meta_.quote_ident(cols[i].name);
    }
    sq << " FROM " << src_meta_.quote_ident(src_schema) << "."
       << src_meta_.quote_ident(t.name);
    if (!opt.where.empty()) sq << " WHERE (" << opt.where << ")";
    if (opt.max_rows > 0) {
      if (src_be == "oracle") sq << " FETCH FIRST " << opt.max_rows << " ROWS ONLY";
      else if (src_be != "sqlserver") sq << " LIMIT " << opt.max_rows;
    }

    ResultSet src_rs = src_sess_.query(sq.str());
    if (!src_rs.ok) {
      report->warnings.push_back("读源表 " + t.name + " 失败: " + src_rs.error);
      continue;
    }

    // 读目标表（按目标后端方言限制行数）
    std::ostringstream dq;
    dq << "SELECT ";
    if (dst_be2 == "sqlserver" && opt.max_rows > 0)
      dq << "TOP " << opt.max_rows << " ";
    for (size_t i = 0; i < cols.size(); ++i) {
      if (i) dq << ", ";
      dq << dst_meta_.quote_ident(dst_names[i]);
    }
    dq << " FROM " << dst_meta_.quote_ident(dst_schema) << "."
       << dst_meta_.quote_ident(dst_table_name);
    if (!opt.where.empty()) dq << " WHERE (" << opt.where << ")";
    if (opt.max_rows > 0) {
      if (dst_be2 == "oracle") dq << " FETCH FIRST " << opt.max_rows << " ROWS ONLY";
      else if (dst_be2 != "sqlserver") dq << " LIMIT " << opt.max_rows;
    }

    ResultSet dst_rs = dst_sess_.query(dq.str());
    const bool dst_table_missing = !dst_rs.ok;
    if (dst_table_missing) {
      // 目标表还不存在（如 dry-run 未应用结构同步）→ 视为所有行都缺失，
      // 这样生成的 INSERT 在结构同步执行后可直接使用。
      report->warnings.push_back("目标表 " + t.name + " 不存在，全部行按新增处理");
      dst_rs.ok = true;        // 空结果集
      dst_rs.rows.clear();
    }

    // 找主键列索引
    std::vector<size_t> key_idx;
    for (const auto& k : keys) {
      for (size_t i = 0; i < cols.size(); ++i) {
        if (cols[i].name == k) { key_idx.push_back(i); break; }
      }
    }

    auto make_key = [&](const std::vector<std::string>& row) {
      std::string k;
      for (size_t i = 0; i < key_idx.size(); ++i) {
        if (i) k += "\x1f";
        std::string v = (key_idx[i] < row.size()) ? row[key_idx[i]] : "";
        // 数值主键按数值规范化：SQLite 把 DECIMAL 主键存成 REAL，
        // 读回 "1" / "2.5"，MySQL/PG 读回 "1.00" / "2.50"，不规范化会
        // 把同一主键判成两条不同行，二次同步重复 INSERT。
        const std::string type = key_idx[i] < cols.size()
                                     ? cols[key_idx[i]].column_type : "";
        std::string canon;
        if (is_numeric_type(type) && canonical_numeric(v, &canon)) v = canon;
        k += v;
      }
      return k;
    };

    std::unordered_map<std::string, std::vector<std::string>> dst_rows;
    dst_rows.reserve(dst_rs.rows.size() * 2 + 1);
    for (const auto& r : dst_rs.rows) dst_rows.emplace(make_key(r), r);

    // 结构化批量写入 SQL（每个表 prepare 一次）；DeleteInsert 保持走脚本。
    const bool collect_batches = (opt.conflict == ConflictMode::Update);
    const std::string dst_table_q = dst_meta_.quote_ident(dst_schema) + "." +
                                    dst_meta_.quote_ident(dst_table_name);
    std::string ins_sql, upd_sql, del_sql;
    if (collect_batches) {
      ins_sql = "INSERT INTO " + dst_table_q + " (";
      for (size_t i = 0; i < cols.size(); ++i) {
        if (i) ins_sql += ", ";
        ins_sql += dst_meta_.quote_ident(dst_names[i]);
      }
      ins_sql += ") VALUES (";
      for (size_t i = 0; i < cols.size(); ++i) {
        if (i) ins_sql += ", ";
        ins_sql += dst_meta_.placeholder(i + 1);
      }
      ins_sql += ")";
      std::string set_part;
      size_t ph = 0;
      for (size_t i = 0; i < cols.size(); ++i) {
        if (std::find(key_idx.begin(), key_idx.end(), i) != key_idx.end())
          continue;
        if (!set_part.empty()) set_part += ", ";
        set_part += dst_meta_.quote_ident(dst_names[i]) + " = " +
                    dst_meta_.placeholder(++ph);
      }
      if (!set_part.empty()) {
        upd_sql = "UPDATE " + dst_table_q + " SET " + set_part + " WHERE ";
        for (size_t i = 0; i < key_idx.size(); ++i) {
          if (i) upd_sql += " AND ";
          upd_sql += dst_meta_.quote_ident(dst_names[key_idx[i]]) + " = " +
                     dst_meta_.placeholder(++ph);
        }
      }
      del_sql = "DELETE FROM " + dst_table_q + " WHERE ";
      for (size_t i = 0; i < key_idx.size(); ++i) {
        if (i) del_sql += " AND ";
        del_sql += dst_meta_.quote_ident(dst_names[key_idx[i]]) + " = " +
                   dst_meta_.placeholder(i + 1);
      }
    }
    std::vector<std::vector<DbSession::BatchValue>> ins_rows, upd_rows,
        del_rows;
    auto to_bv = [](const std::string& v) {
      if (v == "\\N") return DbSession::BatchValue();
      return DbSession::BatchValue(v);
    };
    auto key_params = [&](const std::vector<std::string>& r) {
      std::vector<DbSession::BatchValue> row;
      row.reserve(key_idx.size());
      for (size_t i = 0; i < key_idx.size(); ++i)
        row.push_back(to_bv(key_idx[i] < r.size() ? r[key_idx[i]]
                                                  : std::string()));
      return row;
    };
    auto insert_params = [&](const std::vector<std::string>& r) {
      std::vector<DbSession::BatchValue> row;
      row.reserve(cols.size());
      for (size_t i = 0; i < cols.size(); ++i)
        row.push_back(to_bv(i < r.size() ? r[i] : std::string()));
      return row;
    };
    auto update_params = [&](const std::vector<std::string>& r) {
      std::vector<DbSession::BatchValue> row;
      row.reserve(cols.size());
      for (size_t i = 0; i < cols.size(); ++i) {
        if (std::find(key_idx.begin(), key_idx.end(), i) != key_idx.end())
          continue;
        row.push_back(to_bv(i < r.size() ? r[i] : std::string()));
      }
      for (size_t i = 0; i < key_idx.size(); ++i)
        row.push_back(to_bv(key_idx[i] < r.size() ? r[key_idx[i]]
                                                  : std::string()));
      return row;
    };

    const uint64_t stat_cmp0 = report->rows_compared;
    const uint64_t stat_ins0 = report->inserts;
    const uint64_t stat_upd0 = report->updates;
    const uint64_t stat_del0 = report->deletes;
    std::unordered_set<std::string> seen;
    seen.reserve(src_rs.rows.size() * 2 + 1);
    for (const auto& r : src_rs.rows) {
      ++report->rows_compared;
      const std::string k = make_key(r);
      seen.insert(k);
      auto it = dst_rows.find(k);
      if (it == dst_rows.end()) {
        report->diffs.push_back({RowDiffKind::MissingInTarget, t.name, k, r, {}});
        ++report->inserts;
        if (collect_batches) ins_rows.push_back(insert_params(r));
        script << "INSERT INTO " << dst_meta_.quote_ident(dst_schema) << "."
               << dst_meta_.quote_ident(dst_table_name) << " (";
        for (size_t i = 0; i < cols.size(); ++i) {
          if (i) script << ", ";
          script << dst_meta_.quote_ident(dst_names[i]);
        }
        script << ") VALUES (";
        for (size_t i = 0; i < r.size(); ++i) {
          if (i) script << ", ";
          if (r[i] == "\\N") script << "NULL";
          else script << dst_meta_.quote_literal(r[i]);
        }
        script << ");\n";
      } else if (!rows_equal(r, it->second, cols)) {
        report->diffs.push_back({RowDiffKind::ValueDiff, t.name, k, r, it->second});
        ++report->updates;

        auto emit_insert = [&]() {
          script << "INSERT INTO " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(dst_table_name) << " (";
          for (size_t i = 0; i < cols.size(); ++i) {
            if (i) script << ", ";
            script << dst_meta_.quote_ident(dst_names[i]);
          }
          script << ") VALUES (";
          for (size_t i = 0; i < r.size(); ++i) {
            if (i) script << ", ";
            if (r[i] == "\\N") script << "NULL";
            else script << dst_meta_.quote_literal(r[i]);
          }
          script << ");\n";
        };

        if (opt.conflict == ConflictMode::DeleteInsert) {
          // 先删后插：兼容触发器、生成列等 UPDATE 处理不了的场景
          script << "DELETE FROM " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(dst_table_name) << " WHERE ";
          for (size_t i = 0; i < key_idx.size(); ++i) {
            if (i) script << " AND ";
            script << dst_meta_.quote_ident(dst_names[key_idx[i]]) << " = "
                   << dst_meta_.quote_literal(r[key_idx[i]]);
          }
          script << ";\n";
          emit_insert();
          continue;
        }

        if (collect_batches) upd_rows.push_back(update_params(r));
        script << "UPDATE " << dst_meta_.quote_ident(dst_schema) << "."
               << dst_meta_.quote_ident(dst_table_name) << " SET ";
        bool first_set = true;
        for (size_t i = 0; i < cols.size(); ++i) {
          if (std::find(key_idx.begin(), key_idx.end(), i) != key_idx.end()) continue;
          if (!first_set) script << ", ";
          first_set = false;
          script << dst_meta_.quote_ident(dst_names[i]) << " = ";
          if (r[i] == "\\N") script << "NULL";
          else script << dst_meta_.quote_literal(r[i]);
        }
        script << " WHERE ";
        for (size_t i = 0; i < key_idx.size(); ++i) {
          if (i) script << " AND ";
          script << dst_meta_.quote_ident(dst_names[key_idx[i]]) << " = "
                 << dst_meta_.quote_literal(r[key_idx[i]]);
        }
        script << ";\n";
      }
    }

    if (opt.include_deletes) {
      for (const auto& kv : dst_rows) {
      const auto& k = kv.first;
      const auto& r = kv.second;
        if (seen.find(k) == seen.end()) {
          report->diffs.push_back({RowDiffKind::ExtraInTarget, t.name, k, {}, r});
          ++report->deletes;
          if (collect_batches) del_rows.push_back(key_params(r));
          script << "DELETE FROM " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(dst_table_name) << " WHERE ";
          for (size_t i = 0; i < key_idx.size(); ++i) {
            if (i) script << " AND ";
            script << dst_meta_.quote_ident(dst_names[key_idx[i]]) << " = "
                   << dst_meta_.quote_literal(r[key_idx[i]]);
          }
          script << ";\n";
        }
      }
    }
    if (collect_batches) {
      const std::string dst_be = dst_sess_.backend();
      auto ttype = [&](size_t i) {
        return translate_column_type_for_backend(dst_be, cols[i].column_type);
      };
      if (!ins_rows.empty()) {
        DataSyncBatch b;
        b.sql = ins_sql;
        b.rows = std::move(ins_rows);
        b.cols = cols.size();
        b.insert = true;
        for (size_t i = 0; i < cols.size(); ++i) b.col_types.push_back(ttype(i));
        report->batches.push_back(std::move(b));
      }
      if (!upd_rows.empty() && !upd_sql.empty()) {
        DataSyncBatch b;
        b.sql = upd_sql;
        b.rows = std::move(upd_rows);
        b.cols = cols.size();
        for (size_t i = 0; i < cols.size(); ++i) {
          if (std::find(key_idx.begin(), key_idx.end(), i) != key_idx.end())
            continue;
          b.col_types.push_back(ttype(i));
        }
        for (size_t i = 0; i < key_idx.size(); ++i)
          b.col_types.push_back(ttype(key_idx[i]));
        report->batches.push_back(std::move(b));
      }
      if (!del_rows.empty()) {
        DataSyncBatch b;
        b.sql = del_sql;
        b.rows = std::move(del_rows);
        b.cols = key_idx.size();
        for (size_t i = 0; i < key_idx.size(); ++i)
          b.col_types.push_back(ttype(key_idx[i]));
        report->batches.push_back(std::move(b));
      }
    }
    {
      DataSyncTableStat ts;
      ts.table = t.name;
      ts.compared = report->rows_compared - stat_cmp0;
      ts.inserts = report->inserts - stat_ins0;
      ts.updates = report->updates - stat_upd0;
      ts.deletes = report->deletes - stat_del0;
      report->table_stats.push_back(ts);
    }
    report->warnings.push_back("表 " + t.name + ": 比较 " + std::to_string(src_rs.rows.size()) +
                               " 行");
  }

  report->sql_script = script.str();
  return true;
}

bool DataSyncService::apply(const std::string& sql_script,
                            std::vector<std::string>* failures,
                            std::string* err, size_t commit_batch) {
  (void)err;
  std::istringstream in(sql_script);
  std::string line, stmt;
  size_t stmts_in_tx = 0;
  bool tx_open = false;

  auto exec = [&](const std::string& sql) {
    ResultSet rs = dst_sess_.query(sql);
    if (!rs.ok) {
      failures->push_back("执行失败: " + rs.error +
                          " | SQL: " + sql.substr(0, 120));
      return false;
    }
    return true;
  };

  auto begin = [&]() { if (!tx_open) { exec("BEGIN"); tx_open = true; } };
  auto commit = [&]() {
    if (tx_open) { exec("COMMIT"); tx_open = false; stmts_in_tx = 0; }
  };

  // 分批提交：每 commit_batch 条语句一个事务（0 = 全部一个事务）
  const size_t batch = commit_batch ? commit_batch : SIZE_MAX;

  while (std::getline(in, line)) {
    size_t p = line.find_first_not_of(" \t");
    if (p != std::string::npos && line.compare(p, 2, "--") == 0) continue;
    stmt += line + "\n";
    if (!line.empty() && line.back() == ';') {
      if (!tx_open) begin();
      bool ok_stmt = exec(stmt);
      stmt.clear();
      ++stmts_in_tx;
      if (!ok_stmt) {
        // 一条失败 → 回滚本批，继续下一批（让其余数据仍能同步）
        if (tx_open) { exec("ROLLBACK"); tx_open = false; stmts_in_tx = 0; }
        continue;
      }
      if (stmts_in_tx >= batch) commit();
    }
  }
  commit();
  return failures->empty();
}


bool DataSyncService::apply_batches(
    const std::vector<DataSyncBatch>& batches,
    std::vector<std::string>* failures, std::string* err,
    size_t commit_batch) {
  (void)err;
  const std::string be = dst_sess_.backend();
  auto placeholder = [&be](size_t ordinal) -> std::string {
    if (be == "postgres") return "$" + std::to_string(ordinal);
    if (be == "oracle") return ":" + std::to_string(ordinal);
    return "?";
  };
  size_t max_ph = 60000;
  if (be == "sqlite") max_ph = 900;
  else if (be == "sqlserver") max_ph = 2000;
  if (be == "oracle") {
    dst_sess_.query("ALTER SESSION SET NLS_DATE_FORMAT = 'YYYY-MM-DD'");
    dst_sess_.query("ALTER SESSION SET NLS_TIMESTAMP_FORMAT = 'YYYY-MM-DD HH24:MI:SS.FF'");
  }
  auto lower_t = [](std::string t) {
    for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t;
  };
  auto norm_oracle_rows = [&](const DataSyncBatch& b,
                              std::vector<std::vector<DbSession::BatchValue>>* rows) {
    if (be != "oracle" || b.col_types.empty()) return;
    for (size_t r = 0; r < rows->size(); ++r) {
      auto& row = (*rows)[r];
      for (size_t c = 0; c < row.size() && c < b.col_types.size(); ++c) {
        if (row[c].is_null) continue;
        const std::string tt = lower_t(b.col_types[c]);
        if (tt == "date")
          row[c].text = normalize_date_text(row[c].text);
        else if (tt.rfind("timestamp", 0) == 0 || tt.rfind("datetime", 0) == 0)
          row[c].text = normalize_datetime_text(row[c].text);
      }
    }
  };
  for (const auto& batch : batches) {
    if (batch.rows.empty()) continue;
    if (batch.insert && batch.cols > 0 && be != "oracle") {
      // multi-row INSERT：一条语句一次 execute_batch，极大减少网络往返
      size_t max_rows = std::max<size_t>(1, max_ph / batch.cols);
      max_rows = std::min<size_t>(max_rows, 5000);
      if (commit_batch > 0) max_rows = std::min(max_rows, commit_batch);
      const size_t vpos = batch.sql.find("VALUES (");
      // head 只到 "VALUES "（不含 '('），下面每行自己拼 "(...)"。
      const std::string head =
          (vpos == std::string::npos) ? batch.sql : batch.sql.substr(0, vpos + 7);
      size_t start = 0;
      while (start < batch.rows.size()) {
        const size_t end = std::min(start + max_rows, batch.rows.size());
        std::string sql = head;
        std::vector<DbSession::BatchValue> flat;
        flat.reserve((end - start) * batch.cols);
        for (size_t r = start; r < end; ++r) {
          if (r > start) sql += ", ";
          sql += "(";
          for (size_t c = 0; c < batch.cols; ++c) {
            if (c) sql += ", ";
            sql += placeholder((r - start) * batch.cols + c + 1);
          }
          sql += ")";
          for (const auto& v : batch.rows[r]) flat.push_back(v);
        }
        std::vector<std::vector<DbSession::BatchValue>> one;
        one.push_back(std::move(flat));
        DbSession::BatchWriteResult r =
            dst_sess_.execute_batch(sql, one, /*atomic=*/true);
        if (!r.ok) {
          failures->push_back("执行失败: " + r.error + " | SQL: " +
                              batch.sql.substr(0, 120));
        }
        start = end;
      }
    } else {
      const size_t chunk = commit_batch ? commit_batch : batch.rows.size();
      size_t start = 0;
      while (start < batch.rows.size()) {
        const size_t end = std::min(start + chunk, batch.rows.size());
        std::vector<std::vector<DbSession::BatchValue>> rows(
            batch.rows.begin() + static_cast<std::ptrdiff_t>(start),
            batch.rows.begin() + static_cast<std::ptrdiff_t>(end));
        norm_oracle_rows(batch, &rows);
        DbSession::BatchWriteResult r =
            dst_sess_.execute_batch(batch.sql, rows, /*atomic=*/true);
        if (!r.ok) {
          failures->push_back("执行失败: " + r.error + " | SQL: " +
                              batch.sql.substr(0, 120));
        }
        start = end;
      }
    }
  }
  return failures->empty();
}

}  // namespace uvcat
