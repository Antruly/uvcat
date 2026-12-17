/**
 * 多语句切分 —— 见 include/uvcat/db/sql_split.h。
 *
 * 这里是纯字符串扫描，不依赖任何驱动，便于单测（tests/unit/sql_split_test.cpp）。
 */
#include "uvcat/db/sql_split.h"

#include <cctype>
#include <string>
#include <vector>

namespace uvcat {

namespace {

bool is_space(char c) {
  return std::isspace(static_cast<unsigned char>(c)) != 0;
}

bool is_word_start(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool is_word_char(char c) {
  const unsigned char u = static_cast<unsigned char>(c);
  return std::isalnum(u) != 0 || c == '_' || c == '$' || c == '#';
}

std::string upper(const std::string& s) {
  std::string o;
  o.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    o.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(s[i]))));
  }
  return o;
}

/// 扫描器：一次线性遍历，遇到顶层分号就把 `cur` 收成一条语句。
class Splitter {
 public:
  Splitter(const std::string& sql, SqlDialect dialect,
           std::vector<SqlFragment>* out)
      : s_(sql), d_(dialect), out_(out) {}

  bool run() {
    while (i_ < s_.size()) {
      // ---- 引号 / 注释 / 美元引用 ----
      if (consume_line_comment()) continue;
      if (consume_block_comment()) continue;
      if (consume_quoted()) continue;
      if (consume_dollar_quote()) continue;

      const char c = s_[i_];
      if (c == ';') {
        if (compound_ && (depth_ > 0 || in_declare_)) {
          // 复合体内部 / 声明段里的分号：属于语句正文。
          append(c);
          ++i_;
        } else {
          // 顶层分号：切分。复合语句（PL/SQL 块 / CREATE PROCEDURE）需要把
          // 这个分号留在正文里 —— Oracle 的匿名块 `END;` 少了它就是语法错。
          ++i_;
          flush(compound_ && depth_ == 0);
        }
        continue;
      }
      if (is_word_start(c)) {
        consume_word();
        continue;
      }
      if (c == '\n') ++line_;
      append(c);
      ++i_;
    }
    // 末尾没有分号的最后一条：复合语句补一个分号（Oracle 匿名块要求），
    // 普通语句按原样。
    flush(compound_ && depth_ == 0);
    return true;
  }

 private:
  void append(char c) { cur_.push_back(c); }
  void append(const std::string& t) { cur_.append(t); }

  void flush(bool add_semicolon) {
    size_t b = 0;
    while (b < cur_.size() && is_space(cur_[b])) ++b;
    size_t e = cur_.size();
    while (e > b && is_space(cur_[e - 1])) --e;
    if (has_token_ && e > b) {
      std::string piece = cur_.substr(b, e - b);
      if (add_semicolon && (piece.empty() || piece[piece.size() - 1] != ';')) {
        piece.push_back(';');
      }
      if (start_line_ == 0) start_line_ = cur_line_;
      out_->push_back(SqlFragment(start_line_, piece));
    }
    cur_.clear();
    has_token_ = false;
    start_line_ = 0;
    cur_line_ = line_;
    // 复合体状态只对「当前声明」有效。
    compound_ = false;
    decided_ = false;
    in_declare_ = false;
    depth_ = 0;
    suppress_next_ = false;
    loop_pending_ = false;
    leading_.clear();
  }

  /// `--` / 行注释。MySQL 要求 `--` 后跟空白；其余方言一律当注释。
  /// `#` 只在 MySQL / MariaDB 里是注释。
  bool consume_line_comment() {
    const char c = s_[i_];
    const size_t n = s_.size();
    bool is_line_comment = false;
    if (c == '-' && i_ + 1 < n && s_[i_ + 1] == '-') {
      if (d_ == SqlDialect::MySQL) {
        is_line_comment =
            i_ + 2 >= n || is_space(s_[i_ + 2]) ||
            static_cast<unsigned char>(s_[i_ + 2]) < 0x20;
      } else {
        is_line_comment = true;
      }
    } else if (c == '#' && d_ == SqlDialect::MySQL) {
      is_line_comment = true;
    }
    if (!is_line_comment) return false;
    while (i_ < n && s_[i_] != '\n') {
      append(s_[i_]);
      ++i_;
    }
    return true;
  }

