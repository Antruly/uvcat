#!/usr/bin/env python3
"""附加功能验收：执行计划 / 序列 / 权限 / GRANT / 字符集"""
from verify_creds import cred as _vc
import json, os, sys, urllib.error, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYP = _vc('UVDB_MYSQL_ROOT_PASS')
PGP = _vc('UVCAT_PG_PASSWORD')
PASS, FAIL = [], []

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            return json.loads(r.read().decode('utf-8'))
    except urllib.error.HTTPError as e:
        try:
            return json.loads(e.read().decode('utf-8'))
        except Exception:
            return {"ok": False, "error": "HTTP %d" % e.code}
    except Exception as e:
        return {"ok": False, "error": str(e)}

def get(path):
    with urllib.request.urlopen(API + path, timeout=120) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def conn(kind, db, port, user, pw):
    r = post("/api/connect", {"kind":kind,"host":"127.0.0.1","port":port,
                              "user":user,"password":pw,"database":db})
    return r.get("connection_id") if isinstance(r, dict) else None

print("="*70)
print("附加功能验收")
print("="*70)

# ---------- MySQL ----------
M = conn("mysql", "uvcat_test", 3306, "root", MYP)
print("\n[MySQL]")

r = post("/api/explain", {"connection_id": M, "sql": "SELECT * FROM users WHERE age > 20"})
check("E1 执行计划", r["ok"] and r.get("format") == "json")
check("E2 计划含表名", "users" in (r.get("plan") or ""))
check("E3 计划含索引信息", "idx_age" in (r.get("plan") or "") or "possible_keys" in (r.get("plan") or ""))

r = get(f"/api/meta/privileges?connection_id={M}&schema=uvcat_test")
check("E4 权限列表", r["ok"] and len(r["privileges"]) > 0, f"{len(r.get('privileges',[]))} 条")
check("E5 权限含对象", all("object" in p for p in r["privileges"][:3]))

r = get(f"/api/meta/charsets?connection_id={M}")
check("E6 字符集", r["ok"] and len(r["charsets"]) > 20, f"{len(r.get('charsets',[]))} 个")
check("E7 含 utf8mb4", any(c["charset"]=="utf8mb4" for c in r["charsets"]))

r = post("/api/meta/grant", {"connection_id": M, "grantee": "dev",
                             "privileges": "SELECT", "object": "uvcat_test.*"})
check("E8 GRANT", r["ok"] and "GRANT" in r.get("sql",""), r.get("sql","")[:60])
r = post("/api/meta/grant", {"connection_id": M, "grantee": "dev",
                             "privileges": "SELECT", "object": "uvcat_test.*",
                             "revoke": True})
check("E9 REVOKE", r["ok"] and "REVOKE" in r.get("sql",""), r.get("sql","")[:60])
# 把 SELECT 还回去：E9 收掉的是后续套件（verify_api/verify_edit/verify_backup）
# 依赖的读权限，不恢复的话下一次 run-all-tests.sh 会在连接后读到空表而中断。
r = post("/api/meta/grant", {"connection_id": M, "grantee": "dev",
                             "privileges": "SELECT", "object": "uvcat_test.*"})
check("E9 复原 dev 的 SELECT 权限", r["ok"] is True, r.get("sql","")[:60])

r = get(f"/api/meta/sequences?connection_id={M}&schema=uvcat_test")
check("E10 MySQL 无序列（应空）", r["ok"] and len(r["sequences"]) == 0)

# ---------- PostgreSQL ----------
P = conn("postgres", "uvcat_pg", 5432, "dev", PGP)
print("\n[PostgreSQL]")

r = post("/api/explain", {"connection_id": P, "sql": "SELECT * FROM users WHERE age > 20"})
check("E11 PG 执行计划", r["ok"] and r.get("format") == "json")
check("E12 PG 计划含 Node Type", "Node Type" in (r.get("plan") or ""))

r = get(f"/api/meta/sequences?connection_id={P}&schema=public")
check("E13 PG 序列", r["ok"] and len(r["sequences"]) > 0, f"{len(r.get('sequences',[]))} 个")
check("E14 序列含 increment", all("increment" in s for s in r["sequences"]))

r = get(f"/api/meta/privileges?connection_id={P}&schema=public")
check("E15 PG 权限", r["ok"])

# ---------- SQLite ----------
SQ = conn("sqlite", "/tmp/extras_test.db", 0, "", "")
print("\n[SQLite]")
post("/api/query", {"connection_id": SQ, "sql": "CREATE TABLE IF NOT EXISTS t(id INT, v TEXT)"})
post("/api/query", {"connection_id": SQ, "sql": "CREATE INDEX IF NOT EXISTS i ON t(v)"})

r = post("/api/explain", {"connection_id": SQ, "sql": "SELECT * FROM t WHERE v='x'"})
check("E16 SQLite 执行计划", r["ok"] and r.get("format") == "table")
check("E17 计划含索引", any("INDEX" in str(row) for row in r.get("rows", [])))

r = get(f"/api/meta/charsets?connection_id={SQ}")
check("E18 SQLite 字符集（固定 UTF-8）",
      r["ok"] and any(c["charset"]=="UTF-8" for c in r["charsets"]))

# ---------- SQL Server ----------
MS = conn("sqlserver", "uvcat_sqlsrv", 1433, "sa", _vc("UVCAT_MSSQL_PASSWORD"))
if MS:
    print("\n[SQL Server]")
    r = post("/api/explain", {"connection_id": MS, "sql": "SELECT * FROM users"})
    # FreeTDS 不支持会话级 SHOWPLAN，明确返回说明而非静默失败
    check("E19 MSSQL 执行计划（明确说明不支持）",
          (not r["ok"]) and "SHOWPLAN" in (r.get("error") or ""),
          (r.get("error") or "")[:60])
    r = get(f"/api/meta/privileges?connection_id={MS}&schema=dbo")
    check("E20 MSSQL 权限", r["ok"], f"{len(r.get('privileges',[]))} 条")

print("\n"+"="*70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("="*70)
sys.exit(1 if FAIL else 0)
