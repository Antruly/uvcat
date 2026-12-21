#!/usr/bin/env python3
"""对象操作验收：重命名 / 清空 / 删除（多后端）"""
from verify_creds import cred as _vc
import json, subprocess, sys, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYP = _vc('UVDB_MYSQL_ROOT_PASS')
PGP = _vc('UVCAT_PG_PASSWORD')
PASS, FAIL = [], []

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with urllib.request.urlopen(req, timeout=120) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def conn(kind, db, port, user, pw):
    return post("/api/connect", {"kind":kind,"host":"127.0.0.1","port":port,
                                 "user":user,"password":pw,"database":db}).get("connection_id")

def op(cid, o, kind, schema, name, **kw):
    p = {"connection_id": cid, "op": o, "kind": kind, "schema": schema, "name": name}
    p.update(kw)
    return post("/api/object/op", p)

print("="*70)
print("对象操作验收")
print("="*70)

# ---------- MySQL ----------
print("\n[MySQL]")
subprocess.run(['docker','exec','-i','devdb-mysql','mysql','-uroot',f'-p{MYP}'],
               input="DROP DATABASE IF EXISTS obj_test; CREATE DATABASE obj_test;"
                     "GRANT ALL ON obj_test.* TO 'dev'@'%';", text=True, capture_output=True)
M = conn("mysql", "obj_test", 3306, "root", MYP)
post("/api/query", {"connection_id": M, "sql":
    "CREATE TABLE t1 (id INT PRIMARY KEY, v VARCHAR(20));"
    "INSERT INTO t1 VALUES (1,'a'),(2,'b')"})

r = op(M, "rename", "table", "obj_test", "t1", new_name="t1_renamed")
check("M1 重命名表", r["ok"], r.get("sql","")[:60])
r = post("/api/query", {"connection_id": M, "sql": "SELECT COUNT(*) FROM t1_renamed"})
check("M2 重命名生效", r["ok"] and r["rows"][0][0] == "2")

r = op(M, "truncate", "table", "obj_test", "t1_renamed")
check("M3 清空表", r["ok"], r.get("sql","")[:50])
r = post("/api/query", {"connection_id": M, "sql": "SELECT COUNT(*) FROM t1_renamed"})
check("M4 清空生效", r["ok"] and r["rows"][0][0] == "0")

r = op(M, "drop", "table", "obj_test", "t1_renamed")
check("M5 删除表", r["ok"], r.get("sql","")[:60])
r = post("/api/query", {"connection_id": M, "sql": "SELECT COUNT(*) FROM t1_renamed"})
check("M6 删除生效", not r["ok"])

# 视图
post("/api/query", {"connection_id": M, "sql":
    "CREATE TABLE src (id INT); CREATE VIEW v AS SELECT id FROM src"})
r = op(M, "drop", "view", "obj_test", "v")
check("M7 删除视图", r["ok"], r.get("sql","")[:60])

# ---------- PostgreSQL ----------
print("\n[PostgreSQL]")
subprocess.run(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
    "SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname='obj_pg'"], capture_output=True)
subprocess.run(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
    "DROP DATABASE IF EXISTS obj_pg"], capture_output=True)
subprocess.run(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
    "CREATE DATABASE obj_pg"], capture_output=True)
P = conn("postgres", "obj_pg", 5432, "dev", PGP)
post("/api/query", {"connection_id": P, "sql":
    "CREATE TABLE t1 (id INT PRIMARY KEY, v VARCHAR(20));"
    "INSERT INTO t1 VALUES (1,'a'),(2,'b')"})

r = op(P, "rename", "table", "public", "t1", new_name="t1_renamed")
check("P1 重命名表", r["ok"], r.get("sql","")[:70])
r = post("/api/query", {"connection_id": P, "sql": "SELECT COUNT(*) FROM t1_renamed"})
check("P2 重命名生效", r["ok"] and r["rows"][0][0] == "2")

