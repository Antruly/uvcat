#!/usr/bin/env python3
"""uvcat 备份 API 验收（F 类）"""
import json, os, sys, shutil, urllib.request
from pathlib import Path

API = "http://127.0.0.1:8730"
BASE = str(Path(__file__).resolve().parent.parent / "data" / "test-backup")
CONN, PASS, FAIL = None, [], []

def _open(req, timeout=180):
    """HTTPError 只给一句 "400 Bad Request" 看不出原因：把服务端返回体带出来。"""
    try:
        return urllib.request.urlopen(req, timeout=timeout)
    except urllib.error.HTTPError as e:
        try:
            body = e.read().decode("utf-8", "replace")
        except Exception:
            body = "<无响应体>"
        raise SystemExit("HTTP %s %s -> %s" % (e.code, req.full_url, body[:500]))

def post(path, payload):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    with _open(req, timeout=60) as r:
        return json.loads(r.read())

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

print("=" * 66)
print("uvcat 备份 API 验收")
print("=" * 66)

r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":"devpass",
                          "database":"uvcat_test"})
CONN = r["connection_id"]
check("连接", r.get("ok") is True, CONN)

print("\n[F] 备份")
shutil.rmtree(BASE, ignore_errors=True)

r = post("/api/backup/schema", {
    "connection_id": CONN, "schema": "uvcat_test", "output_dir": BASE})
check("F1 备份 schema", r["ok"], f"tables={r['tables']} rows={r['rows']}")
check("F1 字节数有效", r["bytes"] > 0, f"{r['bytes']} 字节")
check("F1 无警告", r["warnings"] == [], str(r["warnings"]))

# 产物检查
check("F1 manifest.json", os.path.exists(f"{BASE}/manifest.json"))
check("F1 结构文件", os.path.exists(f"{BASE}/schema/users.sql"))
check("F1 数据文件", os.path.exists(f"{BASE}/data/users.tsv.gz"))

mf = json.load(open(f"{BASE}/manifest.json"))
check("F1 manifest 格式", mf["format"] == "uvcat-backup" and mf["version"] == 1)
names = {t["name"] for t in mf["tables"]}
check("F1 表清单", names == {"users", "orders", "tmp_t"}, str(names))

# 数据内容校验
import gzip
with gzip.open(f"{BASE}/data/users.tsv.gz", "rt", encoding="utf-8") as f:
    lines = f.read().splitlines()
check("F1 数据行数", len(lines) == 4, f"{len(lines)-1} 行数据")
check("F1 表头正确", lines[0].split("\t")[1] == "name")
check("F1 中文完整", "张三" in lines[1], lines[1][:40])
check("F1 NULL 标记", "\\N" in lines[2], lines[2][:40])

# 结构内容
ddl = open(f"{BASE}/schema/users.sql", encoding="utf-8").read()
check("F2 结构完整", "CREATE TABLE" in ddl and "AUTO_INCREMENT" in ddl)

print("\n[F] SQL 导出")
sql_out = str(Path(__file__).resolve().parent.parent / "data" / "test-dump.sql")
r = post("/api/backup/dump_sql", {
    "connection_id": CONN, "schema": "uvcat_test", "output_file": sql_out})
check("F3 SQL 导出", r["ok"] and r["tables"] == 3, f"rows={r['rows']}")
txt = open(sql_out, encoding="utf-8").read()
check("F3 含 CREATE TABLE", txt.count("CREATE TABLE") == 3)
check("F3 含 INSERT", txt.count("INSERT INTO") >= 6)
check("F3 中文正确", "张三" in txt)

print("\n[F] uvb 兼容读取")
r = post("/api/backup/uvb/read", {"path": "/tmp/nonexistent.nb3"})
check("F4 uvb 明确标记读取失败", r.get("ok") is False and "error" in r,
      "不存在的文件不会假装成功")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败:")
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