  /// `/* … */`。PostgreSQL 的块注释可以嵌套，其余方言不支持嵌套。
  bool consume_block_comment() {
    const size_t n = s_.size();
    if (!(s_[i_] == '/' && i_ + 1 < n && s_[i_ + 1] == '*')) return false;
    int nesting = 1;
    append('/');
    append('*');
    i_ += 2;
    while (i_ < n && nesting > 0) {
      if (s_[i_] == '\n') ++line_;
      if (d_ == SqlDialect::PostgreSQL && i_ + 1 < n && s_[i_] == '/' &&
          s_[i_ + 1] == '*') {
        ++nesting;
        append("/*");
        i_ += 2;
        continue;
      }
      if (i_ + 1 < n && s_[i_] == '*' && s_[i_ + 1] == '/') {
        --nesting;
        append("*/");
        i_ += 2;
        continue;
      }
      append(s_[i_]);
      ++i_;
    }
    return true;
  }

  /// 单引号字符串 / 双引号、反引号标识符 / `[ ]` 标识符。
  bool consume_quoted() {
    const size_t n = s_.size();
    const char c = s_[i_];
    if (c == '\'' || c == '"' || c == '`') {
      const char q = c;
      // PostgreSQL 的 `E'…'` 里反斜杠是转义；其余方言按各自规则。
      bool backslash_escape = false;
      if (q == '\'' && d_ == SqlDialect::MySQL) backslash_escape = true;
      if (q == '\'' && d_ == SqlDialect::PostgreSQL && i_ > 0 &&
          (s_[i_ - 1] == 'E' || s_[i_ - 1] == 'e')) {
        const bool boundary = i_ < 2 || !is_word_char(s_[i_ - 2]);
        backslash_escape = boundary;
      }
      mark_token();
      append(q);
      ++i_;
      while (i_ < n) {
        const char d = s_[i_];
        if (d == '\n') ++line_;
        if (backslash_escape && d == '\\' && i_ + 1 < n) {
          append(d);
          ++i_;
          if (s_[i_] == '\n') ++line_;
          append(s_[i_]);
          ++i_;
          continue;
        }
        append(d);
        ++i_;
        if (d == q) {
          if (i_ < n && s_[i_] == q) {  // '' / "" / `` 转义
            append(s_[i_]);
            ++i_;
            continue;
          }
          break;
        }
      }
      return true;
    }
    if (c == '[' && (d_ == SqlDialect::SqlServer || d_ == SqlDialect::SQLite)) {
      mark_token();
      append(c);
      ++i_;
      while (i_ < n) {
        const char d = s_[i_];
        if (d == '\n') ++line_;
        append(d);
        ++i_;
        if (d == ']') {
          if (i_ < n && s_[i_] == ']') {  // ]] 转义
            append(s_[i_]);
            ++i_;
            continue;
          }
          break;
        }
      }
      return true;
    }
    return false;
  }

