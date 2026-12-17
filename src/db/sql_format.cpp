/**
 * SQL 美化实现 —— 见 include/uvcat/db/sql_format.h。
 *
 * 分两步：
 *   1. `tokenize()` 走一遍字符流，把输入拆成 token。字符串 / 注释 / 引号
 *      标识符 / 美元引用整体作为一个 token 保留原文（`raw=true`），后面
 *      排版时不再碰它们的内容与大小写。
 *   2. `emit()` 按 token 流排版：子句起始词换行、逗号换行、括号缩进、
 *      布尔运算符换行。
 *
 * 为什么不用 `split_sql()`：那个函数的目标是「切语句」，会把分号吃掉、
 * 并对空白做归一；美化要保留原文里的每个字符（除了刻意加的空格/换行）。
 * 但词法规则是一致的（引号、注释、美元引用、方括号），所以这里按同一套
 * 规则重新写一遍，注释里标出对应关系。
 */
#include "uvcat/db/sql_format.h"

#include <cctype>
#include <set>
#include <string>
#include <vector>

namespace uvcat {

namespace {

enum class TokKind {
  Word,      ///< 裸词（关键词或标识符）
  QuotedIdent,  ///< `x` / "x" / [x]：原样保留
  String,    ///< 'x' / E'x' / 美元引用：原样保留
  Number,
  Comment,   ///< -- … / # … / /* … */
  Punct,     ///< ( ) , ; . 等
  Space,
};

struct Token {
  Token() : kind(TokKind::Space), is_keyword(false), is_clause(false) {}
  Token(TokKind k, std::string t, std::string u, bool kw, bool cl)
      : kind(k), text(std::move(t)), upper(std::move(u)), is_keyword(kw),
        is_clause(cl) {}
  TokKind kind;
  std::string text;
  /// 仅 Word 有效：大写形式，供关键词判断
  std::string upper;
  bool is_keyword;
  /// 子句起始词（换行到 0 缩进）
  bool is_clause;
};

bool is_word_char(char c) {
  const unsigned char u = static_cast<unsigned char>(c);
  return std::isalnum(u) != 0 || c == '_' || c == '$';
}

bool is_word_start(char c) {
  const unsigned char u = static_cast<unsigned char>(c);
  return std::isalpha(u) != 0 || c == '_';
}

std::string upper_ascii(const std::string& s) {
  std::string o = s;
  for (char& c : o) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
  return o;
}

// 关键词表：只列 SQL 标准 + 各家常见关键字。不在表里的裸词按标识符处理
// （不改大小写）—— 表名、列名必须原样，这是美化的第一原则。
const std::set<std::string>& keyword_set() {
  static const std::set<std::string> kSet = {
      "SELECT", "FROM", "WHERE", "GROUP", "BY", "HAVING", "ORDER", "LIMIT",
      "OFFSET", "INSERT", "INTO", "VALUES", "UPDATE", "SET", "DELETE", "CREATE",
      "ALTER", "DROP", "TABLE", "VIEW", "INDEX", "TRIGGER", "PROCEDURE",
      "FUNCTION", "DATABASE", "SCHEMA", "JOIN", "INNER", "LEFT", "RIGHT",
      "OUTER", "FULL", "CROSS", "ON", "USING", "AS", "AND", "OR", "NOT", "IN",
      "EXISTS", "BETWEEN", "LIKE", "IS", "NULL", "TRUE", "FALSE", "DISTINCT",
      "UNION", "ALL", "INTERSECT", "EXCEPT", "CASE", "WHEN", "THEN", "ELSE",
      "END", "ASC", "DESC", "WITH", "RECURSIVE", "PRIMARY", "KEY", "FOREIGN",
      "REFERENCES", "UNIQUE", "CHECK", "DEFAULT", "CONSTRAINT", "CASCADE",
      "RESTRICT", "IF", "BEGIN", "COMMIT", "ROLLBACK", "TRANSACTION", "GRANT",
      "REVOKE", "TO", "FOR", "WHILE", "DECLARE", "RETURN", "RETURNS", "CALL",
      "EXEC", "EXECUTE", "START", "SAVEPOINT", "RELEASE", "EXPLAIN", "ANALYZE",
      "VACUUM", "TRUNCATE", "RENAME", "COLUMN", "ADD", "MODIFY", "CHANGE",
      "TYPE", "INT", "INTEGER", "BIGINT", "SMALLINT", "DECIMAL", "NUMERIC",
      "FLOAT", "DOUBLE", "REAL", "CHAR", "VARCHAR", "TEXT", "BLOB", "DATE",
      "TIME", "DATETIME", "TIMESTAMP", "BOOLEAN", "BOOL", "SERIAL", "JSON",
      "AUTO_INCREMENT", "IDENTITY", "OVER", "PARTITION", "WINDOW", "FETCH",
      "NEXT", "ROWS", "ONLY", "TOP", "LATERAL", "NATURAL", "GO", "RETURNING",
  };
  return kSet;
}

// 子句起始词：遇到就换行到 0 缩进。注意 "GROUP BY" / "ORDER BY" 是两词，
// 由 emit() 里 detector 合并处理（遇到 BY 且上一个是 GROUP/ORDER 时不
// 单独换行）。
const std::set<std::string>& clause_set() {
  static const std::set<std::string> kSet = {
      "SELECT", "FROM", "WHERE", "GROUP", "HAVING", "ORDER", "LIMIT",
      "OFFSET", "INSERT", "VALUES", "UPDATE", "SET", "DELETE", "UNION",
      "INTERSECT", "EXCEPT", "CREATE", "ALTER", "DROP", "WITH", "RETURNING",
  };
  return kSet;
}

/// 词法拆分。返回 false 表示引号 / 注释未闭合。
bool tokenize(const std::string& s, SqlDialect d, std::vector<Token>* out,
              std::string* err) {
  size_t i = 0;
  const size_t n = s.size();
  auto at = [&](size_t k) { return k < n ? s[k] : '\0'; };

  while (i < n) {
    const char c = s[i];

    // 空白
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      size_t j = i;
      while (j < n && (s[j] == ' ' || s[j] == '\t' || s[j] == '\r' ||
                       s[j] == '\n')) {
        ++j;
      }
      out->push_back(Token{TokKind::Space, s.substr(i, j - i), "", false, false});
      i = j;
      continue;
    }

    // 行注释：-- 到行尾；MySQL 还有 #
    if (c == '-' && at(i + 1) == '-') {
      size_t j = i;
      while (j < n && s[j] != '\n') ++j;
      out->push_back(Token{TokKind::Comment, s.substr(i, j - i), "", false, false});
      i = j;
      continue;
    }
    if (c == '#' && d == SqlDialect::MySQL) {
      size_t j = i;
      while (j < n && s[j] != '\n') ++j;
      out->push_back(Token{TokKind::Comment, s.substr(i, j - i), "", false, false});
      i = j;
      continue;
    }
    // 块注释
    if (c == '/' && at(i + 1) == '*') {
      const size_t end = s.find("*/", i + 2);
      if (end == std::string::npos) {
        if (err) *err = "块注释未闭合（从第 1 个 /* 起）";
        return false;
      }
      out->push_back(Token{TokKind::Comment, s.substr(i, end + 2 - i), "",
                           false, false});
      i = end + 2;
      continue;
    }

    // 字符串：'…'（MySQL 允许反斜杠转义）
    if (c == '\'') {
      const bool backslash = (d == SqlDialect::MySQL);
      size_t j = i + 1;
      bool closed = false;
      while (j < n) {
        if (backslash && s[j] == '\\' && j + 1 < n) { j += 2; continue; }
        if (s[j] == '\'') {
          if (j + 1 < n && s[j + 1] == '\'') { j += 2; continue; }  // '' 转义
          ++j;
          closed = true;
          break;
        }
        ++j;
      }
      if (!closed) {
        if (err) *err = "字符串字面量未闭合";
        return false;
      }
      out->push_back(Token{TokKind::String, s.substr(i, j - i), "", false, false});
      i = j;
      continue;
    }

    // 引号标识符：`x`（MySQL）/ "x"（标准、PG）/ [x]（SQL Server）
    if (c == '`' || c == '"' || c == '[') {
      const char close = (c == '[') ? ']' : c;
      size_t j = i + 1;
      bool closed = false;
      while (j < n) {
        if (s[j] == close) {
          // 双写转义：`` 或 "" 或 ]]
          if (j + 1 < n && s[j + 1] == close) { j += 2; continue; }
          ++j;
          closed = true;
          break;
        }
        ++j;
      }
      if (!closed) {
        if (err) *err = std::string("引号标识符未闭合（") + c + "）";
        return false;
      }
      out->push_back(Token{TokKind::QuotedIdent, s.substr(i, j - i), "",
                           false, false});
      i = j;
      continue;
    }

    // PG 美元引用：$tag$ … $tag$
    if (c == '$' && d == SqlDialect::PostgreSQL) {
      size_t j = i + 1;
      std::string tag = "$";
      while (j < n && (std::isalnum(static_cast<unsigned char>(s[j])) ||
                       s[j] == '_')) {
        tag += s[j];
        ++j;
      }
      if (at(j) == '$') {
        tag += '$';
        const size_t end = s.find(tag, j + 1);
        if (end == std::string::npos) {
          if (err) *err = "美元引用未闭合（" + tag + "）";
          return false;
        }
        out->push_back(Token{TokKind::String, s.substr(i, end + tag.size() - i),
                             "", false, false});
        i = end + tag.size();
        continue;
      }
      // 不是美元引用，按运算符处理
    }

    // 数字
    if (std::isdigit(static_cast<unsigned char>(c)) ||
        (c == '.' && std::isdigit(static_cast<unsigned char>(at(i + 1))))) {
      size_t j = i;
      while (j < n && (std::isdigit(static_cast<unsigned char>(s[j])) ||
                       s[j] == '.' || s[j] == 'e' || s[j] == 'E' ||
                       s[j] == '+' || s[j] == '-')) {
        // e+10 只在 e 后面才吃 +-
        if ((s[j] == '+' || s[j] == '-') &&
            (j == i || (s[j - 1] != 'e' && s[j - 1] != 'E'))) {
          break;
        }
        ++j;
      }
      out->push_back(Token{TokKind::Number, s.substr(i, j - i), "", false, false});
      i = j;
      continue;
    }

    // 裸词
    if (is_word_start(c)) {
      size_t j = i;
      while (j < n && is_word_char(s[j])) ++j;
      std::string w = s.substr(i, j - i);
      std::string u = upper_ascii(w);
      Token t{TokKind::Word, w, u, false, false};
      t.is_keyword = keyword_set().count(u) > 0;
      t.is_clause = clause_set().count(u) > 0;
      out->push_back(std::move(t));
      i = j;
      continue;
    }

    // 其余按单字符符号
    out->push_back(Token{TokKind::Punct, std::string(1, c), "", false, false});
    ++i;
  }
  return true;
}

struct Writer {
  std::string out;
  int indent = 2;
  int level = 0;
  bool line_has_content = false;
  bool pending_space = false;
  /// 括号后的「续行缩进」：`t(` 之后的内容要再缩一级，`(` 与内容之间不留空格
  /// （函数调用、列表括号都是这个形态）。
  bool suppress_space = false;

