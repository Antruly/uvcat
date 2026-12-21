#!/usr/bin/env python3
"""服务器监控增强验收（锁视图 + 指标快照/历史）

接口：
  GET /api/admin/locks?connection_id=&limit=200
  GET /api/admin/monitor?connection_id=&history=60
  GET /api/admin/monitor/history?connection_id=&limit=60

覆盖 MySQL（真实未提交事务产生锁 → locks 列表能看到；monitor 指标 + 历史累积）、
PostgreSQL（monitor 指标 / locks）、SQL Server / Oracle（容器可用时）、
SQLite/Redis/MongoDB 明确 unsupported、参数校验。
"""
from verify_creds import cred as _vc
import json
import sys
import time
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
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_monitor_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
SQLSERVER = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
             "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
          "database": "ORCLPDB"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], ROOT_MYSQL["password"], PG["password"], SQLSERVER["password"],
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


def metric_map(r):
    return {m.get("name"): m.get("value") for m in r.get("metrics", [])}


def locks(cid, **kw):
    params = {"connection_id": cid}
    params.update(kw)
    return get("/api/admin/locks?" + urllib.parse.urlencode(params))


def monitor(cid, **kw):
    params = {"connection_id": cid}
    params.update(kw)
    return get("/api/admin/monitor?" + urllib.parse.urlencode(params))


print("=" * 66)
print("服务器监控增强验收（锁 + 指标/历史）")
print("=" * 66)