  /// PostgreSQL 的美元引用：`$$ … $$` 或 `$tag$ … $tag$`。
  bool consume_dollar_quote() {
    if (d_ != SqlDialect::PostgreSQL || s_[i_] != '$') return false;
    const size_t n = s_.size();
    size_t j = i_ + 1;
    if (j < n && s_[j] == '$') {
      ++j;  // $$
    } else if (j < n && (std::isalpha(static_cast<unsigned char>(s_[j])) ||
                         s_[j] == '_')) {
      while (j < n &&
             (std::isalnum(static_cast<unsigned char>(s_[j])) || s_[j] == '_')) {
        ++j;
      }
      if (j >= n || s_[j] != '$') return false;
      ++j;
    } else {
      return false;  // `$1` 这类占位符不是美元引用
    }
    const std::string tag = s_.substr(i_, j - i_);
    mark_token();
    append(tag);
    i_ = j;
    // 找下一个完整 tag；找不到就吞到末尾（让驱动报错，而不是在这里猜）。
    size_t close = s_.find(tag, i_);
    while (i_ < n) {
      if (close != std::string::npos && i_ == close) break;
      if (s_[i_] == '\n') ++line_;
      append(s_[i_]);
      ++i_;
    }
    if (i_ < n) {
      append(tag);
      i_ += tag.size();
    }
    return true;
  }

  void consume_word() {
    const size_t n = s_.size();
    size_t j = i_;
    while (j < n && is_word_char(s_[j])) ++j;
    const std::string w = s_.substr(i_, j - i_);
    mark_token();
    append(w);
    i_ = j;
    note_word(upper(w));
  }

  void mark_token() {
    if (!has_token_) {
      has_token_ = true;
      if (start_line_ == 0) start_line_ = line_;
    }
  }

  /// 决定「这条语句是不是复合体」，并在复合体里维护 BEGIN/END 嵌套深度。
  void note_word(const std::string& up) {
    if (!decided_) {
      leading_.push_back(up);
      if (leading_.size() == 1) {
        if (up == "CREATE" || up == "BEGIN" || up == "DECLARE") {
          // 继续看后面的词；其余单看第一个词就能定性。
        } else {
          decided_ = true;
        }
      }
      if (!decided_) decide_compound();
      if (!decided_) return;
    }
    if (!compound_) return;

    if (in_declare_) {
      // Oracle 的声明段（DECLARE … / CREATE PROCEDURE … IS …）里的分号
      // 属于块正文，直到 BEGIN。
      if (up == "BEGIN") {
        in_declare_ = false;
        ++depth_;
      }
      return;
    }
    if (suppress_next_) {
      // `END IF` / `END LOOP` / `END CASE` 的第二个词不再加深。
      suppress_next_ = false;
      return;
    }
    if (loop_pending_ && up == "LOOP") {
      // `WHILE … LOOP` / `FOR … LOOP`：LOOP 是同一个块的词，不再加深。
      loop_pending_ = false;
      return;
    }
    loop_pending_ = false;
    if (up == "BEGIN" || up == "IF" || up == "LOOP" || up == "CASE" ||
        up == "REPEAT" || up == "WHILE" || up == "FOR") {
      ++depth_;
      if (up == "WHILE" || up == "FOR") loop_pending_ = true;
    } else if (up == "END") {
      if (depth_ > 0) --depth_;
      suppress_next_ = true;
    }
  }

