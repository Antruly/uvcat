#!/usr/bin/env python3
"""对象搜索（POST /api/search）验收。

覆盖：
- MySQL：columns / tables / both 三种 scope；LIKE 的 % 与 _；大小写开关；
  视图列不参与列搜索（只回基表，避免同一逻辑列出现两次）；limit 截断。
- PostgreSQL：同一组用例，证明 ILIKE 分支生效（case_sensitive=false 命中，
  true 不命中）。
- SQLite：默认实现（list_tables / list_columns 内存 LIKE）也满足同样的语义。
- 20 个 schema 上限：MySQL 账号可见的 schema 多于 20 个，省略 schemas 时
  返回 ok:false 并要求显式指定；显式给出 schema 则正常搜索。
- 排序：按 schema, table, column 升序；表命中（无 column）排在同名表的列命中前。
- 参数校验：空 pattern / 非法 scope / 未知连接。

依赖与其它套件相同的容器：
  devdb-mysql 127.0.0.1:3306（dev/***, uvcat_test）
  devdb-postgres 127.0.0.1:5432（uvcat_pg）
SQLite 使用 /tmp/uvcat_sqlite_test.db（verify_sqlite.py 会重建；本脚本
自己也建所需的表，避免依赖执行顺序）。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SQLITE_DB = "/tmp/uvcat_search_test.db"
PASS, FAIL = [], []


def post(path, payload):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return json.loads(raw)
        except json.JSONDecodeError:
            return {"ok": False, "error": f"HTTP {e.code}: {raw[:200]}"}


def get(path):
    with urllib.request.urlopen(API + path, timeout=120) as r:
        return json.loads(r.read().decode("utf-8"))


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    if cond:
        print(f"  [PASS] {name}" + (f"  {detail}" if detail else ""))
    else:
        print(f"  [FAIL] {name}  {detail}")


def search(cid, **kw):
    return post("/api/search", dict(connection_id=cid, **kw))


def q(cid, sql, params=None):
    p = {"connection_id": cid, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


def has_result(res, schema, table, kind, column=None):
    for x in res.get("results", []):
        if (x.get("schema") == schema and x.get("table") == table
                and x.get("kind") == kind
                and (column is None or x.get("column") == column)):
            return True
    return False


print("=" * 66)
print("对象搜索（POST /api/search）验收")
print("=" * 66)

# ---------------- MySQL ----------------
print("\n[MySQL]")
r = post("/api/connect", {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                          "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
                          "database": "uvcat_test"})
MY = r.get("connection_id")
check("M1 连接", r.get("ok") is True, MY)

# 固定夹具：确保有一个 email 列与 users 表
q(MY, "DROP VIEW IF EXISTS uv_search_v")
q(MY, "CREATE TABLE IF NOT EXISTS uv_search_t ("
      "id INT PRIMARY KEY, email VARCHAR(64), name VARCHAR(64))")
q(MY, "CREATE VIEW uv_search_v AS SELECT id, email FROM uv_search_t")

r = search(MY, pattern="email", scope="columns", schemas=["uvcat_test"])
# 夹具里本套件建了 uv_search_t.email；uv_search_v 是视图，其列与基表重复，
# 不应出现在列结果里。
#
# 不断言 `count == 2`：uvcat_test 是多个套件共用的库，别的套件留下的表
# （users、别的临时表）也可能有 email 列。全量跑时这个数字会变，断言它
# 测的是「谁先跑完」而不是搜索。这里只钉本套件自己的夹具。
check("M2 columns/email 命中本套件的 uv_search_t.email",
      r.get("ok") is True and
      has_result(r, "uvcat_test", "uv_search_t", "column", "email"),
      str(r.get("results")))
check("M2 视图列不重复（uv_search_v 不应出现在结果里）",
      not any(x.get("table") == "uv_search_v" for x in r.get("results", [])),
      str([x.get("table") for x in r.get("results", [])]))
check("M2 命中 users.email",
      has_result(r, "uvcat_test", "users", "column", "email"),
      str(r.get("results")))
check("M2 每条都带 column", all(x.get("column") for x in r.get("results", [])))

r = search(MY, pattern="us%", scope="tables", schemas=["uvcat_test"])
check("M3 tables/us% 命中 users",
      r.get("ok") is True and has_result(r, "uvcat_test", "users", "table"),
      str(r.get("results")))
check("M3 表命中不带 column 字段",
      all("column" not in x for x in r.get("results", [])),
      str(r.get("results")))

r = search(MY, pattern="uv_search_v", scope="tables", schemas=["uvcat_test"])
check("M3 视图识别为 kind=view",
      r.get("ok") is True and has_result(r, "uvcat_test", "uv_search_v",
                                        "view"), str(r.get("results")))
r = search(MY, pattern="uv_search_t", scope="tables", schemas=["uvcat_test"])
check("M3 基表识别为 kind=table",
      r.get("ok") is True and has_result(r, "uvcat_test", "uv_search_t",
                                        "table"), str(r.get("results")))

r = search(MY, pattern="us_rs", scope="tables", schemas=["uvcat_test"])
check("M4 LIKE 的 _ 匹配单字符",
      r.get("ok") is True and has_result(r, "uvcat_test", "users", "table"),
      str(r.get("results")))
r = search(MY, pattern="us%rs", scope="tables", schemas=["uvcat_test"])
check("M4 LIKE 的 % 匹配任意串",
      r.get("ok") is True and has_result(r, "uvcat_test", "users", "table"),
      str(r.get("results")))
r = search(MY, pattern=r"uv\_search\_t", scope="tables",
           schemas=["uvcat_test"])
check("M4 反斜杠转义 _ 后按字面匹配",
      r.get("ok") is True and has_result(r, "uvcat_test", "uv_search_t",
                                        "table"), str(r.get("results")))

r = search(MY, pattern="EMAIL", scope="columns", schemas=["uvcat_test"])
check("M5 大小写不敏感（默认 INFORMATION_SCHEMA 排序规则）",
      r.get("ok") is True and has_result(r, "uvcat_test", "users",
                                        "column", "email"), str(r.get("results")))
r = search(MY, pattern="EMAIL", scope="columns", schemas=["uvcat_test"],
           case_sensitive=True)
check("M5 case_sensitive=true 不命中", r.get("ok") is True and
      r.get("count") == 0, str(r.get("results")))
r = search(MY, pattern="email", scope="columns", schemas=["uvcat_test"],
           case_sensitive=True)
check("M5 case_sensitive=true 精确大小写仍命中",
      r.get("ok") is True and has_result(r, "uvcat_test", "users",
                                        "column", "email"), str(r.get("results")))

r = search(MY, pattern="%", scope="both", schemas=["uvcat_test"], limit=1)
check("M6 limit=1 只回 1 条且 truncated=true",
      r.get("ok") is True and r.get("count") == 1 and
      r.get("truncated") is True and len(r.get("results", [])) == 1,
      str(r.get("results")))
r = search(MY, pattern="email", scope="columns", schemas=["uvcat_test"],
           limit=200)
check("M6 未截断时 truncated=false",
      r.get("ok") is True and r.get("truncated") is False)

# 排序：schema, table；表命中（column 为空）在列命中之前
r = search(MY, pattern="%", scope="both", schemas=["uvcat_test"], limit=10000)
keys = [(x["schema"], x["table"], x.get("column", ""))
        for x in r.get("results", [])]
check("M7 结果按 schema, table, column 升序",
      r.get("ok") is True and keys == sorted(keys), f"{len(keys)} 条")

# schema 上限：该账号可见 27 个 schema
r = search(MY, pattern="us%", scope="tables")
check("M8 省略 schemas 且超过 20 个 schema → ok:false",
      r.get("ok") is False and "schemas" in r.get("error", ""),
      r.get("error", "")[:120])
r = search(MY, pattern="us%", scope="tables", schemas=[])
check("M8 schemas=[] 视为省略，同样拒绝",
      r.get("ok") is False and "schemas" in r.get("error", ""),
      r.get("error", "")[:120])
r = search(MY, pattern="us%", scope="tables", schemas=["uvcat_test"])
check("M8 显式指定 schema 后绕过上限", r.get("ok") is True)

# ---------------- PostgreSQL ----------------
print("\n[PostgreSQL]")
PG = {"host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
r = post("/api/connect", dict(kind="postgres", **PG))
PGID = r.get("connection_id")
check("P1 连接", r.get("ok") is True, PGID)

r = search(PGID, pattern="email", scope="columns", schemas=["public"])
check("P2 columns/email 命中 users.email（1 条）",
      r.get("ok") is True and r.get("count") == 1 and
      has_result(r, "public", "users", "column", "email"),
      str(r.get("results")))

r = search(PGID, pattern="us%", scope="tables", schemas=["public"])
check("P3 tables/us% 命中 users",
      r.get("ok") is True and has_result(r, "public", "users", "table"),
      str(r.get("results")))
r = search(PGID, pattern="v_%", scope="tables", schemas=["public"])
check("P3 视图 kind=view",
      r.get("ok") is True and has_result(r, "public", "v_active", "view"),
      str(r.get("results")))

r = search(PGID, pattern="EMAIL", scope="columns", schemas=["public"])
check("P4 ILIKE：大小写不敏感命中",
      r.get("ok") is True and has_result(r, "public", "users", "column",
                                        "email"), str(r.get("results")))
r = search(PGID, pattern="EMAIL", scope="columns", schemas=["public"],
           case_sensitive=True)
check("P4 LIKE：case_sensitive=true 不命中",
      r.get("ok") is True and r.get("count") == 0, str(r.get("results")))
r = search(PGID, pattern="email", scope="columns", schemas=["public"],
           case_sensitive=True)
check("P4 case_sensitive=true 精确大小写仍命中",
      r.get("ok") is True and r.get("count") == 1, str(r.get("results")))

r = search(PGID, pattern="%", scope="both", schemas=["public"], limit=1)
check("P5 limit=1 截断", r.get("ok") is True and r.get("count") == 1 and
      r.get("truncated") is True, str(r.get("results")))

r = search(PGID, pattern="us%", scope="tables")
check("P6 省略 schemas 时自动搜全部（public 仅 1 个）",
      r.get("ok") is True and has_result(r, "public", "users", "table"),
      str(r.get("results")))

# ---------------- SQLite（默认实现） ----------------
print("\n[SQLite]")
if os.path.exists(SQLITE_DB):
    os.remove(SQLITE_DB)
r = post("/api/connect", {"kind": "sqlite", "database": SQLITE_DB})
SL = r.get("connection_id")
check("S1 连接", r.get("ok") is True, SL)
q(SL, "CREATE TABLE users(id INTEGER PRIMARY KEY, email TEXT, name TEXT)")
q(SL, "CREATE VIEW v_users AS SELECT id, email FROM users")

r = search(SL, pattern="email", scope="columns", schemas=["main"])
check("S2 默认实现：columns/email 命中 users.email",
      r.get("ok") is True and r.get("count") == 1 and
      has_result(r, "main", "users", "column", "email"),
      str(r.get("results")))
r = search(SL, pattern="us%", scope="tables", schemas=["main"])
check("S3 表命中 users", r.get("ok") is True and
      has_result(r, "main", "users", "table"), str(r.get("results")))
r = search(SL, pattern="v_%", scope="tables", schemas=["main"])
check("S3 视图识别为 kind=view", r.get("ok") is True and
      has_result(r, "main", "v_users", "view"), str(r.get("results")))
r = search(SL, pattern="EMAIL", scope="columns", schemas=["main"])
check("S4 默认实现大小写不敏感", r.get("ok") is True and r.get("count") == 1,
      str(r.get("results")))
r = search(SL, pattern="EMAIL", scope="columns", schemas=["main"],
           case_sensitive=True)
check("S4 默认实现 case_sensitive=true 不命中",
      r.get("ok") is True and r.get("count") == 0, str(r.get("results")))
r = search(SL, pattern="%", scope="both", schemas=["main"], limit=1)
check("S5 默认实现 limit 截断", r.get("ok") is True and
      r.get("count") == 1 and r.get("truncated") is True)

# ---------------- 参数校验 ----------------
print("\n[参数校验]")
r = search(MY, pattern="", scope="tables", schemas=["uvcat_test"])
check("V1 空 pattern → ok:false", r.get("ok") is False and
      "pattern" in r.get("error", ""), r.get("error", "")[:100])
r = search(MY, pattern="x", scope="nope", schemas=["uvcat_test"])
check("V2 非法 scope → ok:false", r.get("ok") is False and
      "scope" in r.get("error", ""), r.get("error", "")[:100])
r = search(MY, pattern="x", scope="tables", schemas="uvcat_test")
check("V3 schemas 非数组 → ok:false", r.get("ok") is False and
      "schemas" in r.get("error", ""), r.get("error", "")[:100])
r = search("c_no_such", pattern="x", scope="tables",
           schemas=["uvcat_test"])
check("V4 未知连接 → ok:false", r.get("ok") is False and
      "connection" in r.get("error", ""), r.get("error", "")[:100])
r = post("/api/search", {"connection_id": 123, "pattern": "x"})
check("V5 connection_id 类型错误 → ok:false（不崩）",
      r.get("ok") is False and "connection" in r.get("error", ""),
      r.get("error", "")[:100])
try:
    req = urllib.request.Request(
        API + "/api/search", data=b"{bad json",
        headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=30) as resp:
        r = json.loads(resp.read().decode("utf-8"))
except urllib.error.HTTPError as e:
    r = json.loads(e.read().decode("utf-8"))
check("V6 非法 JSON body → HTTP 400 + ok:false",
      r.get("ok") is False and "JSON" in r.get("error", ""),
      r.get("error", "")[:100])

# 清理
q(MY, "DROP VIEW IF EXISTS uv_search_v")
q(MY, "DROP TABLE IF EXISTS uv_search_t")
for cid in (MY, PGID, SL):
    if cid:
        post("/api/disconnect", {"connection_id": cid})
if os.path.exists(SQLITE_DB):
    os.remove(SQLITE_DB)

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
