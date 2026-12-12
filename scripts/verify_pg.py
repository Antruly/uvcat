#!/usr/bin/env python3
"""uvcat PostgreSQL 后端验收"""
import json, sys, urllib.request, urllib.parse

API = "http://127.0.0.1:8730"
CONN, PASS, FAIL = None, [], []
PG = {"host":"127.0.0.1","port":5432,"user":"dev",
      "password":"jS99ax82k69OjzHK0N3xbN547GXhJYt","database":"uvcat_pg"}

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
    req = urllib.request.Request(API + path, data=json.dumps(payload).encode(),
                                 headers={"Content-Type":"application/json"}, method="POST")
    with _open(req, timeout=60) as r:
        return json.loads(r.read())

def get(path):
    with _open(API + path, timeout=60) as r:
        return json.loads(r.read())

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def q(sql, params=None):
    p = {"connection_id": CONN, "sql": sql}
    if params is not None: p["params"] = params
    return post("/api/query", p)

print("=" * 66)
print("PostgreSQL 后端验收")
print("=" * 66)

r = post("/api/backends", {}) if False else get("/api/backends")
pg_avail = next((b["available"] for b in r["backends"] if b["kind"]=="postgres"), False)
check("P1 后端可用", pg_avail)

r = post("/api/connect", dict(kind="postgres", **PG))
check("P2 连接", r.get("ok") is True, r.get("connection_id"))
CONN = r.get("connection_id")

r = q("SELECT id,name,age FROM users ORDER BY id")
check("P3 SELECT", r["ok"] and len(r["rows"]) == 3, f"{len(r.get('rows',[]))} 行")
check("P3 中文", r["rows"][0][1] == "张三", r["rows"][0][1])

r = q("SELECT email FROM users WHERE id=3")
check("P4 NULL 保留", r["rows"][0][0] == "\\N", r["rows"][0][0])

r = q("SELECT $1::int + $2::int AS s", ["3","4"])
check("P5 参数化（$1 占位）", r["ok"] and r["rows"][0][0] == "7", str(r.get("rows")))

r = q("UPDATE users SET age = age + 1 WHERE id = 1")
check("P6 DML 影响行数", r["ok"] and r["affected_rows"] == 1, f"{r.get('affected_rows')}")

r = q("SELECT * FROM no_such_table")
check("P7 错误处理", not r["ok"] and "error" in r)

# 元数据
r = get(f"/api/meta/schemas?connection_id={CONN}")
check("P8 库列表", r["ok"] and any(s["name"]=="public" for s in r["schemas"]))

r = get(f"/api/meta/tables?connection_id={CONN}&schema=public")
tbl = {t["name"]: t for t in r.get("tables", [])}
check("P9 表列表", r["ok"] and "users" in tbl, str(sorted(tbl)))
check("P9 视图识别", tbl.get("v_active",{}).get("type") == "VIEW")

r = get(f"/api/meta/columns?connection_id={CONN}&schema=public&table=users")
cols = {c["name"]: c for c in r.get("columns", [])}
check("P10 列信息", len(cols) == 11, f"{len(cols)} 列")
check("P10 主键", cols["id"]["key"] == "PRI")
check("P10 唯一键", cols["email"]["key"] == "UNI")
check("P10 复杂类型", cols["tags"]["column_type"] == "text[]" and
                       cols["meta"]["column_type"] == "jsonb" and
                       cols["data"]["column_type"] == "bytea")

r = get(f"/api/meta/indexes?connection_id={CONN}&schema=public&table=users")
idxs = {i["name"] for i in r.get("indexes", [])}
check("P11 索引", "users_pkey" in idxs and "idx_users_age" in idxs, str(sorted(idxs)))

r = get(f"/api/meta/foreign_keys?connection_id={CONN}&schema=public&table=orders")
fks = r.get("foreign_keys", [])
check("P12 外键", r["ok"] and len(fks) == 1)
check("P12 级联", fks[0]["on_delete"] == "CASCADE", fks[0]["on_delete"])

r = get(f"/api/meta/views?connection_id={CONN}&schema=public")
check("P13 视图", r["ok"] and any(v["name"]=="v_active" for v in r["views"]))

r = get(f"/api/meta/ddl?connection_id={CONN}&schema=public&table=users")
check("P14 DDL", r["ok"] and "CREATE TABLE" in r["ddl"])

r = get(f"/api/meta/routines?connection_id={CONN}&schema=public")
check("P15 函数列表", r["ok"])

# 数据编辑
r = get(f"/api/edit/locator?connection_id={CONN}&schema=public&table=users")
check("P16 主键推断", r["ok"] and r["keys"] == ["id"], str(r.get("keys")))

r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": "public", "table": "users",
    "column": "age", "value": "99",
    "key_columns": ["id"], "key_values": ["2"]})
check("P17 更新单元格", r["ok"] and r["affected"] == 1, r.get("sql","")[:60])

# ---------- 插入行 ----------
q("DELETE FROM users WHERE email='ins_row@test.com'")
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "public", "table": "users",
    "values": {"name": "插入行", "email": "ins_row@test.com",
               "age": 33, "bio": None}})
check("P18 插入行", r["ok"] and r.get("affected_rows") == 1,
      str(r.get("error", ""))[:80])
check("P18 返回自增 id", r.get("insert_id") not in (None, "", "0"),
      f"insert_id={r.get('insert_id')!r}")
check("P18 SQL 参数化", "$" in r.get("sql", "") and "插入行" not in r.get("sql", ""),
      r.get("sql", ""))

r2 = q("SELECT id,name,email,age,bio FROM users WHERE email=$1",
       ["ins_row@test.com"])
check("P18 查回中文与 NULL", r2["ok"] and r2["rows"] and
      r2["rows"][0][1] == "插入行" and r2["rows"][0][3] == "33" and
      r2["rows"][0][4] == "\\N", str(r2.get("rows")))
if r["ok"] and r.get("insert_id") and r2["rows"]:
    check("P18 insert_id 与落库一致", r["insert_id"] == r2["rows"][0][0],
          f"{r['insert_id']} vs {r2['rows'][0][0]}")

# 显式给自增列时不能回一个陈旧 id
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "public", "table": "users",
    "values": {"id": 900001, "name": "显式主键", "email": "ins_explicit@test.com"}})
check("P18 显式主键插入", r["ok"] and r.get("insert_id") is None,
      f"insert_id={r.get('insert_id')!r}")

r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "public", "table": "users",
    "values": {"no_such_col": "x"}})
check("P18 不存在的列 → 拒绝", not r["ok"] and "no_such_col" in r.get("error", ""),
      r.get("error", "")[:80])

r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "public", "table": "users",
    "values": {}})
check("P18 空 values → 拒绝", not r["ok"] and r.get("error", ""),
      r.get("error", "")[:80])

r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "public", "table": "users",
    "values": {"name": "类型错", "email": "ins_bad@test.com", "age": "abc"}})
check("P18 类型错 → 驱动原文", not r["ok"] and r.get("error", ""),
      r.get("error", "")[:80])

q("DELETE FROM users WHERE email IN ('ins_row@test.com','ins_explicit@test.com',"
  "'ins_bad@test.com')")
q("DELETE FROM users WHERE id=900001")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败:")
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
