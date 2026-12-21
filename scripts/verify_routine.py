#!/usr/bin/env python3
"""存储过程 / 函数调用与 Debugger 能力探测验收

接口：
  POST /api/routine/execute {connection_id, schema, name, type?, params?:[]}
  GET  /api/debug/capabilities?connection_id=

覆盖 MySQL 函数调用（参数绑定）、存储过程调用、PG 函数/过程调用、
未知例程 404、参数校验、SQLite/Redis/Mongo unsupported、
debug capabilities（Oracle/PG supported=true 并探测 DBMS_DEBUG / pldbgapi，
其余 supported=false）。
"""
from verify_creds import cred as _vc
import ast
import json
import pathlib
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
ROOT_MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root",
              "password": _vc("UVDB_MYSQL_ROOT_PASS"),
              "database": "mysql"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_routine_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
SQLSERVER = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
             "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
          "database": "ORCLPDB"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], ROOT_MYSQL["password"], PG["password"],
           SQLSERVER["password"], ORACLE["password"]]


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


def get(path):
    try:
        with urllib.request.urlopen(API + path, timeout=30) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        return st, raw, json.loads(raw)
    except Exception:
        return st, raw, {"ok": False}


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def call(cid, schema, name, type=None, params=None):
    p = {"connection_id": cid, "schema": schema, "name": name}
    if type is not None:
        p["type"] = type
    if params is not None:
        p["params"] = params
    return post("/api/routine/execute", p)


def caps(cid):
    return get(f"/api/debug/capabilities?connection_id={urllib.parse.quote(cid)}")


def teardown(cid, drops):
    if cid:
        for sql in drops:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("存储过程 / 函数调用与 Debugger 能力探测验收")
print("=" * 66)

