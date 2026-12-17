/**
 * 多语句切分单测 —— 纯字符串，不连数据库。
 *
 * 覆盖验收要求的四类边界：
 *   1. 单引号字符串里的 `;`（`SELECT ';' FROM dual`）；
 *   2. `--` 行注释里的 `;`；
 *   3. `/* *​/` 块注释里的 `;`；
 *   4. Oracle 的 PL/SQL 块 `BEGIN … END;`（块里的分号不能切）。
 *
 * 另外覆盖 PostgreSQL 美元引用、MySQL 的 `#` 注释与 CREATE PROCEDURE 复合体、
 * SQL Server 的 `BEGIN TRANSACTION`（不能被当成块）。
 *
 * 用法：uvcat-unit-test [--verbose]；退出码 0 全过、1 有失败。
 */
#include "uvcat/db/sql_split.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_pass = 0;
int g_fail = 0;
bool g_verbose = false;

std::string join(const std::vector<std::string>& v) {
  std::string out;
  for (size_t i = 0; i < v.size(); ++i) {
    if (i) out += " | ";
    out += v[i];
  }
  return out;
}

/// 用 `SqlStreamSplitter` 按 `chunk` 字节分块喂入，返回切出的语句文本。
std::vector<std::string> split_chunked(const std::string& sql,
                                       uvcat::SqlDialect d, size_t chunk) {
  std::vector<uvcat::SqlFragment> frags;
  uvcat::SqlStreamSplitter sp(d, &frags);
  size_t off = 0;
  while (off < sql.size()) {
    const size_t n = std::min(chunk, sql.size() - off);
    sp.feed(sql.data() + off, n);
    off += n;
  }
  sp.finish();
  std::vector<std::string> out;
  for (size_t i = 0; i < frags.size(); ++i) out.push_back(frags[i].text);
  return out;
}

/// 一段覆盖所有词法边界的脚本；逐块大小与整段切分必须逐条一致。
void run_stream_split_equivalence() {
  using uvcat::SqlDialect;
  struct Case {
    const char* name;
    std::string sql;
    SqlDialect dialect;
  };
  const Case cases[] = {
      {"单引号与转义", "SELECT 'a'';b'; INSERT INTO t VALUES('x;y'); "
                       "SELECT 3", SqlDialect::MySQL},
      {"行注释与块注释", "-- c; \nSELECT 1; /* b; */ SELECT 2; # h;\n"
                         "SELECT 3", SqlDialect::MySQL},
      {"反引号与双引号", "SELECT `a;b`, \"c;d\" FROM t; SELECT 2",
                         SqlDialect::MySQL},
      {"美元引用", "SELECT $$x;y$$; SELECT $f$ a;b $f$; SELECT 2",
                   SqlDialect::PostgreSQL},
      {"CREATE FUNCTION", "CREATE FUNCTION f() RETURNS int AS $$ BEGIN "
                          "RETURN 1; END; $$ LANGUAGE plpgsql; SELECT f()",
                          SqlDialect::PostgreSQL},
      {"Oracle 匿名块", "BEGIN NULL; NULL; END; SELECT 1", SqlDialect::Oracle},
      {"SQL Server 方括号", "SELECT 1 AS [a;b]; SELECT 2",
                            SqlDialect::SqlServer},
      {"MySQL -- 需要空白", "SELECT 5--3; SELECT 2", SqlDialect::MySQL},
      {"只有空白与分号", " ; ; \n ; ", SqlDialect::MySQL},
      {"末尾无分号", "SELECT 1; SELECT 2", SqlDialect::PostgreSQL},
  };
  for (size_t ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ++ci) {
    const Case& c = cases[ci];
    std::vector<uvcat::SqlFragment> base;
    std::string err;
    uvcat::split_sql(c.sql, c.dialect, &base, &err);
    std::vector<std::string> want;
    for (size_t i = 0; i < base.size(); ++i) want.push_back(base[i].text);
    for (size_t chunk = 1; chunk <= 7; ++chunk) {
      const std::vector<std::string> got = split_chunked(c.sql, c.dialect, chunk);
      const bool ok = (got == want);
      if (ok) {
        ++g_pass;
        if (g_verbose) std::printf("  [PASS] 增量切分 %s（块 %zu 字节）\n",
                                   c.name, chunk);
      } else {
        ++g_fail;
        std::printf("  [FAIL] 增量切分 %s（块 %zu 字节）\n", c.name, chunk);
        std::printf("         期望 : %s\n", join(want).c_str());
        std::printf("         实得 : %s\n", join(got).c_str());
      }
    }
  }
}