  void decide_compound() {
    const std::string& first = leading_[0];

    if (leading_.size() == 1 && first == "BEGIN") {
      // 只有 Oracle 的匿名块以 BEGIN 开头。MySQL / SQLite / SQL Server 的
      // 顶层 `BEGIN` 是**事务控制**（`BEGIN; INSERT …; COMMIT;`），不能当块。
      decided_ = true;
      if (d_ == SqlDialect::Oracle) compound_ = true;
      return;
    }
    if (leading_.size() == 1 && first == "DECLARE") {
      // Oracle 的匿名块以 DECLARE 开头（声明段里的分号属于正文，直到
      // BEGIN）；SQL Server 的 `DECLARE @x INT` 不是块。
      decided_ = true;
      if (d_ == SqlDialect::Oracle) {
        compound_ = true;
        in_declare_ = true;
      }
      return;
    }
    if (first != "CREATE") {
      decided_ = true;
      return;
    }
    // 只有 CREATE 这一个词时还不能定性：实体词（PROCEDURE / TABLE / …）在
    // 后面。留在未决状态，等下一个词。
    if (leading_.size() == 1) return;
    // CREATE 后面可能跟一串修饰词：OR / REPLACE / DEFINER / TEMPORARY …
    static const char* kModifiers[] = {
        "OR",      "REPLACE", "ALGORITHM", "DEFINER", "SQL",
        "SECURITY","INVOKER", "TEMPORARY", "TEMP",    "UNIQUE",
        "UNLOGGED","MATERIALIZED", "RECURSIVE", "TRUSTED", "EDITIONABLE",
        "NONEDITIONABLE", "AUTHID", "CURRENT_USER"};
    const std::string& w = leading_.back();
    for (size_t k = 0; k < sizeof(kModifiers) / sizeof(kModifiers[0]); ++k) {
      if (w == kModifiers[k]) return;  // 修饰词：继续等实体词
    }
    bool comp = false;
    if (d_ == SqlDialect::MySQL || d_ == SqlDialect::SQLite) {
      comp = (w == "PROCEDURE" || w == "FUNCTION" || w == "TRIGGER" ||
              w == "EVENT");
    } else if (d_ == SqlDialect::Oracle) {
      comp = (w == "PROCEDURE" || w == "FUNCTION" || w == "PACKAGE" ||
              w == "TYPE" || w == "TRIGGER" || w == "LIBRARY");
    } else {
      comp = (w == "PROCEDURE" || w == "FUNCTION" || w == "TRIGGER" ||
              w == "PACKAGE" || w == "TYPE");
    }
    decided_ = true;
    if (comp) {
      compound_ = true;
      // Oracle 的过程/函数体在 IS/AS 之后才进 BEGIN；在此之前是声明段，
      // 里面的分号属于正文。
      if (d_ == SqlDialect::Oracle) in_declare_ = true;
    }
  }

  const std::string& s_;
  SqlDialect d_;
  std::vector<SqlFragment>* out_;
  size_t i_ = 0;
  size_t line_ = 1;
  size_t cur_line_ = 1;   ///< 当前语句首词所在行
  size_t start_line_ = 0; ///< 本片段第一处非空白内容所在行
  std::string cur_;
  bool has_token_ = false;

  bool compound_ = false;
  bool decided_ = false;
  bool in_declare_ = false;
  int depth_ = 0;
  bool suppress_next_ = false;
  bool loop_pending_ = false;
  std::vector<std::string> leading_;
};

}  // namespace

bool split_sql(const std::string& sql, SqlDialect dialect,
               std::vector<SqlFragment>* out, std::string* err) {
  (void)err;
  if (!out) return false;
  out->clear();
  Splitter sp(sql, dialect, out);
  return sp.run();
}

SqlDialect dialect_for_backend(const std::string& backend) {
  if (backend == "mysql" || backend == "mariadb") return SqlDialect::MySQL;
  if (backend == "postgres") return SqlDialect::PostgreSQL;
  if (backend == "sqlite") return SqlDialect::SQLite;
  if (backend == "oracle") return SqlDialect::Oracle;
  if (backend == "sqlserver") return SqlDialect::SqlServer;
  return SqlDialect::Generic;
}

std::string first_sql_keyword(const std::string& sql) {
  size_t i = 0;
  const size_t n = sql.size();
  for (;;) {
    while (i < n && is_space(sql[i])) ++i;
    if (i + 1 < n && sql[i] == '-' && sql[i + 1] == '-') {
      while (i < n && sql[i] != '\n') ++i;
      continue;
    }
    if (i + 1 < n && sql[i] == '/' && sql[i + 1] == '*') {
      i += 2;
      while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
      if (i + 1 < n) i += 2;
      continue;
    }
    break;
  }
  std::string kw;
  while (i < n && is_word_char(sql[i])) {
    kw.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(sql[i]))));
    ++i;
  }
  return kw;
}

}  // namespace uvcat