# ======================= MySQL =======================
print("\n[M] MySQL")
st, raw, mc = post("/api/connect", ROOT_MYSQL)
if not check("M0 连接 MySQL(root)", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_mon_t")
q(cid, "CREATE TABLE uvcat_test.uv_mon_t (id INT PRIMARY KEY, v INT)")
q(cid, "INSERT INTO uvcat_test.uv_mon_t VALUES (1, 10)")

# 第二个连接持有未提交锁
st, raw, c2 = post("/api/connect", ROOT_MYSQL)
c2id = c2["connection_id"]
q(c2id, "START TRANSACTION")
q(c2id, "UPDATE uvcat_test.uv_mon_t SET v = v + 1 WHERE id = 1")
time.sleep(0.2)

st, raw, r = locks(cid, limit=200)
locklist = r.get("locks", [])
has_rel = any(l.get("relation") == "uv_mon_t" or
              "uv_mon_t" in (l.get("query") or "") for l in locklist)
check("M1 locks 返回 ok 且能看到未提交事务的锁/事务",
      st == 200 and r.get("ok") is True and r.get("backend") == "mysql" and
      isinstance(locklist, list) and has_rel,
      raw[:300])
if has_rel:
    hit = [l for l in locklist if l.get("relation") == "uv_mon_t" or
           "uv_mon_t" in (l.get("query") or "")][0]
    check("M1 锁行含 pid/user/database/lock_type/mode/status/granted",
          all(k in hit for k in ("pid", "user", "database", "relation",
                                 "lock_type", "mode", "status", "granted",
                                 "blocking_pid", "query", "duration_ms")),
          str(hit)[:260])
q(c2id, "ROLLBACK")
post("/api/disconnect", {"connection_id": c2id})

st, raw, r = monitor(cid)
mm = metric_map(r)
check("M2 monitor 指标：uptime/connections/threads/questions/qps",
      st == 200 and r.get("ok") is True and r.get("backend") == "mysql" and
      float(mm.get("uptime_seconds", "0")) > 0 and
      int(float(mm.get("threads_connected", "0"))) >= 1 and
      "questions" in mm and "qps" in mm and "com_select" in mm,
      raw[:300])

st, raw, r2 = monitor(cid)
st, raw, h = get(f"/api/admin/monitor/history?connection_id={cid}&limit=10")
samples = h.get("samples", [])
check("M2 history 累积 >=2 次采样且含 metrics/ts_ms",
      h.get("ok") is True and len(samples) >= 2 and
      all("ts_ms" in s and "metrics" in s for s in samples) and
      samples[-1]["ts_ms"] >= samples[0]["ts_ms"],
      raw[:240])
check("M2 history limit=1 只回最新一条",
      len(get(f"/api/admin/monitor/history?connection_id={cid}&limit=1")[2]
          .get("samples", [])) == 1)

st, raw, r = monitor(cid, history=1)
check("M2 monitor?history=1 参数被接受且 ok", st == 200 and r.get("ok") is True)
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_mon_t")

# 参数校验
st, raw, _ = locks("")
check("M3 缺 connection_id → 400", st == 400, raw[:140])
st, raw, _ = locks("c-nope")
check("M3 未知 connection → 400", st == 400, raw[:140])
st, raw, _ = locks(cid, limit="abc")
check("M3 非法 limit → 400", st == 400, raw[:140])
st, raw, _ = get("/api/admin/monitor?connection_id=c-nope")
check("M3 monitor 未知 connection → 400", st == 400, raw[:140])
st, raw, _ = get("/api/admin/monitor/history?connection_id=c-nope")
check("M3 history 未知 connection → 400", st == 400, raw[:140])
post("/api/disconnect", {"connection_id": cid})

# ======================= PostgreSQL =======================
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    st, raw, r = monitor(pcid)
    mm = metric_map(r)
    check("P1 PG monitor 指标（uptime/connections/transactions/blocks）",
          st == 200 and r.get("ok") is True and r.get("backend") == "postgres" and
          float(mm.get("uptime_seconds", "0")) > 0 and
          int(float(mm.get("connections_total", "0"))) >= 1 and
          "transactions_commit" in mm and "blocks_hit" in mm, raw[:300])
    st, raw, r = locks(pcid, limit=50)
    check("P1 PG locks 返回 ok 且 locks 是数组",
          st == 200 and r.get("ok") is True and r.get("backend") == "postgres" and
          isinstance(r.get("locks"), list), raw[:260])
    post("/api/disconnect", {"connection_id": pcid})

# ======================= SQL Server / Oracle =======================
for tag, spec in [("SS", SQLSERVER), ("OR", ORACLE)]:
    print(f"\n[{tag}] {'SQL Server' if tag == 'SS' else 'Oracle'}")
    cc = post("/api/connect", spec)[2]
    if not cc.get("ok"):
        print(f"  [SKIP] {tag} 连接失败（容器未启动）")
        continue
    ocid = cc["connection_id"]
    st, raw, r = monitor(ocid)
    check(f"{tag} monitor ok 且 metrics 非空",
          st == 200 and r.get("ok") is True and len(r.get("metrics", [])) >= 2,
          raw[:280])
    st, raw, r = locks(ocid, limit=50)
    check(f"{tag} locks ok 且 locks 是数组",
          st == 200 and r.get("ok") is True and isinstance(r.get("locks"), list),
          raw[:260])
    post("/api/disconnect", {"connection_id": ocid})

# ======================= 不支持后端 =======================
print("\n[U] SQLite / Redis")
sc = post("/api/connect", SQLITE)[2]
if check("U0 连接 SQLite", sc.get("ok") is True, str(sc)[:120]):
    scid = sc["connection_id"]
    st, raw, r = monitor(scid)
    check("U1 SQLite monitor → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    st, raw, r = locks(scid)
    check("U1 SQLite locks → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": scid})
rc = post("/api/connect", REDIS)[2]
if not rc.get("ok"):
    print("  [SKIP] U0 连接 Redis（服务未启动）")
elif check("U0 连接 Redis", True, str(rc)[:120]):
    rcid = rc["connection_id"]
    st, raw, r = monitor(rcid)
    rm = metric_map(r)
    check("U1 Redis monitor → 指标（uptime/connections/memory/ops/hit_ratio）",
          st == 200 and r.get("ok") is True and r.get("backend") == "redis" and
          float(rm.get("uptime_seconds", "0")) > 0 and
          int(float(rm.get("connections_current", "0"))) >= 1 and
          "memory_used_bytes" in rm and "commands_processed" in rm and
          "cache_hit_ratio" in rm, raw[:280])
    st, raw, r = locks(rcid)
    check("U1 Redis locks → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": rcid})
mc = post("/api/connect", {"kind": "mongodb", "host": "127.0.0.1",
                           "port": 27017, "database": "uvcat_test"})[2]
if not mc.get("ok"):
    print("  [SKIP] U0 连接 MongoDB（服务未启动）")
elif check("U0 连接 MongoDB", True, str(mc)[:120]):
    mcid = mc["connection_id"]
    st, raw, r = monitor(mcid)
    mm = metric_map(r)
    check("U1 MongoDB monitor → serverStatus 指标",
          st == 200 and r.get("ok") is True and r.get("backend") == "mongodb" and
          float(mm.get("uptime_seconds", "0")) > 0 and
          "connections_current" in mm and "op_query" in mm and
          "memory_resident_mb" in mm, raw[:280])
    st, raw, r = locks(mcid)
    check("U1 MongoDB locks → unsupported",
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