  void newline() {
    // 去掉行尾空格
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) {
      out.pop_back();
    }
    if (!out.empty() && out.back() != '\n') out.push_back('\n');
    line_has_content = false;
    pending_space = false;
    suppress_space = false;
  }

  void pad() {
    if (!line_has_content && level > 0) {
      out.append(static_cast<size_t>(indent * level), ' ');
    }
  }

  void word(const std::string& text) {
    if (line_has_content) {
      if (!suppress_space) out.push_back(' ');
    } else {
      pad();
    }
    out += text;
    line_has_content = true;
    pending_space = false;
    suppress_space = false;
  }

  void glue(const std::string& text) {
    // 紧贴前一个 token（如 `.` 两边、右括号）
    if (!line_has_content) pad();
    out += text;
    line_has_content = true;
    pending_space = false;
    suppress_space = false;
  }
};

}  // namespace

bool format_sql(const std::string& sql, const FormatSqlOptions& opt,
                std::string* out, std::string* err) {
  std::vector<Token> toks;
  if (!tokenize(sql, opt.dialect, &toks, err)) return false;

  Writer w;
  w.indent = opt.indent < 0 ? 0 : opt.indent;

  // 括号深度与「是否需要在新行缩进」的栈
  int paren_depth = 0;
  // 当前是不是在 WHERE / ON 之类的布尔上下文（决定 AND/OR 是否换行）
  bool bool_context = false;
  // 上一个输出的是不是一个点号（`.` 紧贴两侧）
  bool after_dot = false;
  // 上一个非空白 token 的类型与大写形式：`(` 前要不要空格看它
  TokKind prev_kind = TokKind::Space;
  std::string prev_upper;

  auto prev_is_keyword = [](TokKind k, const std::string& up) {
    if (k != TokKind::Word) return false;
    return keyword_set().count(up) > 0;
  };

  auto prev_non_space = [&toks](size_t idx) -> const Token* {
    for (size_t k = idx; k-- > 0;) {
      if (toks[k].kind != TokKind::Space) return &toks[k];
    }
    return nullptr;
  };

  for (size_t idx = 0; idx < toks.size(); ++idx) {
    const Token& t = toks[idx];

    if (t.kind == TokKind::Space) continue;  // 空白由排版自己决定

    if (t.kind == TokKind::Comment) {
      // 块注释（/* … */）按行内注释处理：留在原位，不打断当前行。
      // 行注释（-- … / # …）必须换行 —— 它吞到行尾，后面接内容会被注释掉。
      const bool block_comment =
          t.text.size() >= 2 && t.text[0] == '/' && t.text[1] == '*';
      if (block_comment && w.line_has_content) {
        w.word(t.text);
        continue;
      }
      w.newline();
      w.word(t.text);
      w.newline();
      continue;
    }

    if (t.kind == TokKind::Punct) {
      const std::string& p = t.text;
      if (p == "(") {
        // `AND (` / `VALUES (` / `WHERE (` 要空格；`count(` / `t(` 不要。
        // 规则：前一个是关键词就空格，否则紧贴（函数名、表名后接列表）。
        if (prev_is_keyword(prev_kind, prev_upper) && w.line_has_content) {
          w.out.push_back(' ');
        }
        w.glue("(");
        ++paren_depth;
        ++w.level;
        // `(` 与后面的内容之间不留空格（`t(a, b)`），由 pad 负责缩进
        w.suppress_space = true;
        after_dot = false;
        continue;
      }
      if (p == ")") {
        if (paren_depth > 0) --paren_depth;
        if (w.level > paren_depth) w.level = paren_depth;
        w.glue(")");
        after_dot = false;
        continue;
      }
      if (p == ",") {
        w.glue(",");
        if (opt.break_after_comma) {
          w.newline();
          // 列表续行缩进一级：SELECT a,<换行>  b；括号内则对齐到括号内一级。
          // 用绝对值，不能 +=1（否则每个逗号都会再缩一级）。
          w.level = paren_depth > 0 ? paren_depth : 1;
        } else {
          // 下一个词由 word() 自发加空格，这里只标记「别再加」
          w.suppress_space = false;
          w.pending_space = false;
        }
        after_dot = false;
        continue;
      }
      if (p == ".") {
        w.glue(".");
        after_dot = true;
        continue;
      }
      if (p == ";") {
        w.glue(";");
        w.newline();
        // 语句之间空一行。newline() 是幂等的（末尾已是 \n 就空转），所以
        // 这里直接补一个真正的空行，不能靠再调一次 newline()。
        w.out.push_back('\n');
        bool_context = false;
        after_dot = false;
        continue;
      }
      // 其他符号：贴在一侧，前后留空格
      w.word(p);
      after_dot = false;
      continue;
    }

    // 词 / 字符串 / 引号标识符 / 数字
    std::string text = t.text;
    bool is_clause = false;

    if (t.kind == TokKind::Word) {
      if (t.is_keyword && opt.uppercase_keywords) text = t.upper;
      // GROUP BY / ORDER BY：BY 不单独换行
      if (t.upper == "BY") {
        const Token* prev = prev_non_space(idx);
        if (prev && prev->kind == TokKind::Word &&
            (prev->upper == "GROUP" || prev->upper == "ORDER" ||
             prev->upper == "PARTITION")) {
          w.word(text);
          continue;
        }
      }
      is_clause = t.is_clause;
      if (t.upper == "AND" || t.upper == "OR") {
        if (opt.break_boolean_operators && bool_context) {
          w.newline();
        }
        w.word(text);
        prev_kind = t.kind;
        prev_upper = t.upper;
        continue;
      }
      if (t.upper == "WHERE" || t.upper == "ON" || t.upper == "HAVING") {
        bool_context = true;
      } else if (t.is_clause) {
        bool_context = false;
      }
    }

    // 子句起始词换行到 0 缩进（括号内保留括号缩进）
    if (is_clause) {
      if (w.line_has_content) w.newline();
      w.level = paren_depth;
      w.word(text);
      after_dot = false;
      prev_kind = t.kind;
      prev_upper = t.upper;
      continue;
    }

    if (!after_dot) {
      w.word(text);
    } else {
      w.glue(text);
    }
    after_dot = false;
    prev_kind = t.kind;
    prev_upper = t.upper;
  }

  // 收尾：去尾部空白，保证末尾只有一个换行
  std::string result = w.out;
  while (!result.empty() &&
         (result.back() == ' ' || result.back() == '\t' ||
          result.back() == '\n')) {
    result.pop_back();
  }
  result.push_back('\n');
  *out = std::move(result);
  return true;
}

}  // namespace uvcat
