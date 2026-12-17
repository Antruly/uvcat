#!/usr/bin/env python3
"""uvcat API 对齐验证脚本 —— 逐项对照 参考实现行为"""
from verify_creds import cred as _vc
import json, subprocess, sys, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
CONN = None
PASS, FAIL, WARN = [], [], []

def post(path, payload):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"},
        method="POST")
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.loads(r.read())

def q(sql):
    return post("/api/query", {"connection_id": CONN, "sql": sql})

def qp(sql, params):
    return post("/api/query", {"connection_id": CONN, "sql": sql, "params": params})

def check(name, cond, detail=""):
    tag = "PASS" if cond else "FAIL"
    (PASS if cond else FAIL).append(name)
    print(f"  [{tag}] {name}" + (f"  {detail}" if detail else ""))

def warn(name, detail):
    WARN.append(name)
    print(f"  [WARN] {name}  {detail}")

def mysql_cli(sql):
    """用 docker 里的 mysql 客户端取基准结果"""
    out = subprocess.run(
        ["docker", "exec", "devdb-mysql", "mysql", "-udev", "-p" + _vc("UVCAT_MYSQL_PASSWORD"),
         "uvcat_test", "-N", "-B", "-e", sql],
        capture_output=True, text=True)
    return out.stdout.strip()

print("=" * 66)
print("uvcat API 对齐验证")
print("=" * 66)

# ---------- A1 连接 ----------
print("\n[A] 连接与会话")
r = post("/api/connect", {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                          "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
                          "database": "uvcat_test"})
check("A1 建立连接", r.get("ok") is True, f"connection_id={r.get('connection_id')}")
CONN = r.get("connection_id")

# ---------- C1 SELECT ----------
print("\n[C] 查询执行")
r = q("SELECT id, name, email, age FROM users ORDER BY id")
check("C1 SELECT 返回结果集", r["ok"] and len(r["columns"]) == 4)
check("C1 列名正确", [c["name"] for c in r["columns"]] == ["id", "name", "email", "age"],
      str([c["name"] for c in r["columns"]]))
check("C1 行数正确", len(r["rows"]) == 3, f"{len(r['rows'])} 行")

# 编码检查
name0 = r["rows"][0][1]
check("C1 UTF-8 中文正确", name0 == "张三",
      f"得到 {name0!r}")

# ---------- C9 NULL ----------
r = q("SELECT name, email FROM users WHERE id=3")
null_cell = r["rows"][0][1]
check("C9 NULL 保留", null_cell == "\\N", f"得到 {null_cell!r}")

# NULL 与空串区分
q("INSERT INTO users(name,email) VALUES('es','')")
r = q("SELECT name,email FROM users WHERE email=''")
empty_cell = r["rows"][0][1]
check("C9 空串与 NULL 可区分", empty_cell == "" and empty_cell != "\\N",
      f"空串={empty_cell!r}")
q("DELETE FROM users WHERE name='es'")

# ---------- C2 DML ----------
r = q("UPDATE users SET age=age+1 WHERE id=1")
check("C2 UPDATE 影响行数", r["ok"] and r["affected_rows"] == 1,
      f"affected_rows={r['affected_rows']}")

r = q("INSERT INTO users(name,email,age) VALUES('tmp','tmp@e.com',20)")
check("C2 INSERT 影响行数", r["ok"] and r["affected_rows"] == 1,
      f"affected_rows={r['affected_rows']}")

r = q("DELETE FROM users WHERE email='tmp@e.com'")
check("C2 DELETE 影响行数", r["ok"] and r["affected_rows"] == 1,
      f"affected_rows={r['affected_rows']}")

# ---------- C3 DDL ----------
r = q("CREATE TABLE IF NOT EXISTS api_test (id INT PRIMARY KEY, v TEXT)")
check("C3 CREATE TABLE", r["ok"] is True)
r = q("DROP TABLE IF EXISTS api_test")
check("C3 DROP TABLE", r["ok"] is True)

# ---------- C4 错误处理 ----------
r = q("SELECT * FROM no_such_table")
check("C4 错误返回", r["ok"] is False and "error" in r,
      f"error={r.get('error','')[:50]}")

# ---------- C6 耗时 ----------
r = q("SELECT SLEEP(0.15)")
check("C6 耗时统计", r["ok"] and 100 <= r["elapsed_ms"] <= 400,
      f"elapsed_ms={r['elapsed_ms']}")

# ---------- C10 二进制 ----------
r = q("SELECT MD5('abc') AS h, HEX(0x00FF) AS b")
check("C10 函数结果", r["ok"] and r["rows"][0][1] == "00FF",
      str(r["rows"]))

# ---------- C7 多语句 ----------
r = q("SELECT 1; SELECT 2")
check("C7 多语句返回两个结果集",
      r["ok"] and r.get("results") and len(r["results"]) == 2
      and r["results"][0]["rows"] == [["1"]]
      and r["results"][1]["rows"] == [["2"]],
      str(r.get("results")))
check("C7 兼容字段等于第一个结果集",
      r["ok"] and r["rows"] == [["1"]] and r["columns"] == r["results"][0]["columns"],
      str(r.get("rows")))

# ---------- C5 大结果 ----------
r = q("SELECT COUNT(*) FROM information_schema.COLUMNS")
check("C5 大结果集", r["ok"] and int(r["rows"][0][0]) > 100,
      f"计数={r['rows'][0][0]}")

# ---------- C8 参数化查询 ----------
r = qp("SELECT id,name FROM users WHERE age > ? ORDER BY id", ["20"])
check("C8 参数化 SELECT", r["ok"] and len(r["rows"]) >= 1,
      f"{len(r['rows'])} 行")

r = qp("SELECT COUNT(*) FROM users WHERE name = ?", ["x' OR '1'='1"])
check("C8 参数化防注入", r["ok"] and r["rows"][0][0] == "0",
      f"计数={r['rows'][0][0]}（应为 0）")

# 值必须和当前值不同：MySQL 的 affected_rows 是「真正改变的行数」，
# 改成本身相同的值会回 0（这是正确行为，不是 bug）。早先这里只是随机选
# 30~60，有约 3% 概率撞上原值而被误判成失败（全量门禁偶发）。
import random
cur = q("SELECT age FROM users WHERE id = 2")
cur_age = cur["rows"][0][0] if cur.get("ok") and cur.get("rows") else ""
candidates = [str(a) for a in range(30, 61) if str(a) != str(cur_age)]
new_age = random.choice(candidates) if candidates else "31"
r = qp("UPDATE users SET age = ? WHERE id = ?", [new_age, "2"])
check("C8 参数化 UPDATE", r["ok"] and r["affected_rows"] == 1,
      f"age={new_age} affected={r['affected_rows']}")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  WARN {len(WARN)}")
if FAIL:
    print("\n失败项:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
