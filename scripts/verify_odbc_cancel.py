#!/usr/bin/env python3
"""ODBC（SQL Server / Oracle）取消查询与查询超时验收

覆盖：
  S1 SQL Server（sa）：WAITFOR DELAY 5s + timeout_ms=500 → ~0.5s 返回
     code=query_timeout、error 含「已被中断」，连接仍可用（自动重连）
  S2 SQL Server 异步查询 + /api/cancel → 原请求快速失败，连接仍可用
  O1 Oracle（system）：BEGIN DBMS_LOCK.SLEEP(5); END; + timeout_ms=500 →
     ~0.5s 返回 query_timeout，连接仍可用（ALTER SYSTEM CANCEL SQL）
  O2 Oracle 异步查询 + /api/cancel → 原请求快速失败，连接仍可用
  O3 Oracle 普通用户（无 ALTER SYSTEM）：显式 timeout_ms → unsupported，不执行
"""
from verify_creds import cred as _vc
import json
import threading
import time
import urllib.error
import urllib.request

import os
API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SQLSERVER = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
             "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "uvcat_sqlsrv"}
ORACLE_SYS = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
              "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}
PASS, FAIL = [], []


def post(path, payload, timeout=60):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload).encode("utf-8"),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        try:
            return json.loads(e.read().decode("utf-8"))
        except Exception:
            return {"ok": False, "error": f"HTTP {e.code}"}
    except Exception as e:
        return {"ok": False, "error": str(e)}


def connect(spec):
    r = post("/api/connect", spec)
    return r.get("connection_id") if r.get("ok") else None


def ck(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def timed_query(cid, sql, timeout_ms=None):
    p = {"connection_id": cid, "sql": sql}
    if timeout_ms is not None:
        p["timeout_ms"] = timeout_ms
    t0 = time.perf_counter()
    r = post("/api/query", p, timeout=60)
    return r, time.perf_counter() - t0


def async_cancel_test(label, cid, sql, sleep=0.4):
    res = {}

    def run():
        res["r"] = post("/api/query", {"connection_id": cid, "sql": sql}, timeout=60)

    th = threading.Thread(target=run)
    t0 = time.perf_counter()
    th.start()
    time.sleep(sleep)
    c = post("/api/cancel", {"connection_id": cid})
    th.join(timeout=20)
    elapsed = time.perf_counter() - t0
    r = res.get("r") or {}
    after = post("/api/query", {"connection_id": cid, "sql":
                                "SELECT 1" if label != "oracle" else "SELECT 1 FROM DUAL"})
    ck(f"{label} /api/cancel：返回 ok、原查询快速失败、连接仍可用",
       c.get("ok") is True and c.get("session_id", 0) > 0 and
       r.get("ok") is False and elapsed < 8.0 and after.get("ok") is True,
       f"cancel={str(c)[:100]} elapsed={elapsed:.2f}s "
       f"query_ok={r.get('ok')} after={after.get('ok')}")


print("=" * 70)
print("ODBC 取消查询与查询超时验收（SQL Server / Oracle）")
print("=" * 70)

print("\n[S] SQL Server")
ss = connect(SQLSERVER)
if not ss:
    print("SKIP SQL Server / Oracle ODBC 环境不可用（无法连接 SQL Server）")
    print("PASS 0  FAIL 0  SKIP 1")
    raise SystemExit(0)
ck("S0 连接 SQL Server(sa)", True)
r, dt = timed_query(ss, "WAITFOR DELAY '00:00:05'", 500)
ck("S1 查询超时 500ms：0.5s 级返回 query_timeout 且已中断",
   r.get("ok") is False and r.get("code") == "query_timeout" and
   0.3 <= dt < 3.0 and "已被中断" in (r.get("error") or ""),
   f"dt={dt:.2f}s code={r.get('code')} err={str(r.get('error'))[:100]}")
after = post("/api/query", {"connection_id": ss, "sql": "SELECT 1"})
ck("S1.2 超时后连接仍可用（自动重连）", after.get("ok") is True,
   str(after)[:120])
async_cancel_test("sqlserver", ss, "WAITFOR DELAY '00:00:30'")
post("/api/disconnect", {"connection_id": ss})

print("\n[O] Oracle")
ora = connect(ORACLE_SYS)
if not ora:
    print("SKIP Oracle ODBC 环境不可用（无法连接 Oracle）")
    print(f"PASS {len(PASS)}  FAIL 0  SKIP 1")
    raise SystemExit(0)
ck("O0 连接 Oracle(system)", True)
r, dt = timed_query(ora, "BEGIN DBMS_LOCK.SLEEP(5); END;", 500)
ck("O1 查询超时 500ms：0.5s 级返回 query_timeout 且已中断（ALTER SYSTEM CANCEL SQL）",
   r.get("ok") is False and r.get("code") == "query_timeout" and
   0.3 <= dt < 3.0 and "已被中断" in (r.get("error") or ""),
   f"dt={dt:.2f}s code={r.get('code')} err={str(r.get('error'))[:120]}")
after = post("/api/query", {"connection_id": ora, "sql": "SELECT 1 FROM DUAL"})
ck("O1.2 超时后连接仍可用", after.get("ok") is True, str(after)[:120])
async_cancel_test("oracle", ora, "BEGIN DBMS_LOCK.SLEEP(30); END;")

print("\n[O3] Oracle 普通用户（无 ALTER SYSTEM）")
user = "UVCANCEL"
post("/api/query", {"connection_id": ora, "sql": f"DROP USER {user} CASCADE"})
cu = post("/api/query", {"connection_id": ora,
                         "sql": f'CREATE USER {user} IDENTIFIED BY "{_vc("UVCAT_ORACLE_CANCEL_PASSWORD")}"'})
post("/api/query", {"connection_id": ora, "sql": f"GRANT CREATE SESSION TO {user}"})
low = connect({"kind": "oracle", "host": "127.0.0.1", "port": 1521,
               "user": user, "password": _vc("UVCAT_ORACLE_CANCEL_PASSWORD"), "database": "ORCLPDB"})
if low:
    r, dt = timed_query(low, "SELECT 1 FROM DUAL", 500)
    ck("O3 无 ALTER SYSTEM 权限：显式 timeout_ms 如实返回 unsupported 且不执行",
       r.get("ok") is False and r.get("code") == "unsupported" and
       dt < 1.0,
       f"code={r.get('code')} err={str(r.get('error'))[:100]}")
    ok2 = post("/api/query", {"connection_id": low, "sql": "SELECT 1 FROM DUAL"})
    ck("O3.2 原连接仍可用", ok2.get("ok") is True)
    post("/api/disconnect", {"connection_id": low})
else:
    ck("O3 创建普通 Oracle 用户并连接", False, str(cu)[:120])
post("/api/query", {"connection_id": ora, "sql": f"DROP USER {user} CASCADE"})
post("/api/disconnect", {"connection_id": ora})

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 70)
raise SystemExit(1 if FAIL else 0)
