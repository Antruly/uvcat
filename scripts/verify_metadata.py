#!/usr/bin/env python3
"""uvcat 元数据 API 验收（B 类：对象树）"""
from verify_creds import cred as _vc
import json, sys, urllib.request, urllib.parse

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
CONN = None
PASS, FAIL = [], []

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

print("=" * 66)
print("uvcat 元数据 API 验收")
print("=" * 66)

r = post("/api/connect", {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                          "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
                          "database": "uvcat_test"})
CONN = r.get("connection_id")
check("连接", r.get("ok") is True, CONN)

q = f"?connection_id={CONN}&schema=uvcat_test"

print("\n[B] 元数据")
r = get("/api/meta/schemas" + f"?connection_id={CONN}")
names = [s["name"] for s in r.get("schemas", [])]
check("B1 库列表", r["ok"] and "uvcat_test" in names, f"{len(names)} 个库")
check("B2 库字符集", any(s["charset"] == "utf8mb4" for s in r["schemas"]))

r = get("/api/meta/tables" + q)
tables = {t["name"]: t for t in r.get("tables", [])}
check("B3 表列表", r["ok"] and "users" in tables, f"{len(tables)} 个对象")
check("B4 表类型区分", tables["users"]["type"] == "BASE TABLE" and
                       tables["v_active_users"]["type"] == "VIEW")
check("B4 引擎", tables["users"]["engine"] == "InnoDB")
check("B4 注释（中文）", tables["users"]["comment"] == "用户表",
      repr(tables["users"]["comment"]))

r = get("/api/meta/columns" + q + "&table=users")
cols = {c["name"]: c for c in r.get("columns", [])}
check("B5 列数量", len(cols) == 10, f"{len(cols)} 列")
check("B5 主键", cols["id"]["key"] == "PRI" and "auto_increment" in cols["id"]["extra"])
check("B5 唯一键", cols["email"]["key"] == "UNI")
check("B5 可空性", cols["email"]["nullable"] == "YES" and cols["name"]["nullable"] == "NO")
check("B5 类型含长度", cols["name"]["column_type"] == "varchar(64)")
check("B5 精度类型", cols["balance"]["column_type"] == "decimal(12,2)")
check("B5 on update", "on update" in cols["updated_at"]["extra"])

r = get("/api/meta/indexes" + q + "&table=users")
idxs = r.get("indexes", [])
by_name = {}
for i in idxs:
    by_name.setdefault(i["name"], []).append(i)
check("B6 索引", "PRIMARY" in by_name and "uk_email" in by_name,
      f"{len(by_name)} 个索引")
check("B6 唯一性", by_name["PRIMARY"][0]["unique"] and not by_name["idx_age"][0]["unique"])
check("B6 联合索引顺序", len(by_name["idx_name_age"]) == 2 and
                          [x["seq"] for x in by_name["idx_name_age"]] == [1, 2])

r = get("/api/meta/foreign_keys" + q + "&table=orders")
fks = r.get("foreign_keys", [])
check("B7 外键", r["ok"] and len(fks) == 1, f"{len(fks)} 个")
check("B7 级联规则", fks[0]["on_delete"] == "CASCADE")

r = get("/api/meta/views" + q)
check("B9 视图列表", r["ok"] and any(v["name"] == "v_active_users" for v in r["views"]))

r = get("/api/meta/ddl" + q + "&table=users")
check("B11 CREATE TABLE", r["ok"] and "CREATE TABLE" in r["ddl"])

r = get("/api/meta/triggers" + q)
check("B8 触发器（当前为空）", r["ok"] and r["triggers"] == [])

# 注入防护
inj = urllib.parse.quote("x' OR '1'='1")
r = get(f"/api/meta/tables?connection_id={CONN}&schema={inj}")
check("安全：库名注入", r["ok"] and len(r.get("tables", [])) == 0,
      "注入字符串被当作字面量")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("\n失败:")
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
