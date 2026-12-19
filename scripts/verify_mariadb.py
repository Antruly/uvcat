#!/usr/bin/env python3
"""uvcat MariaDB 后端验收（libmariadb 动态加载，3307）"""
from verify_creds import cred as _vc
import json, sys, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
CONN, PASS, FAIL = None, [], []

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.loads(r.read().decode('utf-8'))

def get(path):
    with urllib.request.urlopen(API + path, timeout=60) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def q(sql, params=None):
    p = {"connection_id": CONN, "sql": sql}
    if params is not None: p["params"] = params
    return post("/api/query", p)

print("=" * 66)
print("MariaDB 后端验收")
print("=" * 66)

r = get("/api/backends")
avail = next((b["available"] for b in r["backends"] if b["kind"]=="mariadb"), False)
if not avail:
    print("SKIP MariaDB 后端未编译")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
try:
    r = post("/api/connect", {"kind":"mariadb","host":"127.0.0.1","port":3307,
                              "user":"dev","password":_vc("UVCAT_MYSQL_PASSWORD"),"database":"uvcat_maria"})
except Exception as e:
    r = {"ok": False, "error": str(e)}
if not r.get("ok"):
    print("  [SKIP] 连接 MariaDB(3307) 不可用: " + str(r.get("error", ""))[:160])
    print("SKIP MariaDB 容器未启动")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
check("D1 后端可用", True)
check("D2 连接", True, r.get("connection_id"))
CONN = r.get("connection_id")

r = q("SELECT VERSION()")
check("D3 服务端版本", r["ok"] and "MariaDB" in r["rows"][0][0], r["rows"][0][0][:40])

r = q("SELECT id,name,age FROM users ORDER BY id")
check("D4 查询", r["ok"] and len(r["rows"]) == 2)
check("D4 中文", r["rows"][0][1] == "张三", r["rows"][0][1])

q("UPDATE users SET age = 28 WHERE id = 1")
q("UPDATE users SET age = 35 WHERE id = 2")
r = q("SELECT name FROM users WHERE age > ? ORDER BY id", ["30"])
check("D5 参数化", r["ok"] and len(r["rows"]) == 1 and r["rows"][0][0] == "李四",
      str(r.get("rows")))

r = q("UPDATE users SET age = age + 1 WHERE id = 1")
check("D6 DML", r["ok"] and r["affected_rows"] == 1)

# 恢复固定测试数据，保证后续断言稳定
q("UPDATE users SET age = 28 WHERE id = 1")
q("UPDATE users SET age = 35 WHERE id = 2")

# 元数据
r = get(f"/api/meta/tables?connection_id={CONN}&schema=uvcat_maria")
tbl = {t["name"]: t for t in r.get("tables", [])}
check("D7 表列表", r["ok"] and "users" in tbl, str(sorted(tbl)))
check("D7 视图识别", tbl.get("v1",{}).get("type") == "VIEW")
check("D7 引擎", tbl.get("users",{}).get("engine") == "InnoDB")

r = get(f"/api/meta/columns?connection_id={CONN}&schema=uvcat_maria&table=users")
cols = {c["name"]: c for c in r.get("columns", [])}
check("D8 列信息", len(cols) == 5, f"{len(cols)} 列")
check("D8 主键", cols["id"]["key"] == "PRI")
check("D8 唯一键", cols["email"]["key"] == "UNI")

r = get(f"/api/meta/indexes?connection_id={CONN}&schema=uvcat_maria&table=users")
check("D9 索引", r["ok"] and any(i["name"]=="PRIMARY" for i in r["indexes"]))

r = get(f"/api/meta/foreign_keys?connection_id={CONN}&schema=uvcat_maria&table=orders")
fks = r.get("foreign_keys", [])
check("D10 外键", r["ok"] and len(fks) == 1, str(len(fks)))
check("D10 级联", fks[0]["on_delete"] == "CASCADE", fks[0]["on_delete"])

r = get(f"/api/meta/routines?connection_id={CONN}&schema=uvcat_maria")
routines = {x["name"]: x["type"] for x in r.get("routines", [])}
check("D11 存储过程", routines.get("sp_hello") == "PROCEDURE", str(routines))
check("D11 函数", routines.get("fn_double") == "FUNCTION")

r = get(f"/api/meta/triggers?connection_id={CONN}&schema=uvcat_maria")
check("D12 触发器", r["ok"] and any(t["name"]=="trg_bi" for t in r["triggers"]))

r = get(f"/api/meta/ddl?connection_id={CONN}&schema=uvcat_maria&table=users")
check("D13 DDL", r["ok"] and "CREATE TABLE" in r["ddl"])

r = get(f"/api/edit/locator?connection_id={CONN}&schema=uvcat_maria&table=users")
check("D14 主键推断", r["ok"] and r["keys"] == ["id"], str(r.get("keys")))

import random
new_age = str(random.randint(40, 90))
r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": "uvcat_maria", "table": "users",
    "column": "age", "value": new_age, "key_columns": ["id"], "key_values": ["2"]})
check("D15 单元格编辑", r["ok"] and r["affected"] == 1, r.get("sql","")[:50])

q("DELETE FROM users WHERE email='ins_row@test.com'")
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "uvcat_maria", "table": "users",
    "values": {"name": "插入行", "email": "ins_row@test.com", "age": 33}})
check("D16 插入行", r["ok"] and r.get("affected_rows") == 1,
      r.get("error","")[:60])
check("D16 返回自增 id", r.get("insert_id") not in (None, "0"),
      f"insert_id={r.get('insert_id')!r}")
r2 = q("SELECT name,email,age FROM users WHERE email=?", ["ins_row@test.com"])
check("D16 查回中文", r2["ok"] and r2["rows"] and r2["rows"][0][0] == "插入行"
      and r2["rows"][0][2] == "33", str(r2.get("rows")))
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "uvcat_maria", "table": "users",
    "values": {"no_such_col": "x"}})
check("D16 不存在的列 → 拒绝", not r["ok"] and "no_such_col" in r.get("error",""),
      r.get("error","")[:60])
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "uvcat_maria", "table": "users",
    "values": {}})
check("D16 空 values → 拒绝", not r["ok"] and r.get("error",""),
      r.get("error","")[:60])
q("DELETE FROM users WHERE email='ins_row@test.com'")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
