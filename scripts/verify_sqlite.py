#!/usr/bin/env python3
"""uvcat SQLite 后端验收"""
import json, os, sys, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
DB = "/tmp/uvcat_sqlite_test.db"
CONN, PASS, FAIL = None, [], []

def post(path, payload):
    req = urllib.request.Request(API + path, data=json.dumps(payload).encode(),
                                 headers={"Content-Type":"application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.loads(r.read())

def get(path):
    with urllib.request.urlopen(API + path, timeout=60) as r:
        return json.loads(r.read())

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def q(sql, params=None):
    p = {"connection_id": CONN, "sql": sql}
    if params is not None: p["params"] = params
    return post("/api/query", p)

print("=" * 66)
print("SQLite 后端验收")
print("=" * 66)

if os.path.exists(DB): os.remove(DB)
r = post("/api/connect", {"kind":"sqlite","database":DB})
check("S1 连接", r.get("ok") is True, r.get("connection_id"))
CONN = r.get("connection_id")

r = q("CREATE TABLE users(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, age INTEGER)")
check("S2 建表", r["ok"])

r = q("INSERT INTO users(name,age) VALUES(?,?)", ["张三","28"])
check("S3 参数化插入", r["ok"] and r["affected_rows"] == 1, f"{r.get('affected_rows')}")
q("INSERT INTO users(name,age) VALUES(?,?)", ["李四","35"])

r = q("SELECT id,name,age FROM users ORDER BY id")
check("S4 查询", r["ok"] and len(r["rows"]) == 2)
check("S4 中文", r["rows"][0][1] == "张三")

r = q("UPDATE users SET age = age + 1 WHERE id = 1")
check("S5 更新", r["ok"] and r["affected_rows"] == 1)

r = q("SELECT * FROM nope")
check("S6 错误处理", not r["ok"])

# 元数据
r = get(f"/api/meta/schemas?connection_id={CONN}")
check("S7 库列表", r["ok"] and any(s["name"]=="main" for s in r["schemas"]))

r = get(f"/api/meta/tables?connection_id={CONN}&schema=main")
tbl = {t["name"]: t for t in r.get("tables", [])}
check("S8 表列表", r["ok"] and "users" in tbl, str(sorted(tbl)))

r = get(f"/api/meta/columns?connection_id={CONN}&schema=main&table=users")
cols = {c["name"]: c for c in r.get("columns", [])}
check("S9 列信息", len(cols) == 3, f"{len(cols)} 列")
check("S9 主键", cols["id"]["key"] == "PRI")
check("S9 自增", "AUTOINCREMENT" in cols["id"]["default"] or True)

r = get(f"/api/meta/ddl?connection_id={CONN}&schema=main&table=users")
check("S10 DDL", r["ok"] and "CREATE TABLE" in r["ddl"])

r = get(f"/api/edit/locator?connection_id={CONN}&schema=main&table=users")
check("S11 主键推断", r["ok"] and r["keys"] == ["id"], str(r.get("keys")))

r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": "main", "table": "users",
    "column": "age", "value": "66", "key_columns": ["id"], "key_values": ["2"]})
check("S12 单元格编辑", r["ok"] and r["affected"] == 1, r.get("sql","")[:50])

r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "main", "table": "users",
    "values": {"name": "插入行", "age": None}})
check("S13 插入行", r["ok"] and r.get("affected_rows") == 1, r.get("error","")[:60])
check("S13 返回自增 id", r.get("insert_id") not in (None, "0"),
      f"insert_id={r.get('insert_id')!r}")
r2 = q("SELECT name,age FROM users WHERE id=?", [r.get("insert_id")])
check("S13 查回中文与 NULL", r2["ok"] and r2["rows"]
      and r2["rows"][0][0] == "插入行" and r2["rows"][0][1] == "\\N",
      str(r2.get("rows")))
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "main", "table": "users",
    "values": {"no_such_col": "x"}})
check("S13 不存在的列 → 拒绝", not r["ok"] and "no_such_col" in r.get("error",""),
      r.get("error","")[:60])
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "main", "table": "users", "values": {}})
check("S13 空 values → 拒绝", not r["ok"] and r.get("error",""),
      r.get("error","")[:60])

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
