/**
 * 增量 SQL 切分 —— `SqlStreamSplitter` 的实现。
 *
 * 与 `split_sql()` 的规则逐字符一致（同一套词法：引号、注释、美元引用、
 * 复合体深度），区别只在输入方式：这里可以按任意大小的块 `feed()`，跨块的
 * 字面量 / 注释 / 单词完整保留在状态里，遇到顶层分号才产出一条语句。
 *
 * 为什么不直接「累计整段文本再调 split_sql」：SQL 导出文件动辄几百 MB，
 * 整段持有就失去了流式的意义。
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

}  // namespace

SqlStreamSplitter::SqlStreamSplitter(SqlDialect dialect,
                                     std::vector<SqlFragment>* out)
    : d_(dialect), out_(out) {}

void SqlStreamSplitter::emit_char(char c) {
  if (c == '\n') ++line_;
  cur_.push_back(c);
}

void SqlStreamSplitter::mark_token() {
  if (!has_token_) {
    has_token_ = true;
    if (start_line_ == 0) start_line_ = line_;
  }
}

void SqlStreamSplitter::feed(const char* data, size_t n) {
  size_t i = 0;
  while (i < n) {
    if (step(data[i])) {
      ++i;
    }
    // step() 返回 false：状态已切换，同一个字符要在新状态下重处理。
  }
}

void SqlStreamSplitter::finish() {
  // 跨块残留的「可能是前缀」的字符：到文件末尾它们就是普通字符。
  if (mode_ == Mode::DashVerify) {
    emit_char('-');
    emit_char('-');
  } else if (mode_ == Mode::Dash) {
    while (dash_count_ > 0) {
      emit_char('-');
      --dash_count_;
    }
  } else if (mode_ == Mode::SlashHold) {
    emit_char('/');
  } else if (mode_ == Mode::DollarTag) {
    emit_char('$');
    if (dollar_tag_.size() > 1) {
      mark_token();
      word_ = dollar_tag_.substr(1);
      finish_word();
    }
  } else if (mode_ == Mode::Word) {
    finish_word();
  }
  mode_ = Mode::Normal;
  flush(compound_ && depth_ == 0);
}

bool SqlStreamSplitter::step(char c) {
  switch (mode_) {
    case Mode::Normal: {
      if (c == '-') {
        mode_ = Mode::Dash;
        dash_count_ = 1;
        return true;
      }
      if (c == '/') {
        mode_ = Mode::SlashHold;
        return true;
      }
      if (d_ == SqlDialect::MySQL && c == '#') {
        emit_char('#');
        mode_ = Mode::LineComment;
        return true;
      }
      if (c == '\'' || c == '"' || c == '`') {
        const char q = c;
        bool backslash = (q == '\'' && d_ == SqlDialect::MySQL);
        if (q == '\'' && d_ == SqlDialect::PostgreSQL && !cur_.empty() &&
            (cur_[cur_.size() - 1] == 'E' || cur_[cur_.size() - 1] == 'e')) {
          const bool boundary =
              cur_.size() < 2 || !is_word_char(cur_[cur_.size() - 2]);
          if (boundary) backslash = true;
        }
        mark_token();
        emit_char(c);
        quote_char_ = q;
        quote_backslash_ = backslash;
        quote_pending_ = false;
        quote_escape_next_ = false;
        mode_ = Mode::Quote;
        return true;
      }
      if (c == '[' && (d_ == SqlDialect::SqlServer ||
                       d_ == SqlDialect::SQLite)) {
        mark_token();
        emit_char(c);
        bracket_pending_ = false;
        mode_ = Mode::Bracket;
        return true;
      }
      if (c == '$' && d_ == SqlDialect::PostgreSQL) {
        dollar_tag_ = "$";
        mode_ = Mode::DollarTag;
        return true;
      }
      if (c == ';') {
        if (compound_ && (depth_ > 0 || in_declare_)) {
          emit_char(c);
        } else {
          flush(compound_ && depth_ == 0);
        }
        return true;
      }
      if (is_word_start(c)) {
        mark_token();
        word_.clear();
        word_.push_back(c);
        mode_ = Mode::Word;
        return true;
      }
      emit_char(c);
      return true;
    }

    case Mode::Dash: {
      if (c == '-') {
        ++dash_count_;
        if (d_ == SqlDialect::MySQL) {
          mode_ = Mode::DashVerify;
        } else {
          // 非 MySQL：`--` 就是行注释（不要求后接空白）。
          emit_char('-');
          emit_char('-');
          mode_ = Mode::LineComment;
        }
        return true;
      }
      // 不是 `--`：把已缓存的 '-' 原样写出，重处理当前字符。
      emit_char('-');
      mode_ = Mode::Normal;
      return false;
    }

    case Mode::DashVerify: {
      // MySQL 的 `--` 只有后接空白 / 控制字符才是注释；否则按普通字符处理。
      if (is_space(c) || static_cast<unsigned char>(c) < 0x20) {
        emit_char('-');
        emit_char('-');
        mode_ = Mode::LineComment;
        return false;  // 第三个字符本身属于注释正文（existing 行为）
      }
      // 判定失败：写出一个 '-'，剩下的 '-' 作为新的一对的开头重试。
      emit_char('-');
      dash_count_ = 1;
      mode_ = Mode::Dash;
      return false;
    }

    case Mode::LineComment: {
      if (c == '\n') {
        mode_ = Mode::Normal;
        return false;  // 换行由正常路径写出行号并追加
      }
      cur_.push_back(c);
      return true;
    }

    case Mode::SlashHold: {
      if (c == '*') {
        emit_char('/');
        emit_char('*');
        block_depth_ = 1;
        mode_ = Mode::BlockComment;
        return true;
      }
      emit_char('/');
      mode_ = Mode::Normal;
      return false;
    }

    case Mode::BlockComment: {
      if (c == '\n') {
        ++line_;
        cur_.push_back(c);
        return true;
      }
      if (d_ == SqlDialect::PostgreSQL && c == '/') {
        mode_ = Mode::BlockSlash;
        return true;
      }
      if (c == '*') {
        mode_ = Mode::BlockStar;
        return true;
      }
      cur_.push_back(c);
      return true;
    }

    case Mode::BlockSlash: {
      if (c == '*') {
        ++block_depth_;
        emit_char('/');
        emit_char('*');
        mode_ = Mode::BlockComment;
        return true;
      }
      emit_char('/');
      mode_ = Mode::BlockComment;
      return false;
    }

    case Mode::BlockStar: {
      if (c == '/') {
        --block_depth_;
        emit_char('*');
        emit_char('/');
        mode_ = block_depth_ > 0 ? Mode::BlockComment : Mode::Normal;
        return true;
      }
      emit_char('*');
      mode_ = Mode::BlockComment;
      return false;
    }

    case Mode::Quote: {
      if (quote_escape_next_) {
        emit_char(c);
        quote_escape_next_ = false;
        return true;
      }
      if (quote_pending_) {
        if (c == quote_char_) {  // '' / "" / `` 转义
          emit_char(c);
          quote_pending_ = false;
          return true;
        }
        // 上一个引号是收尾引号：退出字符串，重处理当前字符。
        quote_pending_ = false;
        mode_ = Mode::Normal;
        return false;
      }
      if (c == '\n') {
        ++line_;
        cur_.push_back(c);
        return true;
      }
      if (quote_backslash_ && c == '\\') {
        emit_char(c);
        quote_escape_next_ = true;
        return true;
      }
      if (c == quote_char_) {
        emit_char(c);
        quote_pending_ = true;
        return true;
      }
      cur_.push_back(c);
      return true;
    }

    case Mode::Bracket: {
      if (bracket_pending_) {
        if (c == ']') {  // ]] 转义
          emit_char(c);
          bracket_pending_ = false;
          return true;
        }
        bracket_pending_ = false;
        mode_ = Mode::Normal;
        return false;
      }
      if (c == '\n') {
        ++line_;
        cur_.push_back(c);
        return true;
      }
      if (c == ']') {
        emit_char(c);
        bracket_pending_ = true;
        return true;
      }
      cur_.push_back(c);
      return true;
    }

    case Mode::DollarTag: {
      if (dollar_tag_.size() == 1) {
        if (c == '$') {  // $$
          dollar_tag_.push_back('$');
          mark_token();
          cur_.append(dollar_tag_);
          dollar_close_ = dollar_tag_;
          dollar_match_ = 0;
          mode_ = Mode::DollarBody;
          return true;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_') {
          dollar_tag_.push_back(c);
          return true;
        }
        emit_char('$');
        mode_ = Mode::Normal;
        return false;
      }
      if (c == '$') {
        dollar_tag_.push_back('$');
        mark_token();
        cur_.append(dollar_tag_);
        dollar_close_ = dollar_tag_;
        dollar_match_ = 0;
        mode_ = Mode::DollarBody;
        return true;
      }
      if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_') {
        dollar_tag_.push_back(c);
        return true;
      }
      // `$name` 后面不是 `$`：美元引用不成立，`$` 是普通字符，
      // 后面的 name 是普通单词。
      emit_char('$');
      mark_token();
      word_ = dollar_tag_.substr(1);
      mode_ = Mode::Word;
      return false;
    }

    case Mode::DollarBody: {
      emit_char(c);
      if (c == dollar_close_[dollar_match_]) {
        ++dollar_match_;
        if (dollar_match_ >= dollar_close_.size()) {
          dollar_match_ = 0;
          mode_ = Mode::Normal;
        }
      } else {
        dollar_match_ = (c == dollar_close_[0]) ? 1 : 0;
      }
      return true;
    }

    case Mode::Word: {
      if (is_word_char(c)) {
        word_.push_back(c);
        return true;
      }
      finish_word();
      return false;
    }
  }
  return true;
}

void SqlStreamSplitter::finish_word() {
  if (word_.empty()) return;
  cur_.append(word_);
  const std::string w = upper(word_);
  word_.clear();
  mode_ = Mode::Normal;
  note_word(w);
}

void SqlStreamSplitter::flush(bool add_semicolon) {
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
  compound_ = false;
  decided_ = false;
  in_declare_ = false;
  depth_ = 0;
  suppress_next_ = false;
  loop_pending_ = false;
  leading_.clear();
}

void SqlStreamSplitter::note_word(const std::string& up) {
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

void SqlStreamSplitter::decide_compound() {
  const std::string& first = leading_[0];

  if (leading_.size() == 1 && first == "BEGIN") {
    // 只有 Oracle 的匿名块以 BEGIN 开头。MySQL / SQLite / SQL Server 的
    // 顶层 `BEGIN` 是事务控制（`BEGIN; INSERT …; COMMIT;`），不能当块。
    decided_ = true;
    if (d_ == SqlDialect::Oracle) compound_ = true;
    return;
  }
  if (leading_.size() == 1 && first == "DECLARE") {
    // Oracle 的匿名块以 DECLARE 开头；SQL Server 的 `DECLARE @x INT` 不是块。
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

}  // namespace uvcat
