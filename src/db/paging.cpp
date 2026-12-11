/**
 * 结果分页 —— 按后端方言把用户 SQL 包一层。
 *
 * 唯一改写点是包裹本身：用户 SQL 原样放进子查询/内联视图，不参与任何
 * 拼接。分页边界值与用户参数一起按位置绑定；只有 SQL Server 的
 * OFFSET/FETCH 行数不能绑定参数（FreeTDS 要求整型字面量），才使用
 * 已校验过的无符号整数。
 */
#include "uvcat/db/paging.h"

#include <cctype>
#include <limits>

namespace uvcat {
namespace {

std::string upper(std::string s) {
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

/// 顶层（括号深度 0）的标识符，已转大写。字符串、引号标识符与注释被跳过。
std::vector<std::string> top_level_words(const std::string& sql) {
  std::vector<std::string> words;
  const size_t n = sql.size();
  size_t i = 0;
  int depth = 0;
  while (i < n) {
    const char c = sql[i];
    if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
      size_t e = sql.find('\n', i + 2);
      i = (e == std::string::npos) ? n : e + 1;
      continue;
    }
    if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
      size_t e = sql.find("*/", i + 2);
      i = (e == std::string::npos) ? n : e + 2;
      continue;
    }
    if (c == '\'' || c == '"' || c == '`') {
      const char q = c;
      ++i;
      while (i < n) {
        if (q == '\'' && sql[i] == '\\' && i + 1 < n) { i += 2; continue; }
        if (sql[i] == q) {
          if (i + 1 < n && sql[i + 1] == q) { i += 2; continue; }
          ++i;
          break;
        }
        ++i;
      }
      continue;
    }
    if (c == '[') {  // SQL Server 的标识符引号
      size_t e = sql.find(']', i + 1);
      i = (e == std::string::npos) ? n : e + 1;
      continue;
    }
    if (c == '(') { ++depth; ++i; continue; }
    if (c == ')') { if (depth > 0) --depth; ++i; continue; }
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      const size_t start = i;
      while (i < n && (std::isalnum(static_cast<unsigned char>(sql[i])) ||
                       sql[i] == '_' || sql[i] == '$')) {
        ++i;
      }
      if (depth == 0) words.push_back(upper(sql.substr(start, i - start)));
      continue;
    }
    ++i;
  }
  return words;
}

std::string placeholder_for(DbKind kind, size_t ordinal) {
  if (kind == DbKind::PostgreSQL) return "$" + std::to_string(ordinal);
  if (kind == DbKind::Oracle) return ":" + std::to_string(ordinal);
  return "?";
}

uint64_t sat_add(uint64_t a, uint64_t b) {
  return (a > std::numeric_limits<uint64_t>::max() - b)
             ? std::numeric_limits<uint64_t>::max()
             : a + b;
}

/// 包装子查询时两侧各留一个换行：用户 SQL 末尾若是行注释，`)` 不会被吞掉。
std::string wrap(const std::string& body, const std::string& suffix) {
  return "SELECT * FROM (\n" + body + "\n) " + suffix;
}

}  // namespace

std::string strip_trailing_semicolon(const std::string& sql) {
  size_t end = sql.size();
  while (end > 0) {
    const char c = sql[end - 1];
    if (std::isspace(static_cast<unsigned char>(c)) || c == ';') {
      --end;
    } else {
      break;
    }
  }
  return sql.substr(0, end);
}

bool has_top_level_order_by(const std::string& sql) {
  const auto words = top_level_words(sql);
  for (size_t i = 0; i + 1 < words.size(); ++i) {
    if (words[i] == "ORDER" && words[i + 1] == "BY") return true;
  }
  return false;
}

bool has_top_level_offset(const std::string& sql) {
  for (const auto& w : top_level_words(sql)) {
    if (w == "OFFSET") return true;
  }
  return false;
}

bool ends_with_top_level_clause(const std::string& sql,
                                const std::vector<std::string>& keywords) {
  const auto words = top_level_words(sql);
  if (words.empty()) return false;
  for (const auto& k : keywords) {
    if (words.back() == k) return true;
  }
  // FOR XML / FOR JSON 是收尾子句，后面还可能跟 PATH/AUTO/RAW 等词。
  for (size_t i = 0; i + 1 < words.size(); ++i) {
    if (words[i] == "FOR" &&
        (words[i + 1] == "XML" || words[i + 1] == "JSON")) return true;
  }
  return false;
}

