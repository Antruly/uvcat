#pragma once
/**
 * 多语句切分 —— 把「一次请求里的若干条 SQL」按方言切成可逐条执行的语句。
 *
 * 为什么是客户端切分
 * ------------------
 * libuvcpp 的 `uvcpp_db_client` 只暴露「一条语句 → 一个结果集」
 * （`query()` 会把同一批里的后续结果集 drain 掉），没有
 * `mysql_next_result()` / `PQgetResult()` 那一层的公开入口，也不交出原生
 * 连接句柄。所以在 uvcat 这一层只能按方言把 SQL 切准，再逐条走
 * `DbSession::query()`。Oracle（ODBC / OCI）本来就不接受多语句，这条也是
 * 它唯一可行的做法。
 *
 * 切分规则（各后端的差异都收在这里）
 * ----------------------------------
 *   - 单引号字符串、双引号 / 反引号标识符、`[ ]` 标识符里的 `;` 不切；
 *   - `--` 行注释、（MySQL 的）`#` 行注释、`/* *​/` 块注释里的 `;` 不切
 *     （PostgreSQL 的块注释可嵌套）；
 *   - PostgreSQL 的美元引用（`$$ … $$` / `$tag$ … $tag$`）整段不切；
 *   - Oracle 的 PL/SQL 块与 MySQL / SQLite 的 `CREATE … BEGIN … END` 复合体
 *     里的 `;` 不切。判定方式：语句以 `BEGIN` / `DECLARE` 开头（Oracle），
 *     或 `CREATE PROCEDURE|FUNCTION|PACKAGE|TYPE|TRIGGER|EVENT` 里出现
 *     `BEGIN`（MySQL / SQLite）时进入「复合体」；复合体里 `BEGIN` / `IF` /
 *     `LOOP` / `CASE` / `REPEAT` 加深一层，`END` 减一层，`END IF` /
 *     `END LOOP` / `END CASE` 的第二个词不重复计数。
 *   - SQL Server 的 `BEGIN` 是事务/语句块关键字，不按复合体处理（否则
 *     `BEGIN TRANSACTION; …; COMMIT;` 会粘成一条）。
 *
 * 纯注释片段（只有空白 / 注释）会被丢弃；只有「有实际内容」的片段才进结果。
 */
#include <string>
#include <vector>

namespace uvcat {

/// 切分时按哪个后端的语法理解 SQL。默认 `Generic` 只认标准引号 / 注释。
enum class SqlDialect {
  Generic,
  MySQL,
  PostgreSQL,
  SQLite,
  Oracle,
  SqlServer,
};

/// 后端标识（`DbSession::backend()`，如 "mysql" / "postgres" / "oracle"）
/// → 切分方言。认不出来的（Redis / Mongo / 空串）返回 `Generic`。
SqlDialect dialect_for_backend(const std::string& backend);

/// 切出来的一条语句。`line` 是它在原始文本里的起始行（1 起），供错误提示用。
struct SqlFragment {
  SqlFragment() : line(0) {}
  SqlFragment(size_t line_, std::string text_)
      : line(line_), text(std::move(text_)) {}
  size_t line;
  std::string text;
};

/// 按 `dialect` 切分 `sql`。返回 false 只在内部状态异常时发生（当前实现
/// 对未闭合的引号 / 注释不报错 —— 那交给驱动给出真实错误）；纯空白 / 纯注释
/// 返回空列表。
bool split_sql(const std::string& sql, SqlDialect dialect,
               std::vector<SqlFragment>* out, std::string* err);

/// 增量切分器：按块喂入，输出**已经完整**（遇到顶层分号）的语句。
///
/// 与 `split_sql` 的切分规则逐字符一致；差别只在输入方式 —— 调用方可以把
/// 一个大脚本分成任意大小的块依次 `feed()`，跨块的字面量 / 注释 / 单词会
/// 完整保留在内部状态里，只有遇到顶层分号才产出一条语句。`finish()` 处
/// 理最后一条没有分号的语句。
///
/// 内存：只保留「当前未结束的一条语句」的正文与少量词法状态，不保留整个脚本。
class SqlStreamSplitter {
 public:
  SqlStreamSplitter(SqlDialect dialect, std::vector<SqlFragment>* out);

  /// 喂入一块数据。`data` 只在本调用期间需要有效。
  void feed(const char* data, size_t n);

  /// 结束输入：把最后一条没有分号的语句交出去。
  void finish();

 private:
  enum class Mode {
    Normal,
    Dash,        ///< 已读到一个或多个 '-'，等下一个字符判断 `--` / 普通字符
    DashVerify,  ///< MySQL 的 `--`，等第三个字符判断是否注释
    LineComment,
    BlockComment,
    BlockSlash,  ///< 块注释里读到 '/'，等 '*'（PostgreSQL 嵌套）
    BlockStar,   ///< 块注释里读到 '*'，等 '/' 收尾
    SlashHold,   ///< 已读到一个 '/'，等下一个字符判断 `/*`
    Quote,
    Bracket,
    DollarTag,
    DollarBody,
    Word,
  };

  /// 处理一个字符。返回 true = 已消费；false = 该字符要在新状态下重处理。
  bool step(char c);
  void emit_char(char c);       ///< 追加一个普通字符（处理换行计数）
  void mark_token();
  void flush(bool add_semicolon);
  void finish_word();
  void decide_compound();
  void note_word(const std::string& up);

  SqlDialect d_;
  std::vector<SqlFragment>* out_;
  size_t line_ = 1;
  size_t cur_line_ = 1;
  size_t start_line_ = 0;
  std::string cur_;
  bool has_token_ = false;

  Mode mode_ = Mode::Normal;
  char dash_count_ = 0;
  int block_depth_ = 0;
  char quote_char_ = 0;
  bool quote_backslash_ = false;
  bool quote_pending_ = false;   ///< 刚写入一个引号，等下一个判断是否 `''`
  bool quote_escape_next_ = false;
  bool bracket_pending_ = false; ///< 刚写入一个 `]`，等下一个判断是否 `]]`
  std::string dollar_tag_;
  std::string dollar_close_;
  size_t dollar_match_ = 0;
  std::string word_;

  bool compound_ = false;
  bool decided_ = false;
  bool in_declare_ = false;
  int depth_ = 0;
  bool suppress_next_ = false;
  bool loop_pending_ = false;
  std::vector<std::string> leading_;
};


/// 跳过前导空白与注释（`--` 行注释、`/* *​/` 块注释、行首 `#` 注释）后，
/// 取第一个标识符词并转大写。用于各后端判断「这是不是会返回结果集的语句」。
///
/// 之前 MySQL 会跳注释、其余后端不会，于是 `/* x */ SELECT 1` 在 PG / SQLite
/// / ODBC 上被当成 DML 走 `execute()`，静默丢结果集。收成一个函数消掉差异。
std::string first_sql_keyword(const std::string& sql);

}  // namespace uvcat
