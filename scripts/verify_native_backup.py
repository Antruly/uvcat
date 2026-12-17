#!/usr/bin/env python3
"""官方格式备份 / 还原验收（mysqldump / pg_dump / mongodump / SQL Server .bak）

依赖 devdb-mysql、devdb-postgres、uvcat-mongo 三个容器；缺任何一个都打
SKIP、退出码 0，不计入 PASS。
"""
from verify_creds import cred as _vc
import json, os, subprocess, sys, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYP = _vc('UVDB_MYSQL_ROOT_PASS')
PGP = _vc('UVCAT_PG_PASSWORD')
OUT = "/tmp/native-bak-test"
CONTAINERS = ["devdb-mysql", "devdb-postgres", "uvcat-mongo"]
PASS, FAIL = [], []

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with urllib.request.urlopen(req, timeout=300) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def conn(kind, db, port, user, pw):
    r = post("/api/connect", {"kind":kind,"host":"127.0.0.1","port":port,
                              "user":user,"password":pw,"database":db})
    return r.get("connection_id")

def sh(cmd, inp=None):
    return subprocess.run(cmd, input=inp, text=True, capture_output=True)

def one_line(text, limit=240):
    """把多行报错压成一行，便于汇总行/日志阅读。"""
    text = " ".join(str(text).split())
    return text if len(text) <= limit else text[:limit] + "…"

def skip(reason):
    """能力不足（容器不在 / 连不上）：打印 SKIP，退出码 0，不计入 PASS。"""
    print(f"SKIP {reason}")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)

def probe_container(name):
    """容器不存在或未运行时返回 SKIP 原因（含探测命令与原始报错）。"""
    cmd = ["docker", "inspect", "-f", "{{.State.Running}}", name]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired) as e:
        return (f"容器 {name} 不在（无法探测）；探测：{' '.join(cmd)}；"
                f"报错：{one_line(e)}")
    if r.returncode == 0 and r.stdout.strip() == "true":
        return None
    raw = one_line((r.stderr or r.stdout).strip() or "状态不是 Running")
    if "No such object" in raw or "No such container" in raw:
        return f"容器 {name} 不在；探测：{' '.join(cmd)}；报错：{raw}"
    return f"容器 {name} 不在（未运行）；探测：{' '.join(cmd)}；报错：{raw}"

def probe_services():
    """容器在跑不代表库可登录：探一次 MySQL / PostgreSQL / MongoDB。"""
    checks = [
        ("MySQL", ["docker", "exec", "devdb-mysql", "mysql", "-uroot",
                   f"-p{MYP}", "-N", "-e", "SELECT 1"]),
        ("PostgreSQL", ["docker", "exec", "-e", f"PGPASSWORD={PGP}",
                        "devdb-postgres", "psql", "-U", "dev", "-d", "devdb",
                        "-t", "-A", "-c", "SELECT 1"]),
        ("MongoDB", ["docker", "exec", "uvcat-mongo", "mongosh", "--quiet",
                     "--eval", "db.runCommand({ping:1}).ok"]),
    ]
    for label, cmd in checks:
        r = sh(cmd)
        if r.returncode == 0:
            continue
        raw = one_line((r.stderr or r.stdout).strip() or f"退出码 {r.returncode}")
        return (f"{label} 连不上（容器在跑，登录/探测失败）；"
                f"探测：{one_line(' '.join(cmd), 160)}；报错：{raw}")
    return None

print("="*70)
print("官方格式备份 / 还原验收")
print("="*70)

# 能力探测：本机缺容器 / 服务连不上时这不是代码坏了，
# 打 SKIP、退出码 0，不计入 PASS。
for _name in CONTAINERS:
    _reason = probe_container(_name)
    if _reason:
        skip(_reason)
_reason = probe_services()
if _reason:
    skip(_reason)

os.makedirs(OUT, exist_ok=True)
for f in os.listdir(OUT):
    os.remove(os.path.join(OUT, f))

# ---------- MySQL ----------
print("\n[MySQL] mysqldump")
c = conn("mysql", "uvcat_test", 3306, "root", MYP)
r = post("/api/backup/native", {"connection_id": c, "schema": "uvcat_test",
                                "output": f"{OUT}/mysql.sql", "format": "sql_dump"})
