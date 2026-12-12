#!/usr/bin/env python3
"""uvcat 结构同步 / 数据同步验收"""
import json, sys, urllib.request

API = "http://127.0.0.1:8730"
SRC, DST, PASS, FAIL = None, None, [], []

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
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with _open(req, timeout=120) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def setup():
    """用容器重建两个测试库（分步执行，避免多语句限制）"""
    import subprocess
    PW = 'DaVOb3GzWzVcoSGowiTpdXZXMS43UyW'
    def sql(db, stmt):
        r = subprocess.run(['docker','exec','-i','devdb-mysql','mysql','-uroot',
                        f'-p{PW}','--default-character-set=utf8mb4','-N',db],
                       input=stmt, text=True, capture_output=True)
        if r.returncode != 0:
            print("  [setup error]", r.stderr[:200])
        return r
    sql('mysql', "DROP DATABASE IF EXISTS sync_src;")
    sql('mysql', "DROP DATABASE IF EXISTS sync_dst;")
    sql('mysql', "CREATE DATABASE sync_src;")
    sql('mysql', "CREATE DATABASE sync_dst;")
    sql('mysql', "GRANT ALL ON sync_src.* TO 'dev'@'%';")
    sql('mysql', "GRANT ALL ON sync_dst.* TO 'dev'@'%';")
    sql('sync_src', """
CREATE TABLE users (id INT PRIMARY KEY, name VARCHAR(50) NOT NULL, age INT, email VARCHAR(100));
CREATE INDEX idx_age ON users(age);
INSERT INTO users VALUES (1,'张三',28,'z@e.com'),(2,'李四',35,'l@e.com'),(3,'王五',19,NULL);
CREATE TABLE orders (id INT PRIMARY KEY, amount DECIMAL(10,2));
INSERT INTO orders VALUES (1,99.90);
""")
    sql('sync_dst', """
CREATE TABLE users (id INT PRIMARY KEY, name VARCHAR(50), age INT);
INSERT INTO users VALUES (1,'张三',28),(2,'李四',99),(4,'赵六',40);
""")

print("=" * 66)
print("结构同步 / 数据同步验收")
print("=" * 66)

setup()

r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":"devpass","database":"sync_src"})
SRC = r.get("connection_id")
r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":"devpass","database":"sync_dst"})
DST = r.get("connection_id")
check("S0 建立两个连接", SRC and DST, f"{SRC} / {DST}")

# ---------- 结构同步 ----------
print("\n[结构同步]")
base = {"src_connection_id": SRC, "dst_connection_id": DST,
        "src_schema": "sync_src", "dst_schema": "sync_dst"}

r = post("/api/sync/structure", base)
check("S1 检测差异", r["ok"] and r["changes"] >= 2, f"changes={r.get('changes')}")

kinds = {(d["kind"], d["table"], d["column"]) for d in r["diffs"]}
check("S2 检测缺列", ("column_missing","users","email") in kinds)
check("S3 检测缺表", ("table_missing","orders","") in kinds)
check("S4 检测可空性差异", ("column_null_diff","users","name") in kinds)
check("S5 检测缺索引", ("index_missing","users","idx_age") in kinds)
check("S6 生成 DDL 脚本", "ALTER TABLE" in r["script"] and "CREATE TABLE" in r["script"],
      r["script"][:60].replace("\n"," "))

r = post("/api/sync/structure", dict(base, apply=True))
check("S7 应用结构同步", r["ok"] and r["applied"] and r["failures"] == [],
      str(r.get("failures")))

r = post("/api/sync/structure", base)
check("S8 再比较无结构差异", r["ok"] and r["changes"] == 0, f"changes={r.get('changes')}")

# ---------- 数据同步 ----------
print("\n[数据同步]")
r = post("/api/sync/data", base)
check("T1 检测数据差异", r["ok"] and r["inserts"] >= 1 and r["updates"] >= 1,
      f"ins={r.get('inserts')} upd={r.get('updates')}")
check("T2 生成 INSERT", "INSERT INTO" in r["script"])
check("T3 生成 UPDATE", "UPDATE" in r["script"])
check("T4 默认不生成 DELETE", "DELETE" not in r["script"])

r = post("/api/sync/data", dict(base, apply=True))
check("T5 应用数据同步", r["ok"] and r["applied"] and r["failures"] == [],
      str(r.get("failures")))

r = post("/api/sync/data", base)
check("T6 再比较无数据差异", r["ok"] and r["inserts"] == 0 and r["updates"] == 0,
      f"ins={r.get('inserts')} upd={r.get('updates')}")

# 带 deletes
r = post("/api/sync/data", dict(base, include_deletes=True))
check("T7 include_deletes 生成 DELETE", r["ok"] and "DELETE" in r["script"],
      f"del={r.get('deletes')}")

# 安全：未 apply 时目标库不应改变
print("\n[安全]")
import subprocess
def count(db):
    out = subprocess.run(['docker','exec','devdb-mysql','mysql','-udev','-pdevpass',
                          db,'-N','-e','SELECT COUNT(*) FROM users'],
                         capture_output=True, text=True)
    return out.stdout.strip()

n_dst = count('sync_dst')
r = post("/api/sync/data", dict(base, include_deletes=True))   # dry-run
check("A1 dry-run 不改目标库", count('sync_dst') == n_dst, f"行数={n_dst}")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
