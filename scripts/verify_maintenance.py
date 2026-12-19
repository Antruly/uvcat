#!/usr/bin/env python3
"""表维护（Maintenance）验收

接口：POST /api/maintenance {connection_id, schema, table, action}
  action: analyze | check | optimize | repair | vacuum | reindex

覆盖 MySQL（四种动作）、PostgreSQL（analyze/vacuum/reindex + 不支持的
check/repair）、SQLite（analyze/check/optimize/vacuum）、SQL Server / Oracle
（可选容器的 analyze）、Redis/Mongo unsupported、参数校验。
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
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_maint_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
SQLSERVER = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
             "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
          "database": "ORCLPDB"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], PG["password"], SQLSERVER["password"],
           ORACLE["password"]]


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


def maint(cid, schema, table, action):
    return post("/api/maintenance", {"connection_id": cid, "schema": schema,
                                     "table": table, "action": action})


def teardown(cid, drops):
    if cid:
        for sql in drops:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("表维护（Maintenance）验收")
print("=" * 66)

# ---------------- MySQL ----------------
print("\n[M] MySQL")
st, raw, mc = post("/api/connect", MYSQL)
if not check("M0 连接 MySQL", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
S, T = "uvcat_test", "uv_maint_t"
q(cid, f"DROP TABLE IF EXISTS {S}.{T}")
q(cid, f"CREATE TABLE {S}.{T} (id INT PRIMARY KEY, v VARCHAR(16))")
q(cid, f"INSERT INTO {S}.{T} VALUES (1, 'a'), (2, 'b')")
for act, kw in [("analyze", "ANALYZE TABLE"), ("check", "CHECK TABLE"),
                ("optimize", "OPTIMIZE TABLE"), ("repair", "REPAIR TABLE")]:
    st, raw, r = maint(cid, S, T, act)
    rows = r.get("rows", [])
    check(f"M1 MySQL {act} → ok，SQL 以 {kw} 开头",
          st == 200 and r.get("ok") is True and
          r.get("sql", "").startswith(kw) and
          f"`{S}`.`{T}`" in r.get("sql", ""),
          raw[:260])
st, raw, r = maint(cid, S, T, "vacuum")
check("M2 MySQL 不支持 vacuum → ok:false unsupported/UNSUPPORTED",
      r.get("ok") is False and
      (r.get("code") in ("unsupported", "UNSUPPORTED") or
       "不支持" in r.get("error", "")), raw[:200])
st, raw, r = maint(cid, S, "no_such_maint_tbl", "analyze")
check("M2 表不存在 → 200/404 not_found",
      r.get("ok") is False and r.get("code") == "not_found", raw[:200])
st, raw, r = maint(cid, S, T, "bogus")
check("M2 未知动作 → 400", st == 400 and r.get("ok") is False, raw[:180])
st, raw, r = post("/api/maintenance", {"connection_id": cid, "schema": S,
                                       "action": "analyze"})
check("M2 缺 table → 400", st == 400, raw[:160])
st, raw, r = post("/api/maintenance", {"connection_id": "c-nope",
                                       "schema": S, "table": T,
                                       "action": "analyze"})
check("M2 未知连接 → 400", st == 400, raw[:160])
teardown(cid, [f"DROP TABLE IF EXISTS {S}.{T}"])

# ---------------- PostgreSQL ----------------
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    q(pcid, "DROP TABLE IF EXISTS public.uv_maint_pg")
    q(pcid, "CREATE TABLE public.uv_maint_pg (id int PRIMARY KEY, v text)")
    q(pcid, "INSERT INTO public.uv_maint_pg VALUES (1,'a')")
    for act, kw in [("analyze", "ANALYZE"),
                    ("vacuum", "VACUUM (ANALYZE)"),
                    ("optimize", "VACUUM (ANALYZE)"),
                    ("reindex", "REINDEX TABLE")]:
        st, raw, r = maint(pcid, "public", "uv_maint_pg", act)
        check(f"P1 PG {act} → ok，SQL 以 {kw} 开头",
              st == 200 and r.get("ok") is True and
              r.get("sql", "").startswith(kw), raw[:200])
    st, raw, r = maint(pcid, "public", "uv_maint_pg", "check")
    check("P2 PG check → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    st, raw, r = maint(pcid, "public", "uv_maint_pg", "repair")
    check("P2 PG repair → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    teardown(pcid, ["DROP TABLE IF EXISTS public.uv_maint_pg"])

# ---------------- SQLite ----------------
print("\n[S] SQLite")
st, raw, sc = post("/api/connect", SQLITE)
if check("S0 连接 SQLite", sc.get("ok") is True, raw[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_maint_sq")
    q(scid, "CREATE TABLE uv_maint_sq (id INTEGER PRIMARY KEY, v TEXT)")
    for act in ("analyze", "check", "optimize", "vacuum", "reindex"):
        st, raw, r = maint(scid, "main", "uv_maint_sq", act)
        ok = st == 200 and r.get("ok") is True and len(r.get("sql", "")) > 0
        if act == "check":
            ok = ok and any("ok" in str(c).lower() for c in r.get("rows", []))
        check(f"S1 SQLite {act} → ok", ok, raw[:220])
    teardown(scid, ["DROP TABLE IF EXISTS uv_maint_sq"])

# ---------------- SQL Server / Oracle ----------------
for tag, spec, schema, table in [
    ("SS", SQLSERVER, "dbo", "uv_maint_ss"),
    ("OR", ORACLE, "SYSTEM", "UV_MAINT_OR")]:
    print(f"\n[{tag}] {'SQL Server' if tag == 'SS' else 'Oracle'}")
    cc = post("/api/connect", spec)[2]
    if not cc.get("ok"):
        print(f"  [SKIP] {tag} 连接失败（容器未启动）")
        continue
    ocid = cc["connection_id"]
    q(ocid, f"DROP TABLE {schema}.{table}")
    q(ocid, f"CREATE TABLE {schema}.{table} (id INT PRIMARY KEY)")
    st, raw, r = maint(ocid, schema, table, "analyze")
    check(f"{tag} analyze → ok", st == 200 and r.get("ok") is True and
          len(r.get("sql", "")) > 0, raw[:240])
    teardown(ocid, [f"DROP TABLE {schema}.{table}"])

# ---------------- Redis / Mongo unsupported ----------------
print("\n[U] Redis / MongoDB")
rc = post("/api/connect", REDIS)[2]
if not rc.get("ok"):
    print("  [SKIP] U0 连接 Redis（服务未启动）")
elif check("U0 连接 Redis", True, str(rc)[:120]):
    rcid = rc["connection_id"]
    st, raw, r = maint(rcid, "0", "x", "analyze")
    check("U1 Redis maintenance → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": rcid})
mc2 = post("/api/connect", {"kind": "mongodb", "host": "127.0.0.1",
                            "port": 27017, "database": "uvcat_test"})[2]
if not mc2.get("ok"):
    print("  [SKIP] U0 连接 MongoDB（服务未启动）")
elif check("U0 连接 MongoDB", True, str(mc2)[:120]):
    mcid = mc2["connection_id"]
    st, raw, r = maint(mcid, "db", "coll", "analyze")
    check("U1 MongoDB maintenance → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": mcid})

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
