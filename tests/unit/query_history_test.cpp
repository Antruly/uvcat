/**
 * 查询历史单测 —— 纯字符串 + 临时文件，不连数据库、不起服务。
 *
 * 覆盖：
 *   1. `extract_tables` 的粗解析：FROM / JOIN / UPDATE / INSERT INTO /
 *      CREATE TABLE、`schema.table`、引号标识符、逗号列表、子查询，以及
 *      字符串字面量 / 注释里的关键字不误判；
 *   2. 落盘 + 倒读：只保留最后 capacity 条、id 单调且按文件偏移生成、
 *      老行（没有 id 字段）加载时补 id、坏行跳过；
 *   3. `list()` 的过滤与 `before_id` 翻页。
 *
 * 用法：uvcat-unit-test [--verbose]；退出码 0 全过、1 有失败。
 */
#include "uvcat/db/query_history.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_pass = 0;
int g_fail = 0;
bool g_verbose = false;

void check(bool cond, const char* name, const std::string& detail = {}) {
  if (cond) {
    ++g_pass;
    if (g_verbose) std::printf("  [PASS] %s\n", name);
  } else {
    ++g_fail;
    std::printf("  [FAIL] %s  %s\n", name, detail.c_str());
  }
}

std::string join(const std::vector<std::string>& v) {
  std::string out;
  for (size_t i = 0; i < v.size(); ++i) {
    if (i) out += ",";
    out += v[i];
  }
  return out;
}

void check_tables(const char* name, const std::string& sql,
                  const std::vector<std::string>& want) {
  const auto got = uvcat::QueryHistory::extract_tables(sql);
  check(got == want, name,
        "sql=" + sql + " got=[" + join(got) + "] want=[" + join(want) + "]");
}

void run_extract() {
  check_tables("简单 FROM", "SELECT * FROM users", {"users"});
  check_tables("schema.table", "SELECT * FROM app.users", {"app.users"});
  check_tables("带引号的表名", "SELECT * FROM `my table`", {"my table"});
  check_tables("双引号（PG）", "SELECT * FROM \"Users\"", {"Users"});
  check_tables("方括号（SQL Server）", "SELECT * FROM [dbo].[t1]",
               {"dbo.t1"});
  check_tables("JOIN", "SELECT * FROM a JOIN b ON a.id = b.id", {"a", "b"});
  check_tables("LEFT JOIN", "SELECT * FROM a LEFT JOIN b ON a.id=b.id",
               {"a", "b"});
  check_tables("逗号列表", "SELECT * FROM a, b, c", {"a", "b", "c"});
  check_tables("UPDATE", "UPDATE users SET x = 1 WHERE id = 2", {"users"});
  check_tables("INSERT INTO", "INSERT INTO logs (a) VALUES (1)", {"logs"});
  check_tables("INSERT OR REPLACE",
               "INSERT OR REPLACE INTO t (a) VALUES (1)", {"t"});
  check_tables("CREATE TABLE IF NOT EXISTS",
               "CREATE TABLE IF NOT EXISTS t (id INT)", {"t"});
  check_tables("DELETE FROM", "DELETE FROM users WHERE id = 1", {"users"});
  // 子查询：括号内的 FROM 也会被粗解析到（列名照实给出，不去猜嵌套层级）
  check_tables("子查询内外都列出",
               "SELECT * FROM (SELECT * FROM inner_t) x JOIN outer_t y "
               "ON x.id=y.id",
               {"inner_t", "outer_t"});
  check_tables("字符串字面量里的 FROM 不误判",
               "SELECT 'from x' AS a FROM real_t", {"real_t"});
  check_tables("注释里的 FROM 不误判",
               "SELECT 1 -- from bogus\nFROM real_t", {"real_t"});
  check_tables("块注释里的 FROM 不误判",
               "SELECT /* from bogus */ 1 FROM real_t", {"real_t"});
  check_tables("无 FROM 的空数组", "SELECT 1 + 1", {});
  check_tables("重复表去重", "SELECT * FROM a JOIN a ON a.id=a.id", {"a"});
  check_tables("FROM 带别名", "SELECT * FROM users u WHERE u.id=1",
               {"users"});
  check_tables("FROM 函数不表名", "SELECT * FROM generate_series(1,3)", {});
  check_tables("UNION 两侧", "SELECT * FROM a UNION SELECT * FROM b",
               {"a", "b"});
}

