#!/usr/bin/env python3
"""数据库 / Schema 级对象操作验收

POST /api/object/op kind=database op=drop：
  MySQL/MariaDB DROP DATABASE [IF EXISTS]；PostgreSQL DROP SCHEMA [IF EXISTS] [CASCADE]；
  SQL Server DROP DATABASE；SQLite/Oracle 不支持；rename database 明确拒绝。
配合 /api/create/database 创建后删除并验证 metadata schemas 列表。
"""
from verify_creds import cred as _vc
import ast
import json
import pathlib
import re
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
ROOT_MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root",
              "password": _vc("UVDB_MYSQL_ROOT_PASS"),
              "database": "mysql"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_dbops_test.db"}
PASS, FAIL = [], []
SECRETS = [ROOT_MYSQL["password"], PG["password"]]
DB = "uvcat_drop_test"
SCHEMA = "uv_schema_drop_test"


def mask(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def post(path, payload, timeout=60):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return st, raw, body


def get(path):
    try:
        with urllib.request.urlopen(API + path, timeout=30) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        return st, raw, json.loads(raw)
    except Exception:
        return st, raw, {"ok": False}


def schemas(cid):
    r = get(f"/api/meta/schemas?connection_id={cid}")[2]
    return [s.get("name") for s in r.get("schemas", [])]


print("=" * 66)
print("数据库 / Schema 级对象操作验收")
print("=" * 66)

st, raw, mc = post("/api/connect", ROOT_MYSQL)
if not check("D0 连接 MySQL(root)", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
# 清理旧库
post("/api/object/op", {"connection_id": cid, "op": "drop",
                        "kind": "database", "name": DB})
r = post("/api/create/database", {"connection_id": cid, "name": DB,
                                  "charset": "utf8mb4"})[2]
check("D1 /api/create/database 创建成功", r.get("ok") is True, str(r)[:200])
check("D1 metadata schemas 含新库", DB in schemas(cid), str(schemas(cid))[:220])

st, raw, r = post("/api/object/op", {"connection_id": cid, "op": "drop",
                                     "kind": "database", "name": DB})
check("D1 object/op drop database ok 且 SQL 为 DROP DATABASE",
      r.get("ok") is True and "DROP DATABASE" in r.get("sql", "") and
      f"`{DB}`" in r.get("sql", ""), raw[:240])
check("D1 删除后 metadata schemas 不再包含",
      DB not in schemas(cid), str(schemas(cid))[:220])
st, raw, r = post("/api/object/op", {"connection_id": cid, "op": "drop",
                                     "kind": "database",
                                     "name": "uvcat_no_such_db_xyz"})
check("D2 删除不存在库（IF EXISTS）→ ok true",
      r.get("ok") is True, raw[:200])
st, raw, r = post("/api/object/op", {"connection_id": cid, "op": "rename",
                                     "kind": "database", "name": "a",
                                     "new_name": "b"})
check("D2 重命名数据库 → ok:false 明确拒绝",
      r.get("ok") is False and "不支持" in r.get("error", ""), raw[:200])
st, raw, r = post("/api/object/op", {"connection_id": cid, "op": "drop",
                                     "kind": "database", "name": ""})
check("D2 空数据库名 → ok:false 报错",
      r.get("ok") is False and "不能为空" in r.get("error", ""), raw[:180])
post("/api/disconnect", {"connection_id": cid})

# PostgreSQL schema
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    post("/api/query", {"connection_id": pcid,
                        "sql": f"DROP SCHEMA IF EXISTS {SCHEMA} CASCADE"})
    r = post("/api/query", {"connection_id": pcid,
                            "sql": f"CREATE SCHEMA {SCHEMA}"})[2]
    check("P1 创建 PG schema 成功", r.get("ok") is True, str(r)[:160])
    st, raw, r = post("/api/object/op", {"connection_id": pcid, "op": "drop",
                                         "kind": "database", "name": SCHEMA,
                                         "cascade": True})
    check("P1 PG drop schema ok（DROP SCHEMA ... CASCADE）",
          r.get("ok") is True and "DROP SCHEMA" in r.get("sql", "") and
          "CASCADE" in r.get("sql", ""), raw[:240])
    got = post("/api/query", {"connection_id": pcid,
                              "sql": f"SELECT COUNT(*) FROM information_schema.schemata "
                                     f"WHERE schema_name='{SCHEMA}'"})[2]
    check("P1 PG schema 已删除", got.get("rows") == [["0"]], str(got)[:160])
    post("/api/disconnect", {"connection_id": pcid})

# SQLite unsupported
sc = post("/api/connect", SQLITE)[2]
if check("S0 连接 SQLite", sc.get("ok") is True, str(sc)[:120]):
    st, raw, r = post("/api/object/op", {"connection_id": sc["connection_id"],
                                         "op": "drop", "kind": "database",
                                         "name": "main"})
    check("S1 SQLite drop database → ok:false 不支持",
          r.get("ok") is False and "不支持" in r.get("error", ""), raw[:200])
    post("/api/disconnect", {"connection_id": sc["connection_id"]})
try:
    import os
    os.unlink("/tmp/uvcat_dbops_test.db")
except FileNotFoundError:
    pass

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("\n失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 66)
sys.exit(1 if FAIL else 0)
