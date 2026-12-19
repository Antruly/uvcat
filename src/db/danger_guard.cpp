#include "uvcat/db/danger_guard.h"

#include <cctype>
#include <sstream>
#include <vector>

namespace uvcat {
namespace {
std::string lower_a(std::string s) {
  for (size_t i = 0; i < s.size(); ++i)
    if (s[i] >= 'A' && s[i] <= 'Z') s[i] = static_cast<char>(s[i] - 'A' + 'a');
  return s;
}
struct Stmt { std::vector<std::string> words; };
std::vector<Stmt> split_words(const std::string& sql) {
  std::vector<Stmt> out;
  Stmt cur;
  size_t i = 0, n = sql.size();
  while (i < n) {
    const char c = sql[i];
    if (c == '\'' || c == '"' || c == '`') {
      const char q = c; ++i;
      while (i < n) {
        if (sql[i] == '\\' && i + 1 < n) { i += 2; continue; }
        if (sql[i] == q) {
          if (i + 1 < n && sql[i + 1] == q) { i += 2; continue; }
          ++i; break;
        }
        ++i;
      }
      continue;
    }
    if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
      while (i < n && sql[i] != '\n') ++i; continue;
    }
    if (c == '#') { while (i < n && sql[i] != '\n') ++i; continue; }
    if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
      // MySQL 可执行注释 /*!50000 ... */ 的内容会被数据库执行，必须按 SQL 词法解析
      if (i + 2 < n && sql[i + 2] == '!') {
        i += 3;
        while (i < n && std::isdigit(static_cast<unsigned char>(sql[i]))) ++i;
        continue;
      }
      i += 2;
      while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
      i = (i + 1 < n) ? i + 2 : n; continue;
    }
    if (c == ';') { out.push_back(cur); cur.words.clear(); ++i; continue; }
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '@' || c == '$') {
      size_t j = i;
      while (j < n && (std::isalnum(static_cast<unsigned char>(sql[j])) ||
                       sql[j] == '_' || sql[j] == '@' || sql[j] == '$')) ++j;
      cur.words.push_back(lower_a(sql.substr(i, j - i)));
      i = j; continue;
    }
    ++i;
  }
  if (!cur.words.empty()) out.push_back(cur);
  return out;
}
bool has_word(const Stmt& s, const char* w) {
  for (size_t i = 0; i < s.words.size(); ++i) if (s.words[i] == w) return true;
  return false;
}
}  // namespace

GuardVerdict analyze_dangerous_sql(const std::string& sql, const GuardConfig& cfg,
                                   bool enforce) {
  GuardVerdict v;
  std::vector<Stmt> stmts = split_words(sql);
  for (size_t si = 0; si < stmts.size(); ++si) {
    const Stmt& s = stmts[si];
    if (s.words.empty()) continue;
    const bool is_drop = has_word(s, "drop");
    const bool is_del = has_word(s, "delete");
    const bool is_upd = has_word(s, "update");
    const bool is_trunc = has_word(s, "truncate");
    const bool has_where = has_word(s, "where");
    if (is_drop && (has_word(s, "database") || has_word(s, "schema"))) {
      v.risk = "critical"; v.rule = "drop_database";
      v.reason = "禁止删除数据库/Schema（DROP DATABASE/SCHEMA）";
      if (cfg.enabled && enforce && cfg.block_drop_database) v.blocked = true;
      return v;
    }
    if (is_trunc && cfg.block_truncate) {
      v.risk = "critical"; v.rule = "truncate";
      v.reason = "禁止 TRUNCATE 清空表";
      if (cfg.enabled && enforce) { v.blocked = true; return v; }
    }
    if (is_del && !has_where) {
      v.risk = "high"; v.rule = "delete_without_where";
      v.reason = "DELETE 必须带 WHERE 条件";
      if (cfg.enabled && enforce && cfg.block_delete_without_where) v.blocked = true;
      if (!v.blocked) return v;
      return v;
    }
    if (is_upd && !has_where) {
      v.risk = "high"; v.rule = "update_without_where";
      v.reason = "UPDATE 必须带 WHERE 条件";
      if (cfg.enabled && enforce && cfg.block_update_without_where) v.blocked = true;
      return v;
    }
    const bool sys_set =
        (has_word(s, "set") && (has_word(s, "global") || has_word(s, "persist") ||
                                has_word(s, "persist_only"))) ||
        (has_word(s, "alter") && has_word(s, "system")) ||
        has_word(s, "shutdown") || has_word(s, "flush") || has_word(s, "purge") ||
        has_word(s, "install") || has_word(s, "uninstall");
    if (sys_set) {
      v.risk = "critical"; v.rule = "system_settings";
      v.reason = "禁止修改数据库系统设置/全局参数";
      if (cfg.enabled && enforce && cfg.block_system_settings) v.blocked = true;
      return v;
    }
  }
  if (v.risk.empty()) v.risk = "low";
  return v;
}

GuardVerdict analyze_dangerous_op(const std::string& op, const std::string& kind,
                                  const GuardConfig& cfg, bool enforce) {
  GuardVerdict v;
  v.risk = "low";
  if (op == "drop" && kind == "database") {
    v.risk = "critical"; v.rule = "drop_database";
    v.reason = "禁止删除数据库（DROP DATABASE）";
    if (cfg.enabled && enforce && cfg.block_drop_database) v.blocked = true;
    return v;
  }
  if (op == "truncate" && kind == "table") {
    v.risk = "critical"; v.rule = "truncate";
    v.reason = "禁止 TRUNCATE 清空表";
    if (cfg.enabled && enforce && cfg.block_truncate) v.blocked = true;
    return v;
  }
  return v;
}

}  // namespace uvcat
