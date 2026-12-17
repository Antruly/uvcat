/**
 * SQL 自动补全实现 —— 见 include/uvcat/db/sql_complete.h。
 */
#include "uvcat/db/sql_complete.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>

namespace uvcat {

namespace {

std::string lower_s(std::string s) {
  for (char& c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string upper_s(std::string s) {
  for (char& c : s)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

std::string trim_right(const std::string& s) {
  size_t e = s.size();
  while (e > 0 && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(0, e);
}

bool starts_with_ci(const std::string& s, const std::string& prefix) {
  if (prefix.size() > s.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(s[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i])))
      return false;
  }
  return true;
}

bool is_word_char(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '$';
}

struct Tok {
  std::string text;
  bool ident;
  bool quoted;
  Tok() : ident(false), quoted(false) {}
  Tok(const std::string& t, bool id, bool q) : text(t), ident(id), quoted(q) {}
};

/// 轻量词法：跳过空白、注释、字符串常量；引用标识符去掉引号。
std::vector<Tok> tokenize(const std::string& sql) {
  std::vector<Tok> out;
  const size_t n = sql.size();
  size_t i = 0;
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(sql[i]);
    if (std::isspace(c)) { ++i; continue; }
    if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
      while (i < n && sql[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
      i += 2;
      while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
      if (i + 1 < n) i += 2;
      continue;
    }
    if (c == '\'') {
      ++i;
      while (i < n) {
        if (sql[i] == '\'' && i + 1 < n && sql[i + 1] == '\'') { i += 2; continue; }
        if (sql[i] == '\\' && i + 1 < n) { i += 2; continue; }
        if (sql[i] == '\'') { ++i; break; }
        ++i;
      }
      continue;
    }
    if (c == '`' || c == '"') {
      const char q = sql[i++];
      std::string txt;
      while (i < n) {
        if (sql[i] == q) {
          if (i + 1 < n && sql[i + 1] == q) { txt += q; i += 2; continue; }
          ++i;
          break;
        }
        txt += sql[i++];
      }
      out.push_back(Tok{txt, true, true});
      continue;
    }
    if (c == '[') {
      ++i;
      std::string txt;
      while (i < n) {
        if (sql[i] == ']') {
          if (i + 1 < n && sql[i + 1] == ']') { txt += ']'; i += 2; continue; }
          ++i;
          break;
        }
        txt += sql[i++];
      }
      out.push_back(Tok{txt, true, true});
      continue;
    }
    if (is_word_char(c)) {
      std::string w;
      while (i < n && is_word_char(static_cast<unsigned char>(sql[i])))
        w += sql[i++];
      out.push_back(Tok{w, true, false});
      continue;
    }
    out.push_back(Tok{std::string(1, static_cast<char>(c)), false, false});
    ++i;
  }
  return out;
}

struct TableRef {
  std::string table;
  std::string alias;
};

bool is_clause_stop(const std::string& up) {
  static const char* kStops[] = {
      "WHERE", "JOIN", "LEFT", "RIGHT", "INNER", "OUTER", "FULL", "CROSS",
      "ON", "USING", "SET", "VALUES", "GROUP", "ORDER", "HAVING", "LIMIT",
      "OFFSET", "UNION", "AND", "OR", "AS", "FROM", "INTO", "UPDATE",
      "DELETE", "INSERT", "SELECT", "FOR", "RETURNING", "WINDOW", "FETCH",
      "LATERAL", "WITH", "RECURSIVE", "TOP", "DISTINCT", "ALL", "BY", NULL};
  for (size_t i = 0; kStops[i]; ++i)
    if (up == kStops[i]) return true;
  return false;
}

/// 解析一个表引用（schema.table 取最后一段，带可选别名），返回下一个位置。
size_t parse_table_ref(const std::vector<Tok>& toks, size_t j,
                       TableRef* out) {
  if (j >= toks.size() || !toks[j].ident) return j;
  std::string table = toks[j].text;
  size_t k = j + 1;
  while (k + 1 < toks.size() && !toks[k].ident && toks[k].text == "." &&
         toks[k + 1].ident) {
    table = toks[k + 1].text;
    k += 2;
  }
  std::string alias;
  if (k < toks.size() && toks[k].ident && !toks[k].quoted &&
      upper_s(toks[k].text) == "AS") {
    ++k;
    if (k < toks.size() && toks[k].ident) {
      alias = toks[k].text;
      ++k;
    }
  } else if (k < toks.size() && toks[k].ident &&
             (toks[k].quoted || !is_clause_stop(upper_s(toks[k].text)))) {
    // 别名不能是关键字
    if (toks[k].quoted || upper_s(toks[k].text).size() > 0) {
      alias = toks[k].text;
      ++k;
    }
  }
  out->table = table;
  out->alias = alias;
  return k;
}

std::vector<TableRef> extract_table_refs(const std::vector<Tok>& toks) {
  std::vector<TableRef> refs;
  for (size_t i = 0; i < toks.size(); ++i) {
    if (!toks[i].ident || toks[i].quoted) continue;
    const std::string up = upper_s(toks[i].text);
    if (up != "FROM" && up != "JOIN" && up != "UPDATE" && up != "INTO")
      continue;
    size_t j = i + 1;
    while (j < toks.size()) {
      TableRef ref;
      size_t next = parse_table_ref(toks, j, &ref);
      if (next == j) break;
      if (!ref.table.empty()) refs.push_back(ref);
      j = next;
      // FROM a, b, c：逗号继续下一个表引用
      if (j < toks.size() && !toks[j].ident && toks[j].text == ",") {
        ++j;
        continue;
      }
      break;
    }
  }
  return refs;
}

void add_keywords(const std::string& prefix, std::vector<CompletionItem>* out) {
  static const char* kKeywords[] = {
      "SELECT", "FROM", "WHERE", "GROUP", "BY", "HAVING", "ORDER", "LIMIT",
      "OFFSET", "INSERT", "INTO", "VALUES", "UPDATE", "SET", "DELETE",
      "CREATE", "TABLE", "VIEW", "INDEX", "ALTER", "DROP", "JOIN", "LEFT",
      "RIGHT", "INNER", "OUTER", "ON", "AS", "DISTINCT", "UNION", "ALL",
      "AND", "OR", "NOT", "NULL", "IS", "IN", "EXISTS", "LIKE", "BETWEEN",
      "CASE", "WHEN", "THEN", "ELSE", "END", "ASC", "DESC", "PRIMARY",
      "KEY", "FOREIGN", "REFERENCES", "CHECK", "UNIQUE", "DEFAULT",
      "CONSTRAINT", "AUTO_INCREMENT", "CASCADE", "TRUNCATE", NULL};
  for (size_t i = 0; kKeywords[i]; ++i) {
    if (starts_with_ci(kKeywords[i], prefix))
      out->push_back(CompletionItem{kKeywords[i], "keyword", ""});
  }
  static const char* kFunctions[] = {
      "COUNT", "SUM", "AVG", "MIN", "MAX", "COALESCE", "IFNULL", "CAST",
      "CONCAT", "NOW", "CURRENT_TIMESTAMP", "LENGTH", "SUBSTR", "UPPER",
      "LOWER", "ROUND", "ABS", NULL};
  for (size_t i = 0; kFunctions[i]; ++i) {
    if (starts_with_ci(kFunctions[i], prefix))
      out->push_back(CompletionItem{kFunctions[i], "function", ""});
  }
}

int kind_priority(const std::string& kind) {
  if (kind == "column") return 0;
  if (kind == "table") return 1;
  if (kind == "view") return 2;
  if (kind == "routine") return 3;
  if (kind == "schema") return 4;
  if (kind == "keyword") return 5;
  if (kind == "function") return 6;
  return 7;
}

}  // namespace

bool complete_sql(MetadataProvider& meta, const CompleteOptions& opt,
                  CompleteResult* out) {
  if (!out) return false;
  *out = CompleteResult();
  CompleteResult& r = *out;
  if (opt.cursor < -1 || opt.cursor > static_cast<int>(opt.sql.size())) {
    r.error = "cursor 超出 SQL 长度范围";
    return false;
  }
  int cursor = opt.cursor < 0 ? static_cast<int>(opt.sql.size()) : opt.cursor;
  int limit = opt.limit <= 0 ? 20 : (opt.limit > 200 ? 200 : opt.limit);

  const std::string raw_before = opt.sql.substr(0, cursor);
  const std::vector<TableRef> all_refs = extract_table_refs(tokenize(opt.sql));
  // 当前正在输入的词（最后一个标识符片段）
  size_t pstart = raw_before.size();
  while (pstart > 0 &&
         is_word_char(static_cast<unsigned char>(raw_before[pstart - 1])))
    --pstart;
  r.prefix = raw_before.substr(pstart);
  std::string before = raw_before.substr(0, pstart);

  // 点号上下文：前面非空白字符是 '.'，往前取限定符（支持 `x` "x" [x]）
  std::string bref = trim_right(before);
  bool has_dot = false;
  if (!bref.empty() && bref.back() == '.') {
    has_dot = true;
    bref.pop_back();
    // 去掉点号前面的空白
    while (!bref.empty() &&
           std::isspace(static_cast<unsigned char>(bref.back())))
      bref.pop_back();
    std::string q;
    if (!bref.empty()) {
      const char last = bref.back();
      if (last == '`' || last == '"') {
        size_t pos = bref.size() - 1;
        while (pos > 0) {
          --pos;
          if (bref[pos] == last &&
              (pos == 0 || bref[pos - 1] != last)) break;
        }
        if (bref[pos] == last) q = bref.substr(pos + 1, bref.size() - pos - 2);
      } else if (last == ']') {
        size_t pos = bref.rfind('[');
        if (pos != std::string::npos)
          q = bref.substr(pos + 1, bref.size() - pos - 2);
      } else {
        size_t pos = bref.size();
        while (pos > 0 && is_word_char(static_cast<unsigned char>(bref[pos - 1])))
          --pos;
        q = bref.substr(pos);
      }
    }
    r.qualifier = q;
    if (!q.empty()) before = bref.substr(0, bref.size() - q.size() - 1);
  }

  const bool can_meta = !opt.schema.empty();
  std::vector<TableInfo> tables;
  std::vector<ViewInfo> views;
  std::string err;
  if (can_meta) {
    if (!meta.list_tables(opt.schema, &tables, &err)) {
      r.error = "读取表列表失败: " + err;
      return false;
    }
    if (!meta.list_views(opt.schema, &views, &err)) {
      // 视图列表拿不到时不影响表/列补全
      views.clear();
    }
  }
  auto is_view_type = [](const TableInfo& t) {
    const std::string u = upper_s(t.type);
    return u.find("VIEW") != std::string::npos;
  };
  struct ObjEntry { std::string name; std::string kind; };
  std::vector<ObjEntry> objects;
  std::set<std::string> seen_obj;
  for (const auto& t : tables) {
    const std::string kind = is_view_type(t) ? "view" : "table";
    const std::string key = lower_s(t.name);
    if (seen_obj.count(key)) continue;
    seen_obj.insert(key);
    objects.push_back(ObjEntry{t.name, kind});
  }
  for (const auto& v : views) {
    const std::string key = lower_s(v.name);
    if (seen_obj.count(key)) continue;
    seen_obj.insert(key);
    objects.push_back(ObjEntry{v.name, "view"});
  }
  auto find_actual_table = [&](const std::string& name,
                               std::string* actual) -> bool {
    for (const auto& o : objects)
      if (lower_s(o.name) == lower_s(name)) { *actual = o.name; return true; }
    return false;
  };

  auto add_columns = [&](const std::string& table,
                         std::vector<CompletionItem>* dst) {
    std::string actual = table;
    if (can_meta) find_actual_table(table, &actual);
    std::vector<ColumnInfo> cols;
    std::string cerr;
    if (!meta.list_columns(opt.schema, actual, &cols, &cerr)) return;
    for (const auto& c : cols) {
      if (!starts_with_ci(c.name, r.prefix)) continue;
      dst->push_back(CompletionItem{
          c.name, "column",
          c.column_type.empty() ? c.data_type : c.column_type});
    }
  };
  auto add_objects = [&](std::vector<CompletionItem>* dst) {
    for (const auto& o : objects) {
      if (!starts_with_ci(o.name, r.prefix)) continue;
      dst->push_back(CompletionItem{o.name, o.kind, ""});
    }
  };

  std::vector<CompletionItem> items;
  if (has_dot) {
    // 1) 别名 / 表名 → 列；2) schema 名 → 该 schema 的表与视图
    const std::vector<TableRef>& refs = all_refs;
    std::string table_for_q;
    for (const auto& tr : refs) {
      if (!tr.alias.empty() && lower_s(tr.alias) == lower_s(r.qualifier)) {
        table_for_q = tr.table;
        break;
      }
    }
    if (table_for_q.empty() && can_meta) {
      std::string actual;
      if (find_actual_table(r.qualifier, &actual)) table_for_q = actual;
    }
    if (!table_for_q.empty()) {
      r.context = "column";
      add_columns(table_for_q, &items);
    } else if (can_meta) {
      // schema 限定：先看当前 schema，再看其它 schema
      bool is_schema = lower_s(r.qualifier) == lower_s(opt.schema);
      if (!is_schema) {
        std::vector<SchemaInfo> schemas;
        std::string serr;
        if (meta.list_schemas(&schemas, &serr)) {
          for (const auto& s : schemas)
            if (lower_s(s.name) == lower_s(r.qualifier)) { is_schema = true; break; }
        }
      }
      if (is_schema) {
        r.context = "table";
        if (lower_s(r.qualifier) == lower_s(opt.schema)) {
          add_objects(&items);
        } else {
          std::vector<TableInfo> ts;
          std::vector<ViewInfo> vs;
          std::string e2;
          if (meta.list_tables(r.qualifier, &ts, &e2))
            for (const auto& t : ts)
              if (starts_with_ci(t.name, r.prefix))
                items.push_back(CompletionItem{
                    t.name, is_view_type(t) ? "view" : "table", ""});
          if (meta.list_views(r.qualifier, &vs, &e2))
            for (const auto& v : vs)
              if (starts_with_ci(v.name, r.prefix))
                items.push_back(CompletionItem{v.name, "view", ""});
        }
      } else {
        r.context = "column";
      }
    } else {
      r.context = "column";
    }
  } else {
    std::vector<Tok> toks = tokenize(before);
    const std::vector<TableRef>& refs = all_refs;
    // 最后一个出现的关键字
    std::string last_kw;
    for (size_t i = toks.size(); i > 0; --i) {
      const Tok& t = toks[i - 1];
      if (!t.ident || t.quoted) continue;
      const std::string up = upper_s(t.text);
      if (up == "SELECT" || up == "FROM" || up == "WHERE" || up == "JOIN" ||
          up == "ON" || up == "AND" || up == "OR" || up == "SET" ||
          up == "BY" || up == "GROUP" || up == "ORDER" || up == "HAVING" ||
          up == "LIMIT" || up == "OFFSET" || up == "VALUES" || up == "INTO" ||
          up == "UPDATE" || up == "DELETE" || up == "INSERT" || up == "CALL" ||
          up == "EXEC" || up == "EXECUTE" || up == "UNION" || up == "ALL" ||
          up == "DISTINCT" || up == "WHEN" || up == "THEN" || up == "ELSE" ||
          up == "AS" || up == "USING") {
        last_kw = up;
        break;
      }
    }
    if (last_kw == "CALL" || last_kw == "EXEC" || last_kw == "EXECUTE") {
      r.context = "routine";
      if (can_meta) {
        std::vector<RoutineInfo> routines;
        std::string rerr;
        if (meta.list_routines(opt.schema, &routines, &rerr)) {
          for (const auto& x : routines) {
            if (!starts_with_ci(x.name, r.prefix)) continue;
            items.push_back(CompletionItem{x.name, "routine", x.type});
          }
        }
      }
    } else if (last_kw == "FROM" || last_kw == "JOIN" || last_kw == "INTO" ||
               last_kw == "UPDATE") {
      r.context = "table";
      if (can_meta) add_objects(&items);
    } else if (!toks.empty() && (last_kw == "SET" || last_kw == "WHERE" ||
                                 last_kw == "ON" || last_kw == "BY" ||
                                 last_kw == "AND" || last_kw == "OR" ||
                                 last_kw == "HAVING" || last_kw == "SELECT")) {
      if (can_meta && !refs.empty()) {
        r.context = "column";
        std::set<std::string> seen_tables;
        for (const auto& tr : refs) {
          const std::string key = lower_s(tr.table);
          if (seen_tables.count(key)) continue;
          seen_tables.insert(key);
          add_columns(tr.table, &items);
        }
        add_keywords(r.prefix, &items);
      } else {
        r.context = "keyword";
        add_keywords(r.prefix, &items);
      }
    } else {
      r.context = "keyword";
      add_keywords(r.prefix, &items);
    }
  }

  // 去重 + 稳定排序 + 截断
  std::set<std::string> seen;
  std::vector<CompletionItem> uniq;
  for (const auto& it : items) {
    const std::string key =
        it.kind + "\x1f" + lower_s(it.text) + "\x1f" + it.detail;
    if (seen.count(key)) continue;
    seen.insert(key);
    uniq.push_back(it);
  }
  std::stable_sort(uniq.begin(), uniq.end(),
                   [](const CompletionItem& a, const CompletionItem& b) {
                     const int pa = kind_priority(a.kind);
                     const int pb = kind_priority(b.kind);
                     if (pa != pb) return pa < pb;
                     return lower_s(a.text) < lower_s(b.text);
                   });
  if (static_cast<int>(uniq.size()) > limit) {
    r.truncated = true;
    uniq.resize(static_cast<size_t>(limit));
  }
  r.items = std::move(uniq);
  r.ok = true;
  return true;
}

}  // namespace uvcat