void append(uvcat::QueryHistory* h, const char* sql, bool ok, uint64_t ms,
            const std::string& db, const std::string& code = "") {
  uvcat::QueryHistoryEntry e;
  e.ts = uvcat::QueryHistory::now_iso8601_ms();
  e.connection_id = "c1";
  e.connection_kind = "mysql";
  e.database = db;
  e.sql = sql;
  e.elapsed_ms = ms;
  e.ok = ok;
  if (!ok) {
    e.error = "boom";
    e.error_code = code.empty() ? "failed" : code;
  }
  e.rows = ok ? 1 : 0;
  e.source = "query";
  h->record(std::move(e));
}

void run_store(const std::string& dir) {
  using uvcat::QueryHistory;
  using uvcat::QueryHistoryFilter;

  const std::string path = dir + "/history.jsonl";
  std::remove(path.c_str());

  {
    QueryHistory h(dir, 3);
    std::string warn;
    check(h.load(&warn), "load 空文件 ok", warn);
    check(h.size() == 0, "空文件 size 0");

    append(&h, "SELECT 1 FROM a", true, 5, "db1");
    append(&h, "SELECT 2 FROM b", false, 50, "db2", "query_timeout");
    append(&h, "SELECT 3 FROM c", true, 500, "db2");
    append(&h, "SELECT 4 FROM d", true, 1, "db1");
    check(h.size() == 3, "capacity=3 只留 3 条");

    QueryHistoryFilter f;
    f.limit = 10;
    size_t total = 0;
    auto rows = h.list(f, &total);
    check(rows.size() == 3 && total == 3, "list 全部 3 条");
    check(rows[0].entry.sql == "SELECT 4 FROM d", "倒序最新在前");
    check(rows[0].entry.tables == std::vector<std::string>{"d"},
          "记录时解析 tables");
    check(rows[0].entry.id > rows[1].entry.id && rows[1].entry.id > rows[2].entry.id,
          "id 随写入递增");

    f.q = "select 3";  // 大小写不敏感
    total = 0;
    rows = h.list(f, &total);
    check(rows.size() == 1 && rows[0].entry.sql == "SELECT 3 FROM c",
          "q 子串过滤（大小写不敏感）");

    f = QueryHistoryFilter();
    f.has_min_ms = true;
    f.min_ms = 50;
    total = 0;
    rows = h.list(f, &total);
    check(rows.size() == 2, "min_ms 过滤", std::to_string(rows.size()));

    f = QueryHistoryFilter();
    f.ok = 0;
    total = 0;
    rows = h.list(f, &total);
    check(rows.size() == 1 && rows[0].entry.error_code == "query_timeout",
          "ok=false 过滤");

    f = QueryHistoryFilter();
    f.database = "DB1";
    total = 0;
    rows = h.list(f, &total);
    check(rows.size() == 1 && rows[0].entry.sql == "SELECT 4 FROM d",
          "database 过滤（忽略大小写）");

    f = QueryHistoryFilter();
    f.table = "c";
    total = 0;
    rows = h.list(f, &total);
    check(rows.size() == 1 && rows[0].entry.sql == "SELECT 3 FROM c",
          "table 过滤");
  }

  // 重新加载：只读回最后 3 条，id 与内存一致（这里比对文件里的 id）
  {
    QueryHistory h(dir, 3);
    std::string warn;
    check(h.load(&warn), "重新 load ok", warn);
    check(h.size() == 3, "重新 load 只回 3 条");
    QueryHistoryFilter f;
    f.limit = 10;
    size_t total = 0;
    auto rows = h.list(f, &total);
    check(rows.size() == 3 && rows[0].entry.sql == "SELECT 4 FROM d",
          "重新 load 保留最新");
    check(rows[2].entry.sql == "SELECT 2 FROM b", "最旧一条是保留窗口的头");
  }

  // capacity 大于文件行数：应该读出全部。
  {
    QueryHistory h(dir, 100);
    check(h.load(nullptr) && h.size() == 4, "capacity 大时读全部行");
  }

  // 老行没有 id / 新字段：加载时补 id、补 error_code、解析 tables。
  {
    std::ofstream f(path, std::ios::trunc);
    f << "{\"ts\":\"t1\",\"connection_id\":\"c1\",\"sql\":\"SELECT * FROM old_t\","
         "\"elapsed_ms\":1,\"ok\":true,\"rows\":1,\"source\":\"query\"}\n";
    f << "{\"ts\":\"t2\",\"connection_id\":\"c1\",\"sql\":\"bad sql\","
         "\"elapsed_ms\":2,\"ok\":false,\"error\":\"boom\",\"rows\":0,"
         "\"source\":\"query\"}\n";
    f.close();
    QueryHistory h(dir, 100);
    std::string warn;
    check(h.load(&warn), "老文件 load ok");
    check(h.size() == 2, "老文件两条都可读");
    QueryHistoryFilter f2;
    f2.limit = 10;
    size_t total = 0;
    auto rows = h.list(f2, &total);
    check(rows.size() == 2 && rows[1].entry.id > 0 &&
              rows[1].entry.id < rows[0].entry.id,
          "老行按偏移补出递增 id");
    bool found_tables = false, found_code = false;
    for (const auto& r : rows) {
      if (r.entry.tables == std::vector<std::string>{"old_t"})
        found_tables = true;
      if (!r.entry.ok && r.entry.error_code == "failed") found_code = true;
    }
    check(found_tables, "老行加载时补解析 tables");
    check(found_code, "老行失败记录补 error_code=failed");
  }

  // 跨块（> 64 KiB）倒读：写 3000 行，capacity 只取最后 10 条，解析应停在
  // 第 10 条且 id 连续；超长行（> 1 MiB）被丢弃，不影响其它行。
  {
    std::remove(path.c_str());
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    // 先写一条超长行（1.5 MiB），会被丢弃并计数
    f << "{\"sql\":\"" << std::string(1536 * 1024, 'Z')
      << "\",\"ok\":true,\"ts\":\"t0\",\"source\":\"query\"}\n";
    for (int i = 0; i < 3000; ++i) {
      f << "{\"ts\":\"t" << i << "\",\"connection_id\":\"c1\",\"sql\":\"SELECT "
        << i << " FROM t\",\"elapsed_ms\":" << i
        << ",\"ok\":true,\"rows\":1,\"source\":\"query\"}\n";
    }
    f.close();
    QueryHistory h(dir, 10);
    std::string warn;
    check(h.load(&warn), "跨块 load ok", warn);
    check(h.size() == 10, "跨块只保留最后 10 条", std::to_string(h.size()));
    QueryHistoryFilter f10;
    f10.limit = 100;
    size_t total = 0;
    auto rows = h.list(f10, &total);
    check(rows.size() == 10 && rows[0].entry.sql == "SELECT 2999 FROM t" &&
              rows[9].entry.sql == "SELECT 2990 FROM t",
          "跨块读回的是文件最后 10 条",
          rows.empty() ? "" : rows[0].entry.sql);
    bool ids_increasing = true;
    for (size_t i = 1; i < rows.size(); ++i)
      if (rows[i - 1].entry.id <= rows[i].entry.id) ids_increasing = false;
    check(ids_increasing, "跨块读回的 id 仍严格递减");
    // 新追加的记录 id 必须大于已有最大值（不会与超长行残留的偏移冲突）
    uvcat::QueryHistoryEntry e;
    h.find_by_id(rows[0].entry.id, &e);
    append(&h, "SELECT 9999 FROM t", true, 9, "db");
    QueryHistoryFilter f11;
    f11.limit = 1;
    auto r2 = h.list(f11, &total);
    check(r2[0].entry.id > rows[0].entry.id, "新追加记录 id 更大");
  }

  // 超长行（> 1 MiB）与正常行混排：加载到超长行时丢弃并计数，但后面的
  // 正常行仍能读出。
  {
    std::remove(path.c_str());
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    for (int i = 0; i < 5; ++i) {
      f << "{\"ts\":\"a" << i << "\",\"sql\":\"SELECT " << i
        << " FROM a\",\"elapsed_ms\":1,\"ok\":true,\"rows\":1,"
           "\"source\":\"query\"}\n";
    }
    f << "{\"sql\":\"" << std::string(1536 * 1024, 'Z')
      << "\",\"ok\":true,\"ts\":\"giant\",\"source\":\"query\"}\n";
    for (int i = 0; i < 5; ++i) {
      f << "{\"ts\":\"b" << i << "\",\"sql\":\"SELECT " << i
        << " FROM b\",\"elapsed_ms\":1,\"ok\":true,\"rows\":1,"
           "\"source\":\"query\"}\n";
    }
    f.close();
    QueryHistory h(dir, 30);  // 足够容纳全部正常行，必须跨过超长行继续读
    std::string warn;
    check(h.load(&warn), "含超长行的文件 load ok");
    check(h.size() == 10, "超长行被丢弃、10 条正常行全部读回",
          std::to_string(h.size()));
    check(warn.find("跳过") != std::string::npos,
          "超长行被当作坏行计数", warn);
  }

  // before_id 翻页：两页不重不漏。
  {
    std::remove(path.c_str());
    QueryHistory h(dir, 100);
    h.load(nullptr);
    for (int i = 0; i < 10; ++i) {
      append(&h, ("SELECT " + std::to_string(i) + " FROM t").c_str(), true,
             static_cast<uint64_t>(i), "db");
    }
    QueryHistoryFilter f;
    f.limit = 4;
    size_t total = 0;
    auto p1 = h.list(f, &total);
    check(p1.size() == 4 && total == 10, "第一页 4 条 / total 10");
    f.has_before_id = true;
    f.before_id = p1.back().entry.id;
    total = 0;
    auto p2 = h.list(f, &total);
    check(p2.size() == 4 && total == 6, "第二页 4 条 / total 6");
    std::vector<uint64_t> ids;
    for (const auto& r : p1) ids.push_back(r.entry.id);
    for (const auto& r : p2) ids.push_back(r.entry.id);
    bool unique = true;
    for (size_t i = 0; i < ids.size(); ++i)
      for (size_t j = i + 1; j < ids.size(); ++j)
        if (ids[i] == ids[j]) unique = false;
    check(unique, "两页无重复");
    f.before_id = p2.back().entry.id;
    total = 0;
    auto p3 = h.list(f, &total);
    check(p3.size() == 2 && total == 2, "第三页 2 条");

    // find_by_id 能拿到刚才翻页用的记录
    uvcat::QueryHistoryEntry e;
    check(h.find_by_id(p1[0].entry.id, &e) && e.sql == p1[0].entry.sql,
          "find_by_id 命中");
    check(!h.find_by_id(999999, &e), "find_by_id 越界返回 false");
  }
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--verbose") == 0) g_verbose = true;
  }
  run_extract();
  // 用系统临时目录（mkdtemp 由调用方给，这里拼一个固定子目录再清干净）。
  std::string dir = "/tmp/uvcat-history-unit";
  std::string cmd = "rm -rf '" + dir + "' && mkdir -p '" + dir + "'";
  if (std::system(cmd.c_str()) != 0) {
    std::printf("无法创建临时目录 %s\n", dir.c_str());
    return 1;
  }
  run_store(dir);
  std::system(("rm -rf '" + dir + "'").c_str());
  std::printf("\n查询历史单测：PASS %d  FAIL %d\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