# ======================= MySQL =======================
print("\n[M] MySQL")
st, raw, mc = post("/api/connect", ROOT_MYSQL)
if not check("M0 连接 MySQL(root)", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
S = "uvcat_test"
FN, PR = "uv_rc_fn", "uv_rc_proc"
q(cid, f"DROP FUNCTION IF EXISTS {S}.{FN}")
q(cid, f"DROP PROCEDURE IF EXISTS {S}.{PR}")
q(cid, f"CREATE FUNCTION {S}.{FN}(x INT) RETURNS INT DETERMINISTIC "
       f"RETURN x * 3")
q(cid, f"CREATE PROCEDURE {S}.{PR}(IN x INT) BEGIN SELECT x + 1 AS r; END")
st, raw, r = call(cid, S, FN, "FUNCTION", ["5"])
check("M1 MySQL 函数调用（参数绑定，5*3=15）",
      st == 200 and r.get("ok") is True and r.get("rows") == [["15"]] and
      "SELECT `uvcat_test`.`uv_rc_fn`(?)" in r.get("sql", ""), raw[:260])
st, raw, r = call(cid, S, FN, None, ["7"])
check("M1 MySQL 函数调用（type 省略时按元数据推断 FUNCTION）",
      r.get("ok") is True and r.get("type") == "FUNCTION" and
      r.get("rows") == [["21"]], raw[:220])
st, raw, r = call(cid, S, PR, "PROCEDURE", ["5"])
check("M1 MySQL 存储过程 CALL（参数绑定）",
      st == 200 and r.get("ok") is True and
      r.get("sql", "").startswith("CALL `uvcat_test`.`uv_rc_proc`(?)"),
      raw[:260])
st, raw, r = call(cid, S, "no_such_routine_m", "PROCEDURE")
check("M2 MySQL 例程不存在 → 404 not_found",
      st == 404 and r.get("code") == "not_found", raw[:200])
st, raw, r = call(cid, S, FN, "PROCEDURE")
check("M2 type 不匹配 / 类型非法 → 失败",
      r.get("ok") is False and r.get("code") in ("not_found", "bad_request"),
      raw[:200])
st, raw, r = post("/api/routine/execute", {"connection_id": cid, "schema": S})
check("M2 缺 name → 400", st == 400, raw[:160])
# capabilities: MySQL 不支持单步调试
st, raw, r = caps(cid)
check("M3 MySQL debug capabilities → supported=false",
      st == 200 and r.get("ok") is True and r.get("supported") is False and
      bool(r.get("reason")), raw[:240])
teardown(cid, [f"DROP PROCEDURE IF EXISTS {S}.{PR}",
               f"DROP FUNCTION IF EXISTS {S}.{FN}"])

# ======================= PostgreSQL =======================
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    PS = "public"
    PFN, PPR = "uv_rc_pg_fn", "uv_rc_pg_proc"
    q(pcid, f"DROP FUNCTION IF EXISTS {PS}.{PFN}(int)")
    q(pcid, f"DROP PROCEDURE IF EXISTS {PS}.{PPR}(int)")
    q(pcid, f"CREATE FUNCTION {PS}.{PFN}(x int) RETURNS int LANGUAGE sql "
             f"AS $$ SELECT x * 4 $$")
    q(pcid, f"CREATE PROCEDURE {PS}.{PPR}(x int) LANGUAGE plpgsql "
             f"AS $$ BEGIN RAISE NOTICE 'x=%', x; END $$")
    st, raw, r = call(pcid, PS, PFN, "FUNCTION", ["5"])
    check("P1 PG 函数调用（5*4=20）",
          st == 200 and r.get("ok") is True and r.get("rows") == [["20"]] and
          "SELECT \"public\".\"uv_rc_pg_fn\"($1)" in r.get("sql", ""), raw[:260])
    st, raw, r = call(pcid, PS, PPR, "PROCEDURE", ["5"])
    check("P1 PG 存储过程 CALL",
          st == 200 and r.get("ok") is True and
          r.get("sql", "").startswith("CALL \"public\".\"uv_rc_pg_proc\"($1)"),
          raw[:260])
    st, raw, r = call(pcid, "other_schema", "x", "PROCEDURE")
    check("P2 PG 未知例程 → 404", st == 404 and r.get("code") == "not_found",
          raw[:200])
    st, raw, r = caps(pcid)
    check("P3 PG debug capabilities → supported=true + pldbgapi 探测",
          st == 200 and r.get("ok") is True and r.get("supported") is True and
          "pldbgapi" in r.get("detail", ""), raw[:260])
    teardown(pcid, [f"DROP PROCEDURE IF EXISTS {PS}.{PPR}(int)",
                    f"DROP FUNCTION IF EXISTS {PS}.{PFN}(int)"])

# ======================= Oracle / SQL Server capabilities =======================
for tag, spec in [("OR", ORACLE), ("SS", SQLSERVER)]:
    cc = post("/api/connect", spec)[2]
    if not cc.get("ok"):
        print(f"[{tag}] SKIP 连接失败（容器未启动）")
        continue
    st, raw, r = caps(cc["connection_id"])
    if tag == "OR":
        check("OR debug capabilities → supported=true + DBMS_DEBUG 探测",
              st == 200 and r.get("ok") is True and r.get("supported") is True and
              "DBMS_DEBUG" in r.get("detail", ""), raw[:260])
    else:
        check("SS debug capabilities → supported=false",
              st == 200 and r.get("ok") is True and r.get("supported") is False,
              raw[:260])
    post("/api/disconnect", {"connection_id": cc["connection_id"]})

# ======================= 不支持后端 =======================
print("\n[U] SQLite / Redis / MongoDB")
sc = post("/api/connect", SQLITE)[2]
if check("U0 连接 SQLite", sc.get("ok") is True, str(sc)[:120]):
    scid = sc["connection_id"]
    st, raw, r = call(scid, "main", "x", "PROCEDURE", [])
    check("U1 SQLite routine execute → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    st, raw, r = caps(scid)
    check("U1 SQLite debug capabilities → supported=false",
          st == 200 and r.get("supported") is False, raw[:200])
    post("/api/disconnect", {"connection_id": scid})
rc = post("/api/connect", REDIS)[2]
if not rc.get("ok"):
    print("  [SKIP] U0 连接 Redis（服务未启动）")
elif check("U0 连接 Redis", True, str(rc)[:120]):
    rcid = rc["connection_id"]
    st, raw, r = call(rcid, "0", "x", "PROCEDURE", [])
    check("U1 Redis routine execute → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": rcid})
mongo = post("/api/connect", {"kind": "mongodb", "host": "127.0.0.1",
                              "port": 27017, "database": "uvcat_test"})[2]
if mongo.get("ok"):
    mid = mongo["connection_id"]
    st, raw, r = call(mid, "db", "x", "PROCEDURE", [])
    check("U1 MongoDB routine execute → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": mid})

# capabilities 参数校验
st, raw, _ = get("/api/debug/capabilities")
check("V1 缺 connection_id → 400", st == 400, raw[:160])
st, raw, _ = get("/api/debug/capabilities?connection_id=c-nope")
check("V1 未知 connection → 400", st == 400, raw[:160])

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
