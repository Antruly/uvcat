#!/usr/bin/env python3
"""uvcat 数据编辑 API 验收（D 类）"""
from verify_creds import cred as _vc
import json, sys, urllib.request, urllib.parse

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
CONN, PASS, FAIL = None, [], []

def get(path):
    with urllib.request.urlopen(API + path, timeout=30) as r:
        return json.loads(r.read())

def post(path, payload):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.loads(r.read())

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def q(sql, params=None):
    p = {"connection_id": CONN, "sql": sql}
    if params is not None: p["params"] = params
    return post("/api/query", p)

print("=" * 66)
print("uvcat 数据编辑 API 验收")
print("=" * 66)

r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":_vc("UVCAT_MYSQL_PASSWORD"),
                          "database":"uvcat_test"})
CONN = r["connection_id"]
check("连接", r.get("ok") is True, CONN)

S, T = "uvcat_test", "users"
base = f"?connection_id={CONN}&schema={S}&table={T}"

print("\n[D] 数据编辑")
# D5 主键推断
r = get("/api/edit/locator" + base)
check("D5 主键推断", r["ok"] and r["keys"] == ["id"] and r["editable"], str(r["keys"]))

r = get(f"?connection_id={CONN}&schema=uvcat_test&table=v_active_users"
        if False else "/api/edit/locator?connection_id=" + CONN +
        "&schema=uvcat_test&table=v_active_users")
check("D5 视图无键 → 不可编辑", r["ok"] and r["keys"] == [] and not r["editable"])

# 确保库里有基础数据（其他测试可能清空过）
q("CREATE TABLE IF NOT EXISTS users (id INT AUTO_INCREMENT PRIMARY KEY, "
  "name VARCHAR(64), email VARCHAR(128), age INT, bio TEXT)")
r = q("SELECT COUNT(*) FROM users")
if r["ok"] and r["rows"][0][0] == "0":
    q("INSERT INTO users(name,email,age,bio) VALUES('甲','a@t.com',20,'x'),"
      "('乙','b@t.com',30,NULL)")

# 准备一行
q("DELETE FROM users WHERE email='edit@test.com'")
q("INSERT INTO users(name,email,age) VALUES(?,?,?)", ["编辑测试","edit@test.com","20"])
r = q("SELECT id FROM users WHERE email=?", ["edit@test.com"])
row_id = r["rows"][0][0]

# D1 单元格编辑
r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": S, "table": T,
    "column": "age", "value": "28",
    "key_columns": ["id"], "key_values": [row_id]})
check("D1 更新单元格", r["ok"] and r["affected"] == 1)
check("D1 SQL 参数化", "?" in r["sql"] and "28" not in r["sql"], r["sql"])

r2 = q("SELECT age FROM users WHERE id=?", [row_id])
check("D1 值已生效", r2["rows"][0][0] == "28", r2["rows"][0][0])

# 更新为 NULL（先确保有值，否则 affected=0 是 MySQL 正确行为）
post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": S, "table": T,
    "column": "bio", "value": "临时值",
    "key_columns": ["id"], "key_values": [row_id]})
r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": S, "table": T,
    "column": "bio", "is_null": True,
    "key_columns": ["id"], "key_values": [row_id]})
check("D1 设为 NULL", r["ok"] and r["affected"] == 1)
r2 = q("SELECT bio FROM users WHERE id=?", [row_id])
check("D1 NULL 已生效", r2["rows"][0][0] == "\\N", r2["rows"][0][0])

# D6 无主键保护
r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": S, "table": T,
    "column": "age", "value": "1",
    "key_columns": [], "key_values": []})
check("D6 无主键时拒绝", not r["ok"] and "主键" in r.get("error", ""),
      r.get("error", "")[:40])

# D3 删除行
r = post("/api/edit/delete_row", {
    "connection_id": CONN, "schema": S, "table": T,
    "key_columns": ["id"], "key_values": [row_id]})
check("D3 删除行", r["ok"] and r["affected"] == 1)

r = q("SELECT COUNT(*) FROM users WHERE id=?", [row_id])
check("D3 已删除", r["rows"][0][0] == "0")

# D2 参数化插入（对照：/api/query 手工 INSERT）
r = post("/api/query", {
    "connection_id": CONN,
    "sql": "INSERT INTO users(name,email,age) VALUES(?,?,?)",
    "params": ["插入测试", "ins@test.com", "40"]})
check("D2 参数化插入（/api/query）", r["ok"] and r["affected_rows"] == 1)
q("DELETE FROM users WHERE email='ins@test.com'")

# D2 插入行（路由）
q("DELETE FROM users WHERE email='ins_row@test.com'")
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": S, "table": T,
    "values": {"name": "插入行", "email": "ins_row@test.com",
               "age": 33, "bio": None}})
check("D2 插入行", r["ok"] and r.get("affected_rows") == 1,
      str(r.get("error", ""))[:80])
check("D2 返回自增 id", r.get("insert_id") not in (None, "", "0"),
      f"insert_id={r.get('insert_id')!r}")
check("D2 SQL 参数化", "?" in r.get("sql", "") and "插入行" not in r.get("sql", ""),
      r.get("sql", ""))

r2 = q("SELECT id,name,email,age,bio FROM users WHERE email=?", ["ins_row@test.com"])
check("D2 查回中文与 NULL", r2["ok"] and r2["rows"] and
      r2["rows"][0][1] == "插入行" and r2["rows"][0][2] == "ins_row@test.com" and
      r2["rows"][0][3] == "33" and r2["rows"][0][4] == "\\N",
      str(r2.get("rows")))
if r["ok"] and r.get("insert_id") and r2["rows"]:
    check("D2 insert_id 与落库一致", r["insert_id"] == r2["rows"][0][0],
          f"{r['insert_id']} vs {r2['rows'][0][0]}")

# D2 preview：只回 SQL，不落库
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": S, "table": T,
    "values": {"name": "预览", "email": "ins_preview@test.com"}, "preview": True})
check("D2 preview 只回 SQL", r["ok"] and r.get("preview") is True and
      "INSERT INTO" in r.get("sql", "") and "?" in r.get("sql", "") and
      "预览" not in r.get("sql", ""), r.get("sql", "")[:80])
r2 = q("SELECT COUNT(*) FROM users WHERE email=?", ["ins_preview@test.com"])
check("D2 preview 未落库", r2["ok"] and r2["rows"][0][0] == "0")

# D2 不存在的列：错误文本要指出列名
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": S, "table": T,
    "values": {"no_such_col": "x"}})
check("D2 不存在的列 → 拒绝", not r["ok"] and "no_such_col" in r.get("error", ""),
      r.get("error", "")[:80])

# D2 空 values → 拒绝
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": S, "table": T, "values": {}})
check("D2 空 values → 拒绝", not r["ok"] and r.get("error", ""),
      r.get("error", "")[:80])

# D2 类型错误 → ok:false + 驱动原文
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": S, "table": T,
    "values": {"name": "类型错", "email": "ins_bad@test.com", "age": "abc"}})
check("D2 类型错 → 驱动原文", not r["ok"] and r.get("error", ""),
      r.get("error", "")[:80])

# 清理插入行（走 delete_row）
q("DELETE FROM users WHERE email='ins_row@test.com'")
q("DELETE FROM users WHERE email='ins_preview@test.com'")
q("DELETE FROM users WHERE email='ins_bad@test.com'")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败:")
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