bool build_page_sql(DbKind kind, const std::string& user_sql,
                    const std::vector<std::string>& user_params,
                    uint64_t offset, uint64_t fetch_limit,
                    PagingSql* out, std::string* err) {
  const std::string body = strip_trailing_semicolon(user_sql);
  if (body.empty()) {
    if (err) *err = "sql 不能为空";
    return false;
  }
  out->params = user_params;
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
    case DbKind::PostgreSQL:
    case DbKind::SQLite: {
      const std::string p_limit = placeholder_for(kind, user_params.size() + 1);
      const std::string p_offset = placeholder_for(kind, user_params.size() + 2);
      out->sql = wrap(body, "uv_page LIMIT " + p_limit + " OFFSET " + p_offset);
      out->params.push_back(std::to_string(fetch_limit));
      out->params.push_back(std::to_string(offset));
      return true;
    }
    case DbKind::Oracle: {
      // Oracle 11g 没有 OFFSET/FETCH，用 ROWNUM 两层；外层去掉 uv_rn 由调用方做。
      const uint64_t hi = sat_add(offset, fetch_limit);
      const std::string p_hi = placeholder_for(kind, user_params.size() + 1);
      const std::string p_lo = placeholder_for(kind, user_params.size() + 2);
      out->sql =
          "SELECT * FROM (SELECT uv_inner.*, ROWNUM uv_rn FROM (\n" + body +
          "\n) uv_inner WHERE ROWNUM <= " + p_hi + ") uv_page WHERE uv_rn > " + p_lo;
      out->params.push_back(std::to_string(hi));
      out->params.push_back(std::to_string(offset));
      return true;
    }
    case DbKind::SQLServer: {
      if (!has_top_level_order_by(body)) {
        if (err) {
          *err = "SQL Server 分页需要 ORDER BY：OFFSET/FETCH 要求语句带排序子句，"
                 "请为 SQL 指定 ORDER BY 后重试";
        }
        return false;
      }
      // 末尾若是 OPTION/FOR XML 这类必须收尾的子句，FETCH 插在后面就是语法错，
      // 这个场景无法靠包裹解决，明确拒绝而不是给出误导性的驱动错误。
      if (ends_with_top_level_clause(body, {"OPTION", "XML"})) {
        if (err) {
          *err = "SQL Server 分页不能改写以 OPTION/FOR XML 结尾的语句，"
                 "请去掉该子句或改用其它分页方式";
        }
        return false;
      }
      if (has_top_level_offset(body)) {
        if (err) *err = "SQL 已包含 OFFSET，不能再叠加分页";
        return false;
      }
      // 行数必须是整型字面量（FreeTDS 不接受绑定参数），来源是已校验的
      // uint64，不会引入用户输入。前缀换行同理防止行注释吞掉子句。
      out->sql = body + "\nOFFSET " + std::to_string(offset) +
                 " ROWS FETCH NEXT " + std::to_string(fetch_limit) + " ROWS ONLY";
      return true;
    }
    default:
      if (err) *err = "该后端不支持 SQL 分页";
      return false;
  }
}

bool build_count_sql(DbKind kind, const std::string& user_sql,
                     const std::vector<std::string>& user_params,
                     PagingSql* out, std::string* err) {
  std::string body = strip_trailing_semicolon(user_sql);
  if (body.empty()) {
    if (err) *err = "sql 不能为空";
    return false;
  }
  if (kind == DbKind::SQLServer) {
    // SQL Server 不允许派生表里出现「裸」ORDER BY；补一个恒等的
    // OFFSET 0 ROWS 即可（语义不变），否则 COUNT 会整体失败。
    if (has_top_level_order_by(body) && !has_top_level_offset(body)) {
      body += "\nOFFSET 0 ROWS";
    }
  }
  out->sql = "SELECT COUNT(*) FROM (\n" + body + "\n) uv_count";
  out->params = user_params;
  return true;
}

void strip_oracle_page_helper(ResultSet* rs) {
  if (!rs || rs->columns.empty()) return;
  if (upper(rs->columns.back().name) != "UV_RN") return;
  rs->columns.pop_back();
  for (auto& row : rs->rows) {
    if (!row.empty()) row.pop_back();
  }
}

}  // namespace uvcat
