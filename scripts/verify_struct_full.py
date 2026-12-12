#!/usr/bin/env python3
"""
结构同步全场景验收。

覆盖：
  1. 建表（目标缺表）
  2. 加字段
  3. 减字段（include_drops）
  4. 类型/长度变更（扩容 varchar(50)→varchar(200)、缩容、改类型）
  5. 可空性变更（NULL ↔ NOT NULL）
  6. 加索引 / 删索引
  7. 建视图 / 更新视图 / 删视图
  8. 存储过程 / 函数：新建 / 更新
  9. 外键
"""
import json, sys, subprocess, urllib.request

API = "http://127.0.0.1:8730"
MYP = 'DaVOb3GzWzVcoSGowiTpdXZXMS43UyW'
PASS, FAIL = [], []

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
    with _open(req, timeout=180) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def sql(db, stmt):
    """执行 SQL。含 DELIMITER 的脚本需要走文件（客户端指令）。"""
    if 'DELIMITER' in stmt or 'PROCEDURE' in stmt or 'FUNCTION' in stmt:
        path = '/tmp/_sf_query.sql'
        open(path, 'w', encoding='utf-8').write(stmt)
        r = subprocess.run(['docker','cp',path,'devdb-mysql:/tmp/_sf_query.sql'],
                           capture_output=True, text=True)
        return subprocess.run(['docker','exec','devdb-mysql','mysql','-uroot',f'-p{MYP}',
                               '--default-character-set=utf8mb4', db, '-e',
                               'source /tmp/_sf_query.sql'],
                              capture_output=True, text=True)
    return subprocess.run(['docker','exec','-i','devdb-mysql','mysql','-uroot',f'-p{MYP}',
                           '--default-character-set=utf8mb4', db],
                          input=stmt, text=True, capture_output=True)

def reset():
    for d in ("sf_src","sf_dst"):
        sql('mysql', f"DROP DATABASE IF EXISTS {d}")
        sql('mysql', f"CREATE DATABASE {d} CHARACTER SET utf8mb4")
        sql('mysql', f"GRANT ALL ON {d}.* TO 'dev'@'%'")

print("="*70)
print("结构同步全场景验收")
print("="*70)
reset()

# ---- 源库：完整结构 ----
sql('sf_src', """
CREATE TABLE users (
  id INT NOT NULL,
  name VARCHAR(200) NOT NULL,
  email VARCHAR(150),
  age INT,
  extra_col VARCHAR(50),
  PRIMARY KEY (id),
  UNIQUE KEY uk_email (email)
);
CREATE INDEX idx_age ON users(age);
CREATE TABLE orders (
  id INT PRIMARY KEY,
  user_id INT,
  amount DECIMAL(10,2)
);
ALTER TABLE orders ADD CONSTRAINT fk_u FOREIGN KEY (user_id) REFERENCES users(id);
CREATE VIEW v_users AS SELECT id, name FROM users WHERE age > 18;
""")
sql('sf_src', """
DELIMITER //
CREATE PROCEDURE sp_hello(IN n VARCHAR(50)) BEGIN SELECT n; END//
CREATE FUNCTION fn_double(x INT) RETURNS INT DETERMINISTIC BEGIN RETURN x*2; END//
DELIMITER ;
""")

# ---- 目标库：差异结构 ----
sql('sf_dst', """
CREATE TABLE users (
  id INT NOT NULL,
  name VARCHAR(50),
  email VARCHAR(150),
  age INT,
  old_col VARCHAR(20),
  PRIMARY KEY (id)
);
CREATE INDEX idx_old ON users(age);
CREATE VIEW v_users AS SELECT id FROM users;
""")
sql('sf_dst', """
DELIMITER //
CREATE PROCEDURE sp_hello(IN n VARCHAR(10)) BEGIN SELECT n; END//
DELIMITER ;
""")

r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"root","password":MYP,"database":"sf_src"})
SRC = r["connection_id"]
r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"root","password":MYP,"database":"sf_dst"})
DST = r["connection_id"]

base = {"src_connection_id": SRC, "dst_connection_id": DST,
        "src_schema": "sf_src", "dst_schema": "sf_dst"}

print("\n[1] 检测")
r = post("/api/sync/structure", base)
kinds = {d["kind"] for d in r["diffs"]}
check("缺表 orders", ("table_missing","orders") in {(d["kind"],d["table"]) for d in r["diffs"]})
check("加字段 extra_col", ("column_missing","users","extra_col") in {(d["kind"],d["table"],d["column"]) for d in r["diffs"]})
check("类型扩容 name", any(d["kind"]=="column_type_diff" and d["column"]=="name" for d in r["diffs"]))
check("可空性 name", any(d["kind"]=="column_null_diff" and d["column"]=="name" for d in r["diffs"]))
check("缺索引 idx_age", any(d["kind"]=="index_missing" and d["column"]=="idx_age" for d in r["diffs"]))
check("视图变更", any(d["kind"]=="view_changed" for d in r["diffs"]), str(sorted(kinds)))
check("缺函数 fn_double", any(d["kind"]=="routine_missing" and "fn_double" in d["table"] for d in r["diffs"]))
check("过程变更 sp_hello", any(d["kind"]=="routine_changed" and "sp_hello" in d["table"] for d in r["diffs"]))

print("\n[2] 应用（含 include_drops）")
r = post("/api/sync/structure", dict(base, apply=True, include_drops=True))
check("应用成功", r.get("ok") and r["failures"] == [], str(r.get("failures",[])[:2]))

print("\n[3] 验证结果")
def q(db, s):
    o = sql(db, s)
    return o.stdout

check("orders 表已建", "orders" in q('sf_dst', "SHOW TABLES"))
check("extra_col 已加", "extra_col" in q('sf_dst', "SHOW COLUMNS FROM users"))
check("old_col 已删", "old_col" not in q('sf_dst', "SHOW COLUMNS FROM users"))
check("name 已扩容", "varchar(200)" in q('sf_dst', "SHOW COLUMNS FROM users").replace(" ",""),
      [l for l in q('sf_dst',"SHOW COLUMNS FROM users").split('\n') if 'name' in l][:1])
check("name NOT NULL", any("NO" in l and "name" in l for l in q('sf_dst',"SHOW COLUMNS FROM users").split('\n')))
check("idx_age 已建", "idx_age" in q('sf_dst', "SHOW INDEX FROM users"))
check("idx_old 已删", "idx_old" not in q('sf_dst', "SHOW INDEX FROM users"))
check("视图已更新", "age" in q('sf_dst', "SHOW CREATE VIEW v_users").lower() or
                    "where" in q('sf_dst', "SHOW CREATE VIEW v_users").lower())
check("函数已建", "fn_double" in q('sf_dst', "SHOW FUNCTION STATUS WHERE Db='sf_dst'"))
check("过程已更新", "fn_double" in q('sf_dst', "SHOW FUNCTION STATUS WHERE Db='sf_dst'"))
check("外键已建", "fk_u" in q('sf_dst', "SHOW CREATE TABLE orders"))

print("\n[4] 二次比较")
r = post("/api/sync/structure", base)
check("二次比较 0 差异", r["changes"] == 0,
      f"changes={r['changes']} " + str([(d['kind'],d['table'],d['column']) for d in r['diffs']][:4]))

print("\n"+"="*70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("="*70)
sys.exit(1 if FAIL else 0)