r = op(P, "truncate", "table", "public", "t1_renamed")
check("P3 清空表", r["ok"], r.get("sql","")[:60])

r = op(P, "drop", "table", "public", "t1_renamed")
check("P4 删除表", r["ok"], r.get("sql","")[:70])

# 序列
post("/api/query", {"connection_id": P, "sql": "CREATE SEQUENCE test_seq"})
r = op(P, "drop", "sequence", "public", "test_seq")
check("P5 删除序列", r["ok"], r.get("sql","")[:70])

# ---------- SQLite ----------
print("\n[SQLite]")
import os
# 先删文件再建连接（否则旧连接持有已删除的 inode）
if os.path.exists('/tmp/obj_sqlite.db'): os.remove('/tmp/obj_sqlite.db')
S = conn("sqlite", "/tmp/obj_sqlite.db", 0, "", "")
post("/api/query", {"connection_id": S, "sql":
    "CREATE TABLE t1 (id INTEGER PRIMARY KEY, v TEXT);"
    "INSERT INTO t1 VALUES (1,'a'),(2,'b')"})

r = op(S, "rename", "table", "main", "t1", new_name="t1_renamed")
check("S1 重命名表", r["ok"], r.get("sql","")[:70])
r = post("/api/query", {"connection_id": S, "sql": "SELECT COUNT(*) FROM t1_renamed"})
check("S2 重命名生效", r["ok"] and r["rows"][0][0] == "2")

r = op(S, "truncate", "table", "main", "t1_renamed")
check("S3 清空表（DELETE）", r["ok"] and "DELETE" in r.get("sql",""), r.get("sql","")[:50])
r = post("/api/query", {"connection_id": S, "sql": "SELECT COUNT(*) FROM t1_renamed"})
check("S4 清空生效", r["ok"] and r["rows"][0][0] == "0")

r = op(S, "drop", "table", "main", "t1_renamed")
check("S5 删除表", r["ok"], r.get("sql","")[:70])

# ---------- SQL Server ----------
print("\n[SQL Server]")
subprocess.run(['docker','exec','uvcat-mssql','/opt/mssql-tools18/bin/sqlcmd',
                '-S','localhost','-U','sa','-P',_vc('UVCAT_MSSQL_PASSWORD'),'-C','-Q',
                "IF DB_ID('obj_sqlsrv') IS NOT NULL DROP DATABASE obj_sqlsrv; CREATE DATABASE obj_sqlsrv"],
               capture_output=True)
try:
    MS = conn("sqlserver", "obj_sqlsrv", 1433, "sa", _vc("UVCAT_MSSQL_PASSWORD"))
except Exception as e:
    MS = None
    print(f"  [SKIP] SQL Server 连接失败（容器未启动？）: {str(e)[:120]}")
if not MS:
    print("  [SKIP] SQL Server 容器未启动，跳过 SQL Server 对象用例")
else:
    # FreeTDS 不支持 DROP IF EXISTS，用查询判断再删
    chk = post("/api/query", {"connection_id": MS, "sql":
        "SELECT 1 FROM sys.tables WHERE name='t1'"})
    if chk.get("ok") and chk.get("rows"):
        post("/api/query", {"connection_id": MS, "sql": "DROP TABLE t1"})
    r0 = post("/api/query", {"connection_id": MS, "sql":
        "CREATE TABLE t1 (id INT PRIMARY KEY, v NVARCHAR(20))"})
    check("X0 建表", r0["ok"], (r0.get("error") or "")[:60])
    r = op(MS, "truncate", "table", "dbo", "t1")
    check("X1 清空表", r["ok"], r.get("sql","")[:60])
    r = op(MS, "drop", "table", "dbo", "t1")
    check("X2 删除表", r["ok"], r.get("sql","")[:70])

print("\n"+"="*70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("="*70)
sys.exit(1 if FAIL else 0)
