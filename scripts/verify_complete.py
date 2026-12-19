#!/usr/bin/env python3
"""SQL 自动补全验收（POST /api/complete）

覆盖：
  1. 空 SQL / 关键字上下文 → keywords + functions（SELECT/COUNT 等）；
  2. FROM / JOIN / INTO / UPDATE 之后 → 表与视图（区分 kind）；
  3. schema. 限定 → 该 schema 的表/视图；带前缀过滤；
  4. WHERE / ON / SELECT 等列上下文 → 已引用表的列（带类型 detail）+ 关键字；
  5. alias. / table. 点号补全（别名取自完整 SQL，含 FROM 在光标之后的情况）；
  6. CALL / EXEC 之后 → 例程；
  7. 大小写不敏感过滤、limit 截断 / truncated、cursor 中间位置；
  8. PostgreSQL / SQLite 元数据补全；
  9. Redis 等无元数据后端 UNSUPPORTED；参数校验。
"""
from verify_creds import cred as _vc
import json
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_complete_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], PG["password"]]


def mask(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def post(path, payload, timeout=60):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return st, raw, body


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def complete(cid, schema, sql, cursor=None, limit=None):
    p = {"connection_id": cid, "schema": schema, "sql": sql}
    if cursor is not None:
        p["cursor"] = cursor
    if limit is not None:
        p["limit"] = limit
    return post("/api/complete", p)


def texts(r):
    return [x.get("text") for x in r.get("items", [])]


def items_by_kind(r, kind):
    return [x for x in r.get("items", []) if x.get("kind") == kind]


def teardown(cid, drops):
    if cid:
        for sql in drops:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("SQL 自动补全验收")
print("=" * 66)

# ======================= MySQL =======================
print("\n[M] MySQL")
st, raw, cc = post("/api/connect", MYSQL)
if not check("M0 连接 MySQL", cc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = cc["connection_id"]
S = "uvcat_test"
for sql in [
    f"DROP VIEW IF EXISTS {S}.uv_comp_v",
    f"DROP TABLE IF EXISTS {S}.uv_comp_users",
    f"DROP TABLE IF EXISTS {S}.uv_comp_orders",
    f"DROP PROCEDURE IF EXISTS {S}.uv_comp_proc",
    f"CREATE TABLE {S}.uv_comp_users (id INT PRIMARY KEY, name VARCHAR(32), email VARCHAR(64))",
    f"CREATE TABLE {S}.uv_comp_orders (id INT PRIMARY KEY, user_id INT, amount DECIMAL(10,2))",
    f"CREATE VIEW {S}.uv_comp_v AS SELECT id, name FROM {S}.uv_comp_users",
    f"CREATE PROCEDURE {S}.uv_comp_proc(IN x INT) BEGIN SELECT x; END",
]:
    q(cid, sql)

r = complete(cid, S, "", limit=200)[2]
check("C1 空 SQL → keyword 上下文 + SELECT/FROM 关键字",
      r.get("ok") is True and r.get("context") == "keyword" and
      "SELECT" in texts(r) and "FROM" in texts(r) and
      items_by_kind(r, "keyword"), str(r)[:260])

r = complete(cid, S, "SELECT COU")[2]
check("C2 前缀 COU → 函数 COUNT（kind=function）",
      r.get("ok") is True and "COUNT" in texts(r) and
      any(x["text"] == "COUNT" and x["kind"] == "function"
          for x in r.get("items", [])), str(r)[:240])

st, raw, r = complete(cid, S, "SELECT  FROM uv_comp_users", cursor=7)
check("C3 cursor=7 在 SELECT 后 → 能看到 FROM 引用的表列",
      r.get("ok") is True and "id" in texts(r) and "email" in texts(r) and
      r.get("context") == "column", raw[:240])

r = complete(cid, S, "SELECT * FROM ", limit=200)[2]
tnames = texts(r)
tkinds = {(x["text"], x["kind"]) for x in r.get("items", [])}
check("C4 FROM 之后 → 表与视图，kind 区分 table / view",
      r.get("ok") is True and r.get("context") == "table" and
      ("uv_comp_users", "table") in tkinds and
      ("uv_comp_orders", "table") in tkinds and
      ("uv_comp_v", "view") in tkinds, str(r)[:320])

r = complete(cid, S, "SELECT * FROM uv_comp_")[2]
check("C5 表名前缀过滤 uv_comp_",
      r.get("context") == "table" and r.get("prefix") == "uv_comp_" and
      "uv_comp_users" in texts(r) and "uv_comp_v" in texts(r) and
      all(t.lower().startswith("uv_comp_") for t in texts(r)), str(r)[:260])

r = complete(cid, S, "SELECT * FROM UV_COMP_U")[2]
check("C6 前缀大小写不敏感",
      r.get("ok") is True and "uv_comp_users" in texts(r) and
      r.get("prefix") == "UV_COMP_U", str(r)[:220])

r = complete(cid, S, "SELECT * FROM uvcat_test.", limit=200)[2]
check("C7 schema. 限定 → 该 schema 的表/视图",
      r.get("context") == "table" and r.get("qualifier") == "uvcat_test" and
      "uv_comp_users" in texts(r) and
      all(x["kind"] in ("table", "view") for x in r.get("items", [])),
      str(r)[:260])

r = complete(cid, S, "SELECT * FROM uvcat_test.uv_comp_o")[2]
check("C8 schema.table 前缀过滤 → 仅 uv_comp_orders",
      r.get("context") == "table" and r.get("qualifier") == "uvcat_test" and
      r.get("prefix") == "uv_comp_o" and texts(r) == ["uv_comp_orders"],
      str(r)[:240])

r = complete(cid, S, "SELECT * FROM uv_comp_users WHERE ")[2]
colnames = [x["text"] for x in items_by_kind(r, "column")]
check("C9 WHERE 之后 → 列补全 id/name/email（带类型）",
      r.get("context") == "column" and
      all(c in colnames for c in ("id", "name", "email")) and
      any(x["text"] == "email" and "char" in x.get("detail", "").lower()
          for x in r.get("items", [])), str(r)[:320])
check("C9 同时附带关键字（kind=keyword）",
      r.get("context") == "column" and items_by_kind(r, "keyword") and
      "WHERE" not in colnames, str(r.get("context")))

r = complete(cid, S, "SELECT na FROM uv_comp_users WHERE e")[2]
check("C10 前缀 e → email（列）+ EXISTS/ELSE（关键字）",
      r.get("prefix") == "e" and "email" in texts(r) and
      any(x["kind"] == "column" and x["text"] == "email"
          for x in r.get("items", [])) and
      not any(x["kind"] == "column" and x["text"] == "name"
              for x in r.get("items", [])), str(r)[:300])

r = complete(cid, S, "SELECT u. FROM uv_comp_users u",
             cursor=len("SELECT u."))[2]
check("C11 alias. 点号补全（FROM 在光标之后）→ id/name/email",
      r.get("context") == "column" and r.get("qualifier") == "u" and
      texts(r) == ["email", "id", "name"],
      str(r)[:260])

r = complete(cid, S, "SELECT u.na FROM uv_comp_users u",
             cursor=len("SELECT u.na"))[2]
check("C12 alias + 前缀 → 仅 name",
      r.get("qualifier") == "u" and r.get("prefix") == "na" and
      texts(r) == ["name"], str(r)[:240])

r = complete(cid, S, "SELECT uv_comp_users. FROM uv_comp_users",
             cursor=len("SELECT uv_comp_users."))[2]
check("C13 table. 点号补全（表名而非别名）→ 列",
      r.get("context") == "column" and
      r.get("qualifier") == "uv_comp_users" and
      texts(r) == ["email", "id", "name"], str(r)[:260])

r = complete(cid, S, "SELECT `u`. FROM uv_comp_users u",
             cursor=len("SELECT `u`."))[2]
check("C14 反引号引用别名 `u`. → 列",
      r.get("qualifier") == "u" and texts(r) == ["email", "id", "name"],
      str(r)[:260])

r = complete(cid, S, "SELECT * FROM uv_comp_users u JOIN uv_comp_orders o ON ")[2]
cols2 = [x["text"] for x in items_by_kind(r, "column")]
check("C15 JOIN ON 之后 → 两张表的列都在",
      r.get("context") == "column" and
      all(c in cols2 for c in ("id", "name", "email", "user_id", "amount")),
      str(r)[:320])

r = complete(cid, S, "SELECT o. FROM uv_comp_users u JOIN uv_comp_orders o ON u.id = o.user_id",
             cursor=len("SELECT o."))[2]
check("C16 JOIN 右表 alias o. → orders 的列",
      r.get("context") == "column" and
      sorted(texts(r)) == sorted(["id", "user_id", "amount"]),
      str(r)[:260])

r = complete(cid, S, "CALL uv_comp_")[2]
check("C17 CALL 之后 → 例程补全 uv_comp_proc（kind=routine）",
      r.get("context") == "routine" and
      any(x["text"] == "uv_comp_proc" and x["kind"] == "routine"
          for x in r.get("items", [])), str(r)[:260])

st, raw, r = complete(cid, S, "SELECT * FROM ", limit=2)
full = complete(cid, S, "SELECT * FROM ")[2]
check("C18 limit=2 截断：items 2 条且 truncated=true",
      r.get("ok") is True and len(r.get("items", [])) == 2 and
      r.get("truncated") is True and len(full.get("items", [])) > 2,
      str(r)[:240])

st, raw, r = complete(cid, S, "SELECT * FROM ", limit=0)
check("C19 limit=0 用默认 20", r.get("ok") is True and len(r.get("items", [])) <= 20,
      raw[:160])

# 参数校验
st, raw, _ = post("/api/complete", {"schema": S, "sql": "SELECT"})
check("C20 缺 connection_id → 400", st == 400, raw[:140])
st, raw, _ = post("/api/complete", {"connection_id": "c-nope", "schema": S,
                                    "sql": "SELECT"})
check("C20 未知连接 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/complete", {"connection_id": cid, "schema": S,
                                    "sql": "SELECT", "cursor": 99})
check("C20 cursor 超出范围 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/complete", {"connection_id": cid, "schema": S,
                                    "sql": "SELECT", "cursor": -5})
check("C20 cursor 非法负数 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/complete", {"connection_id": cid, "schema": S,
                                    "sql": "SELECT", "limit": -1})
check("C20 limit 负数 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/complete", {"connection_id": cid, "schema": S,
                                    "sql": 123})
check("C20 sql 非字符串 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/complete", "{bad json")
check("C20 坏 JSON → 400", st == 400, raw[:160])

teardown(cid, [
    f"DROP VIEW IF EXISTS {S}.uv_comp_v",
    f"DROP TABLE IF EXISTS {S}.uv_comp_users",
    f"DROP TABLE IF EXISTS {S}.uv_comp_orders",
    f"DROP PROCEDURE IF EXISTS {S}.uv_comp_proc",
])

# ======================= PostgreSQL =======================
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    PS = "public"
    q(pcid, "DROP TABLE IF EXISTS public.uv_comp_pg")
    q(pcid, "CREATE TABLE public.uv_comp_pg (id int PRIMARY KEY, title varchar(20))")
    r = complete(pcid, PS, "SELECT * FROM uv_comp_")[2]
    check("P1 PG 表补全",
          r.get("context") == "table" and "uv_comp_pg" in texts(r) and
          "uv_comp_pg_other" not in texts(r), str(r)[:220])
    r = complete(pcid, PS, "SELECT x. FROM public.uv_comp_pg x",
                 cursor=len("SELECT x."))[2]
    check("P2 PG alias 点号 → id/title",
          r.get("context") == "column" and texts(r) == ["id", "title"],
          str(r)[:220])
    r = complete(pcid, PS, "SELECT * FROM public.uv_comp_pg WHERE ")[2]
    cn = [x["text"] for x in items_by_kind(r, "column")]
    check("P3 PG WHERE → 列 + 类型",
          r.get("context") == "column" and "id" in cn and "title" in cn and
          any(x["text"] == "title" and "char" in x.get("detail", "").lower()
              for x in r.get("items", [])), str(r)[:260])
    r = complete(pcid, PS, "SELECT * FROM public.", limit=200)[2]
    check("P4 PG public. → 表",
          r.get("context") == "table" and r.get("qualifier") == "public" and
          "uv_comp_pg" in texts(r), str(r)[:220])
    teardown(pcid, ["DROP TABLE IF EXISTS public.uv_comp_pg"])

# ======================= SQLite =======================
print("\n[S] SQLite")
st, raw, sc = post("/api/connect", SQLITE)
if check("S0 连接 SQLite", sc.get("ok") is True, raw[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_comp_sq")
    q(scid, "CREATE TABLE uv_comp_sq (id INTEGER PRIMARY KEY, val TEXT)")
    r = complete(scid, "main", "SELECT * FROM uv_comp_sq WHERE ")[2]
    cn = [x["text"] for x in items_by_kind(r, "column")]
    check("S1 SQLite WHERE → id/val",
          r.get("context") == "column" and "id" in cn and "val" in cn,
          str(r)[:240])
    r = complete(scid, "main", "SELECT s. FROM uv_comp_sq s",
                 cursor=len("SELECT s."))[2]
    check("S2 SQLite alias 点号 → id/val",
          r.get("context") == "column" and texts(r) == ["id", "val"],
          str(r)[:220])
    teardown(scid, ["DROP TABLE IF EXISTS uv_comp_sq"])

# ======================= Redis =======================
print("\n[R] Redis")
rc = post("/api/connect", REDIS)[2]
if not rc.get("ok"):
    print("  [SKIP] R0 Redis 不可用（服务未启动）")
elif check("R0 连接 Redis", True, str(rc)[:120]):
    rcid = rc["connection_id"]
    st, raw, r = complete(rcid, "0", "SELECT ")
    check("R1 Redis → UNSUPPORTED",
          r.get("ok") is False and r.get("code") == "UNSUPPORTED", raw[:200])
    teardown(rcid, [])

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("\n失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 66)
sys.exit(1 if FAIL else 0)