check("M1 mysqldump 成功", r["ok"], (r.get("error") or "")[:60])
check("M2 文件有内容", r.get("bytes", 0) > 1000, f"{r.get('bytes')} 字节")
sql = open(f"{OUT}/mysql.sql", encoding='utf-8', errors='replace').read()
check("M3 含 CREATE TABLE", "CREATE TABLE" in sql)
check("M4 含 INSERT", "INSERT INTO" in sql)
check("M5 含中文", "张三" in sql or "王五" in sql)

# MySQL 还原
sh(['docker','exec','devdb-mysql','mysql','-uroot',f'-p{MYP}','-e',
    'DROP DATABASE IF EXISTS nrestore; CREATE DATABASE nrestore; GRANT ALL ON nrestore.* TO \'dev\'@\'%\''])
c2 = conn("mysql", "nrestore", 3306, "root", MYP)
r = post("/api/backup/native", {"connection_id": c2, "schema": "nrestore",
                                "restore_from": f"{OUT}/mysql.sql"})
out = sh(['docker','exec','devdb-mysql','mysql','-udev','-p' + _vc('UVCAT_MYSQL_PASSWORD'),'-N','-e',
          'SHOW TABLES FROM nrestore'])
tables = out.stdout.split()
check("M6 还原表数", len(tables) >= 3, str(tables))

# ---------- PostgreSQL ----------
print("\n[PostgreSQL] pg_dump")
c = conn("postgres", "uvcat_pg", 5432, "dev", PGP)
r = post("/api/backup/native", {"connection_id": c, "schema": "public",
                                "output": f"{OUT}/pg.sql", "format": "sql_dump"})
check("P1 pg_dump plain", r["ok"], (r.get("error") or "")[:60])
check("P2 文件有内容", r.get("bytes", 0) > 500, f"{r.get('bytes')} 字节")
sql = open(f"{OUT}/pg.sql", encoding='utf-8', errors='replace').read()
check("P3 含 CREATE TABLE", "CREATE TABLE" in sql)
check("P4 含 COPY/INSERT", "COPY " in sql or "INSERT INTO" in sql)

r = post("/api/backup/native", {"connection_id": c, "schema": "public",
                                "output": f"{OUT}/pg.dump", "format": "pg_custom"})
check("P5 pg_dump custom", r["ok"], (r.get("error") or "")[:60])
check("P6 custom 大小正确", r.get("bytes", 0) > 500, f"{r.get('bytes')} 字节")

# PG 还原
sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
    "SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname='pg_nrestore'"])
sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
    'DROP DATABASE IF EXISTS pg_nrestore'])
sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
    'CREATE DATABASE pg_nrestore'])
c2 = conn("postgres", "pg_nrestore", 5432, "dev", PGP)
r = post("/api/backup/native", {"connection_id": c2, "schema": "public",
                                "restore_from": f"{OUT}/pg.dump", "format": "pg_custom"})
check("P7 pg_restore", r["ok"], (r.get("error") or "")[:60])
out = sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev',
          '-d','pg_nrestore','-t','-A','-c',
          "SELECT tablename FROM pg_tables WHERE schemaname='public'"])
tables = [t for t in out.stdout.split() if t]
check("P8 还原表数", len(tables) >= 2, str(tables))

# ---------- MongoDB ----------
print("\n[MongoDB] mongodump")
c = conn("mongodb", "uvcat", 27017, "", "")
r = post("/api/backup/native", {"connection_id": c, "schema": "uvcat",
                                "output": f"{OUT}/mongo.archive", "format": "mongo_archive"})
check("G1 mongodump archive", r["ok"], (r.get("error") or "")[:60])
check("G2 文件有内容", r.get("bytes", 0) > 100, f"{r.get('bytes')} 字节")

# ---------- SQL Server / Oracle（无服务端，只验证错误处理）----------
print("\n[SQL Server / Oracle]")
try:
    r = post("/api/backup/native", {"connection_id": "nonexistent", "schema": "db",
                                    "output": f"{OUT}/x.bak", "format": "mssql_bak"})
    check("X1 无效连接被拒", not r.get("ok"), (r.get("error") or "")[:40])
except urllib.error.HTTPError as e:
    body = e.read().decode('utf-8', 'replace')
    check("X1 无效连接被拒", e.code == 400 and "unknown connection" in body, f"HTTP {e.code}")

print("\n"+"="*70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP 0")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("="*70)
sys.exit(1 if FAIL else 0)