void check_fragments(const char* name, const std::string& sql,
                     uvcat::SqlDialect dialect,
                     const std::vector<std::string>& expect) {
  std::vector<uvcat::SqlFragment> got;
  std::string err;
  uvcat::split_sql(sql, dialect, &got, &err);
  std::vector<std::string> texts;
  for (size_t i = 0; i < got.size(); ++i) texts.push_back(got[i].text);
  const bool ok = (texts == expect);
  if (ok) {
    ++g_pass;
    if (g_verbose) std::printf("  [PASS] %s\n", name);
  } else {
    ++g_fail;
    std::printf("  [FAIL] %s\n", name);
    std::printf("         输入 : %s\n", sql.c_str());
    std::printf("         期望 : %s\n", join(expect).c_str());
    std::printf("         实得 : %s\n", join(texts).c_str());
  }
}

void run() {
  using uvcat::SqlDialect;

  // ---- 基本：三条 SELECT ----
  check_fragments("三条 SELECT 切成三条",
                  "SELECT 1; SELECT 2; SELECT 3", SqlDialect::MySQL,
                  {"SELECT 1", "SELECT 2", "SELECT 3"});

  // ---- 单引号字符串里的分号 ----
  check_fragments("单引号里的分号不切",
                  "SELECT ';' FROM dual; SELECT 2 FROM dual", SqlDialect::Oracle,
                  {"SELECT ';' FROM dual", "SELECT 2 FROM dual"});
  check_fragments("'' 转义后仍只有一个字符串",
                  "SELECT 'a'';b'; SELECT 2", SqlDialect::MySQL,
                  {"SELECT 'a'';b'", "SELECT 2"});
  check_fragments("双引号标识符里的分号不切",
                  "SELECT 1 AS \"a;b\"; SELECT 2", SqlDialect::PostgreSQL,
                  {"SELECT 1 AS \"a;b\"", "SELECT 2"});
  check_fragments("反引号标识符里的分号不切",
                  "SELECT 1 AS `a;b`; SELECT 2", SqlDialect::MySQL,
                  {"SELECT 1 AS `a;b`", "SELECT 2"});

  // ---- 行注释里的分号 ----
  check_fragments("-- 行注释里的分号不切",
                  "-- a;b\nSELECT 1; SELECT 2", SqlDialect::Oracle,
                  {"-- a;b\nSELECT 1", "SELECT 2"});
  check_fragments("语句中间的 -- 注释里的分号不切",
                  "SELECT 1 -- x;y\nFROM dual; SELECT 2", SqlDialect::Oracle,
                  {"SELECT 1 -- x;y\nFROM dual", "SELECT 2"});
  check_fragments("MySQL 的 # 注释里的分号不切",
                  "# a;b\nSELECT 1; SELECT 2", SqlDialect::MySQL,
                  {"# a;b\nSELECT 1", "SELECT 2"});

  // ---- 块注释里的分号 ----
  check_fragments("块注释里的分号不切",
                  "/* a;b */ SELECT 1; SELECT 2", SqlDialect::MySQL,
                  {"/* a;b */ SELECT 1", "SELECT 2"});
  check_fragments("PostgreSQL 可嵌套块注释",
                  "/* a /* b;c */ d;e */ SELECT 1; SELECT 2",
                  SqlDialect::PostgreSQL,
                  {"/* a /* b;c */ d;e */ SELECT 1", "SELECT 2"});

  // ---- Oracle PL/SQL 块里的分号不切 ----
  check_fragments("BEGIN … END; 块里的分号不切",
                  "BEGIN NULL; END;", SqlDialect::Oracle,
                  {"BEGIN NULL; END;"});
  check_fragments("BEGIN 块 + 后续语句",
                  "BEGIN NULL; NULL; END; SELECT 1 FROM dual", SqlDialect::Oracle,
                  {"BEGIN NULL; NULL; END;", "SELECT 1 FROM dual"});
  check_fragments("DECLARE 声明段里的分号不切",
                  "DECLARE x NUMBER; y NUMBER; BEGIN x := 1; y := 2; END;",
                  SqlDialect::Oracle,
                  {"DECLARE x NUMBER; y NUMBER; BEGIN x := 1; y := 2; END;"});
  check_fragments("BEGIN 块里的 IF … END IF;",
                  "BEGIN IF 1 = 1 THEN NULL; END IF; END; SELECT 2 FROM dual",
                  SqlDialect::Oracle,
                  {"BEGIN IF 1 = 1 THEN NULL; END IF; END;", "SELECT 2 FROM dual"});
  check_fragments("BEGIN 块里的 LOOP … END LOOP;",
                  "BEGIN LOOP NULL; END LOOP; END;", SqlDialect::Oracle,
                  {"BEGIN LOOP NULL; END LOOP; END;"});
  check_fragments("BEGIN 块里的 WHILE … LOOP … END LOOP;（LOOP 不双计）",
                  "BEGIN WHILE 1 = 1 LOOP NULL; END LOOP; END;",
                  SqlDialect::Oracle,
                  {"BEGIN WHILE 1 = 1 LOOP NULL; END LOOP; END;"});
  check_fragments("BEGIN 块里字符串里的分号不切",
                  "BEGIN INSERT INTO t VALUES ('a;b'); END;",
                  SqlDialect::Oracle,
                  {"BEGIN INSERT INTO t VALUES ('a;b'); END;"});
  check_fragments("Oracle CREATE PROCEDURE 的 IS 声明段",
                  "CREATE OR REPLACE PROCEDURE p IS x NUMBER; BEGIN x := 1; END; ",
                  SqlDialect::Oracle,
                  {"CREATE OR REPLACE PROCEDURE p IS x NUMBER; BEGIN x := 1; END;"});

  // ---- MySQL / SQLite 的复合体 ----
  check_fragments("MySQL CREATE PROCEDURE 里的分号不切",
                  "CREATE PROCEDURE p() BEGIN SELECT 1; SELECT 2; END; "
                  "SELECT 3",
                  SqlDialect::MySQL,
                  {"CREATE PROCEDURE p() BEGIN SELECT 1; SELECT 2; END;",
                   "SELECT 3"});
  check_fragments("SQLite CREATE TRIGGER 里的分号不切",
                  "CREATE TRIGGER tr AFTER INSERT ON t BEGIN "
                  "INSERT INTO u VALUES(1); INSERT INTO u VALUES(2); END; "
                  "SELECT 1",
                  SqlDialect::SQLite,
                  {"CREATE TRIGGER tr AFTER INSERT ON t BEGIN "
                   "INSERT INTO u VALUES(1); INSERT INTO u VALUES(2); END;",
                   "SELECT 1"});

  // ---- PostgreSQL 美元引用 ----
  check_fragments("$$ 美元引用里的分号不切",
                  "SELECT $$a;b$$; SELECT 2", SqlDialect::PostgreSQL,
                  {"SELECT $$a;b$$", "SELECT 2"});
  check_fragments("$tag$ 美元引用里的分号不切",
                  "SELECT $f$ a;b $f$; SELECT 2", SqlDialect::PostgreSQL,
                  {"SELECT $f$ a;b $f$", "SELECT 2"});
  check_fragments("$1 占位符不是美元引用",
                  "SELECT $1 + 1; SELECT 2", SqlDialect::PostgreSQL,
                  {"SELECT $1 + 1", "SELECT 2"});
  check_fragments("CREATE FUNCTION 的 $$ 体不切（含分号）",
                  "CREATE FUNCTION f() RETURNS int AS $$ BEGIN RETURN 1; END; "
                  "$$ LANGUAGE plpgsql; SELECT f()",
                  SqlDialect::PostgreSQL,
                  {"CREATE FUNCTION f() RETURNS int AS $$ BEGIN RETURN 1; END; "
                   "$$ LANGUAGE plpgsql;",
                   "SELECT f()"});

  // ---- SQL Server：BEGIN 是事务控制，不是块 ----
  check_fragments("SQL Server 的 BEGIN TRANSACTION; … COMMIT 正常切",
                  "BEGIN TRANSACTION; INSERT INTO t VALUES(1); COMMIT;",
                  SqlDialect::SqlServer,
                  {"BEGIN TRANSACTION", "INSERT INTO t VALUES(1)", "COMMIT"});
  check_fragments("SQL Server 的 [ ] 标识符里的分号不切",
                  "SELECT 1 AS [a;b]; SELECT 2", SqlDialect::SqlServer,
                  {"SELECT 1 AS [a;b]", "SELECT 2"});

  // ---- 空白 / 纯注释 / 末尾分号 ----
  check_fragments("纯空白返回空",
                  "   \n\t  ", SqlDialect::MySQL, {});
  check_fragments("纯注释返回空",
                  "-- only a comment\n/* block */", SqlDialect::MySQL, {});
  check_fragments("末尾多余分号被忽略",
                  "SELECT 1;;; ", SqlDialect::MySQL, {"SELECT 1"});
  check_fragments("开头分号被忽略",
                  "; SELECT 1", SqlDialect::MySQL, {"SELECT 1"});

  // ---- Oracle 匿名块末尾没有分号：补一个（否则 Oracle 语法错）----
  check_fragments("BEGIN 块末尾缺分号时补上",
                  "BEGIN NULL; END", SqlDialect::Oracle,
                  {"BEGIN NULL; END;"});

  // ---- 增量切分器：任意块大小必须与整段 split_sql 结果一致 ----
  run_stream_split_equivalence();
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--verbose") == 0) g_verbose = true;
  }
  run();
  std::printf("\n多语句切分单测：PASS %d  FAIL %d\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
