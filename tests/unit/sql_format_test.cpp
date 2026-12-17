// SQL 美化单测：只调纯函数，不连库、不起服务。
//
// 判据分两类：
//   1. **安全**：字符串字面量、注释、引号标识符的内容与大小写一字不改；
//      未闭合引号要报错而不是原样吐回。
//   2. **可读性**：关键词大写、子句换行、逗号续行缩进、布尔运算符换行。
#include "uvcat/db/sql_format.h"

#include <cstdio>
#include <string>

using uvcat::FormatSqlOptions;
using uvcat::SqlDialect;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(const char* name, bool cond, const std::string& detail = "") {
  if (cond) {
    ++g_pass;
    std::printf("  [PASS] %s", name);
  } else {
    ++g_fail;
    std::printf("  [FAIL] %s", name);
  }
  if (!detail.empty()) std::printf("  %s", detail.c_str());
  std::printf("\n");
}

bool has(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

std::string fmt(const std::string& sql, FormatSqlOptions opt = FormatSqlOptions()) {
  std::string out, err;
  if (!uvcat::format_sql(sql, opt, &out, &err)) return "ERROR:" + err;
  return out;
}

}  // namespace

int main() {
  std::printf("SQL 美化单测\n");

  // ---- 1. 字符串 / 标识符 / 注释原样保留 ----
  {
    const std::string in =
        "select 'select * from t', \"Mixed Case Col\", `back tick` from t";
    FormatSqlOptions opt;
    opt.dialect = SqlDialect::MySQL;
    const std::string out = fmt(in, opt);
    check("F1 字符串字面量内容不变", has(out, "'select * from t'"), out);
    check("F1 双引号标识符大小写不变", has(out, "\"Mixed Case Col\""), out);
    check("F1 反引号标识符不变", has(out, "`back tick`"), out);
    check("F1 但子句关键词已大写", has(out, "SELECT '") && has(out, "\nFROM "),
          out);
  }
  {
    const std::string in =
        "select a from t -- 这里 and or 不该被拆\nwhere b=1";
    const std::string out = fmt(in);
    check("F2 行注释原文保留", has(out, "-- 这里 and or 不该被拆"), out);
    check("F2 注释后子句仍换行", has(out, "WHERE b = 1"), out);
  }
  {
    const std::string in = "select /* a,b and or */ x from t";
    const std::string out = fmt(in);
    check("F3 块注释原文保留", has(out, "/* a,b and or */"), out);
    check("F3 块注释里的逗号不触发行",
          out.find("/* a,b and or */ x") != std::string::npos, out);
  }

  // ---- 2. 子句与关键词 ----
  {
    const std::string in = "select a,b from t where x=1 and y=2 order by a";
    const std::string out = fmt(in);
    check("F4 SELECT 起行", out.rfind("SELECT ", 0) == 0, out);
    check("F5 FROM 独占一行", has(out, "\nFROM t"), out);
    check("F6 WHERE 独占一行", has(out, "\nWHERE x = 1"), out);
    check("F7 ORDER BY 不被拆开", has(out, "\nORDER BY a"), out);
    check("F8 AND 换行", has(out, "\nAND y = 2"), out);
    check("F9 逗号后续行缩进 2 空格", has(out, "SELECT a,\n  b"), out);
  }

  // ---- 3. 括号 ----
  {
    const std::string out = fmt(
        "select * from t where a in (1,2,3) and b = count(x)");
    check("F10 IN (...) 括号内保留", has(out, "(1,\n"), out);
    check("F11 函数名与括号紧贴", has(out, "count(x)"), out);
  }

  // ---- 4. 方言 ----
  {
    FormatSqlOptions opt;
    opt.dialect = SqlDialect::MySQL;
    const std::string out = fmt("select 1 from t # note\nwhere a=1", opt);
    check("F12 MySQL # 注释被识别", has(out, "# note"), out);
    check("F12 # 注释后仍换行", has(out, "\nWHERE a = 1"), out);
  }
  {
    FormatSqlOptions opt;
    opt.dialect = SqlDialect::PostgreSQL;
    const std::string out =
        fmt("select $tag$select from t$tag$ as s from t", opt);
    check("F13 PG 美元引用原文保留", has(out, "$tag$select from t$tag$"), out);
  }
  {
    const std::string out = fmt("select [Order Date] from t");
    check("F14 SQL Server 方括号标识符不变", has(out, "[Order Date]"), out);
  }

  // ---- 5. 选项 ----
  {
    FormatSqlOptions opt;
    opt.uppercase_keywords = false;
    const std::string out = fmt("select a from t", opt);
    check("F15 uppercase_keywords=false 保持小写",
          has(out, "select a") && has(out, "\nfrom t"), out);
  }
  {
    FormatSqlOptions opt;
    opt.break_after_comma = false;
    const std::string out = fmt("select a,b,c from t", opt);
    check("F16 break_after_comma=false 逗号不换行", has(out, "SELECT a, b, c"),
          out);
  }
  {
    FormatSqlOptions opt;
    opt.indent = 4;
    const std::string out = fmt("select a,b from t", opt);
    check("F17 indent=4", has(out, "SELECT a,\n    b"), out);
  }
  {
    FormatSqlOptions opt;
    opt.break_boolean_operators = false;
    const std::string out = fmt("select * from t where a=1 and b=2", opt);
    check("F18 break_boolean_operators=false 不换行",
          has(out, "WHERE a = 1 AND b = 2"), out);
  }

  // ---- 6. 错误 ----
  {
    std::string out, err;
    const bool ok = uvcat::format_sql("select 'abc", FormatSqlOptions(), &out,
                                      &err);
    check("F19 未闭合字符串报错", !ok && !err.empty(), err);
  }
  {
    std::string out, err;
    const bool ok = uvcat::format_sql("select 1 /* abc", FormatSqlOptions(),
                                      &out, &err);
    check("F20 未闭合块注释报错", !ok && !err.empty(), err);
  }
  {
    std::string out, err;
    const bool ok = uvcat::format_sql("select `abc", FormatSqlOptions(), &out,
                                      &err);
    check("F21 未闭合反引号报错", !ok && !err.empty(), err);
  }

  // ---- 7. 语义保持：格式化后再切分，语句条数不变 ----
  {
    const std::string in = "select 1; select 2;";
    const std::string out = fmt(in);
    std::vector<uvcat::SqlFragment> a, b;
    std::string e1, e2;
    uvcat::split_sql(in, SqlDialect::Generic, &a, &e1);
    uvcat::split_sql(out, SqlDialect::Generic, &b, &e2);
    check("F22 美化后语句条数不变", a.size() == b.size() && b.size() == 2,
          std::to_string(a.size()) + " vs " + std::to_string(b.size()));
  }
  {
    // 美化不改变字符串里的分号：仍只有 1 条语句
    const std::string in = "select 'a;b' from t";
    const std::string out = fmt(in);
    std::vector<uvcat::SqlFragment> f;
    std::string e;
    uvcat::split_sql(out, SqlDialect::Generic, &f, &e);
    check("F23 字符串里的分号不算分句", f.size() == 1,
          std::to_string(f.size()));
  }

  std::printf("\nSQL 美化单测：PASS %d  FAIL %d\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
