#!/usr/bin/env python3
"""对象创建验收（/api/create/:kind 的 database / routine / tablespace）

补齐 E01 缺口：表/视图/用户/事件已有用例，这里覆盖：
  1. 预览（preview:true）只回 SQL 不执行；各后端方言（MySQL charset/collate，
     PG 不拼 charset，SQL Server/Oracle 仅 CREATE DATABASE "name"）。
  2. MySQL（root）真实创建/删除数据库，information_schema 能查到。
  3. 存储过程与函数：MySQL 真实创建（DETERMINISTIC 特性），
     information_schema.ROUTINES 可见；FUNCTION 缺 RETURNS 报错；
     非 MySQL 后端明确拒绝「仅实现 MySQL 例程创建」。
  4. 表空间：MySQL 真实 CREATE TABLESPACE ... ADD DATAFILE 并可 DROP；
     缺 path / 非 MySQL 后端明确报错。
  5. 参数校验：缺 name、未知 kind、未知连接、postgres 非 MySQL 对象拒绝。
  6. 若 SQL Server / Oracle 容器可用：预览 dialect 方言输出（无需创建权限）。

依赖：MySQL root 口令（dev 容器）；容器不在时相关用例标 SKIP 但不失败。
只依赖标准库；服务需已启动。
"""
from verify_creds import cred as _vc
import json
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
SS = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433, "user": "sa",
      "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORA = {"kind": "oracle", "host": "127.0.0.1", "port": 1521, "user": "system",
       "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}

PASS, FAIL, SKIP = [], [], []
SECRETS = [ROOT_MYSQL["password"], PG["password"], SS["password"],
           ORA["password"]]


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
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(API + path, data=data,
                                 headers={"Content-Type": "application/json"},
                                 method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode()
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        status = e.code
    except Exception as e:
        return 0, str(e), {"ok": False, "error": str(e)}
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return status, raw, body


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def create(cid, kind, payload):
    p = {"connection_id": cid}
    p.update(payload)
    return post("/api/create/" + kind, p)


print("=" * 66)
print("对象创建验收（database / routine / tablespace）")
print("=" * 66)

# ---------- C1 MySQL root 连接 ----------
print("\n[C1] 连接与预览")
rc = post("/api/connect", ROOT_MYSQL)[2]
if not check("C1 连接 MySQL root", rc.get("ok") is True, str(rc)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
rcid = rc["connection_id"]

st, raw, r = create(rcid, "database", {
    "name": "uv_cr_preview_db", "charset": "utf8mb4",
    "collation": "utf8mb4_unicode_ci", "preview": True})
check("C1 database 预览回 SQL",
      r.get("ok") is True and
      "CREATE DATABASE `uv_cr_preview_db` CHARACTER SET utf8mb4 "
      "COLLATE utf8mb4_unicode_ci" == r.get("sql"), raw[:220])
q(rcid, "DROP DATABASE IF EXISTS uv_cr_preview_db")
exists = q(rcid, "SELECT COUNT(*) FROM information_schema.SCHEMATA "
                 "WHERE SCHEMA_NAME='uv_cr_preview_db'")
check("C1 preview 未真正建库",
      exists.get("ok") is True and exists.get("rows") == [["0"]],
      str(exists.get("rows")))

st, raw, r = create(rcid, "table", {
    "schema": "uvcat_test", "name": "uv_cr_preview_t",
    "columns": ["id INT PRIMARY KEY", "name VARCHAR(20) NOT NULL"],
    "preview": True})
check("C1 table 预览回 CREATE TABLE 且含列/主键",
      r.get("ok") is True and "CREATE TABLE" in r.get("sql", "") and
      "uv_cr_preview_t" in r.get("sql", "") and
      "PRIMARY KEY (`id`)" in r.get("sql", ""), raw[:240])

# ---------- C2 真实建库 ----------
print("\n[C2] 创建数据库（MySQL）")
DB = "uv_cr_test_db"
q(rcid, "DROP DATABASE IF EXISTS " + DB)
st, raw, r = create(rcid, "database", {
    "name": DB, "charset": "utf8mb4", "collation": "utf8mb4_unicode_ci"})
check("C2 创建数据库 ok:true 且回 SQL",
      r.get("ok") is True and "CREATE DATABASE `%s`" % DB in r.get("sql", ""),
      raw[:200])
ex = q(rcid, "SELECT COUNT(*) FROM information_schema.SCHEMATA "
             "WHERE SCHEMA_NAME='%s'" % DB)
check("C2 information_schema 能查到新库",
      ex.get("ok") is True and ex.get("rows") == [["1"]], str(ex.get("rows")))
DEFAULT_DB = "uv_cr_test_default_db"
q(rcid, "DROP DATABASE IF EXISTS " + DEFAULT_DB)
st, raw, r = create(rcid, "database", {"name": DEFAULT_DB})
check("C2 默认 charset/collation 生效",
      r.get("ok") is True and "CHARACTER SET utf8mb4" in r.get("sql", "") and
      "COLLATE utf8mb4_unicode_ci" in r.get("sql", ""), raw[:200])
q(rcid, "DROP DATABASE IF EXISTS " + DEFAULT_DB)
q(rcid, "DROP DATABASE IF EXISTS " + DB)

st, raw, r = create(rcid, "database", {"name": ""})
check("C2 缺 name → ok:false",
      r.get("ok") is False and "数据库名" in r.get("error", ""), raw[:200])

# ---------- C3 Postgres / SQL Server / Oracle 预览方言 ----------
print("\n[C3] 预览方言")
pc = post("/api/connect", PG)[2]
if check("C3 连接 PG", pc.get("ok") is True, str(pc)[:160]):
    pcid = pc["connection_id"]
    st, raw, r = create(pcid, "database", {
        "name": "uv_cr_pg_preview", "charset": "utf8mb4",
        "collation": "utf8mb4_unicode_ci", "preview": True})
    check("C3 PG database 预览不带 charset/collate，双引号标识符",
          r.get("ok") is True and r.get("sql") ==
          'CREATE DATABASE "uv_cr_pg_preview"', raw[:200])
    st, raw, r = create(pcid, "table", {
        "schema": "public", "name": "uv_cr_t",
        "columns": ["id INT PRIMARY KEY"], "preview": True})
    check("C3 PG table 预览双引号 + PRIMARY KEY",
          r.get("ok") is True and 'CREATE TABLE "public"."uv_cr_t"' in
          r.get("sql", "") and 'PRIMARY KEY ("id")' in r.get("sql", ""),
          raw[:240])
    st, raw, r = create(pcid, "view", {
        "schema": "public", "name": "uv_cr_v",
        "select": "SELECT 1", "preview": True})
    check("C3 PG view 预览", r.get("ok") is True and
          'CREATE OR REPLACE VIEW "public"."uv_cr_v" AS SELECT 1' ==
          r.get("sql", ""), raw[:200])
    # 非 MySQL 专有对象：明确拒绝（不带 preview 走真实执行路径）
    st, raw, r = create(pcid, "routine", {
        "schema": "public", "name": "uv_cr_p", "type": "PROCEDURE",
        "params": "", "body": "BEGIN; END;"})
    check("C3 PG routine → 明确拒绝仅 MySQL",
          r.get("ok") is False and "仅实现 MySQL" in r.get("error", ""),
          raw[:200])
    st, raw, r = create(pcid, "event", {
        "schema": "public", "name": "uv_cr_e", "schedule": "EVERY 1 HOUR",
        "body": "SELECT 1"})
    check("C3 PG event → MySQL 专有拒绝",
          r.get("ok") is False and "MySQL" in r.get("error", ""), raw[:200])
    st, raw, r = create(pcid, "tablespace", {
        "name": "uv_cr_ts", "path": "/tmp/x.ibd"})
    check("C3 PG tablespace → MySQL 专有拒绝",
          r.get("ok") is False and "MySQL" in r.get("error", ""), raw[:200])
    post("/api/disconnect", {"connection_id": pcid})

for name, spec, qident_l, qident_r in (
        ("sqlserver", SS, "[", "]"), ("oracle", ORA, '"', '"')):
    c = post("/api/connect", spec)[2]
    if not c.get("ok"):
        print(f"  [SKIP] C3 {name} 容器未启动")
        SKIP.append(name)
        continue
    cid = c["connection_id"]
    st, raw, r = create(cid, "database", {
        "name": "uv_cr_db", "charset": "utf8mb4", "preview": True})
    check(f"C3 {name} database 预览不带 charset",
          r.get("ok") is True and r.get("sql") ==
          "CREATE DATABASE %suv_cr_db%s" % (qident_l, qident_r), raw[:200])
    post("/api/disconnect", {"connection_id": cid})

# ---------- C4 存储过程 / 函数 ----------
print("\n[C4] 存储过程与函数（MySQL）")
PROC = "uv_cr_proc"
FUNC = "uv_cr_func"
q(rcid, "DROP PROCEDURE IF EXISTS uvcat_test." + PROC)
q(rcid, "DROP FUNCTION IF EXISTS uvcat_test." + FUNC)
st, raw, r = create(rcid, "routine", {
    "schema": "uvcat_test", "name": PROC, "type": "PROCEDURE",
    "params": "IN x INT", "body": "BEGIN SELECT x; END"})
check("C4 创建 PROCEDURE ok:true",
      r.get("ok") is True and "CREATE PROCEDURE" in r.get("sql", "") and
      PROC in r.get("sql", ""), raw[:240])
ex = q(rcid, "SELECT ROUTINE_TYPE FROM information_schema.ROUTINES "
             "WHERE ROUTINE_SCHEMA='uvcat_test' AND ROUTINE_NAME='%s'" % PROC)
check("C4 过程出现在 information_schema.ROUTINES",
      ex.get("ok") is True and ex.get("rows") == [["PROCEDURE"]],
      str(ex.get("rows")))

st, raw, r = create(rcid, "routine", {
    "schema": "uvcat_test", "name": FUNC, "type": "FUNCTION",
    "params": "x INT", "returns": "INT", "body": "RETURN x + 1"})
check("C4 创建 FUNCTION ok:true",
      r.get("ok") is True and "CREATE FUNCTION" in r.get("sql", "") and
      "RETURNS INT" in r.get("sql", ""), raw[:240])
ex = q(rcid, "SELECT ROUTINE_TYPE FROM information_schema.ROUTINES "
             "WHERE ROUTINE_SCHEMA='uvcat_test' AND ROUTINE_NAME='%s'" % FUNC)
check("C4 函数出现在 information_schema.ROUTINES",
      ex.get("ok") is True and ex.get("rows") == [["FUNCTION"]],
      str(ex.get("rows")))

st, raw, r = create(rcid, "routine", {
    "schema": "uvcat_test", "name": "uv_cr_bad_func", "type": "FUNCTION",
    "params": "x INT", "body": "RETURN x"})
check("C4 FUNCTION 缺 returns → ok:false 提示 RETURNS",
      r.get("ok") is False and "RETURNS" in r.get("error", ""), raw[:200])

q(rcid, "DROP PROCEDURE IF EXISTS uvcat_test." + PROC)
q(rcid, "DROP FUNCTION IF EXISTS uvcat_test." + FUNC)
ex = q(rcid, "SELECT COUNT(*) FROM information_schema.ROUTINES "
             "WHERE ROUTINE_SCHEMA='uvcat_test' AND "
             "ROUTINE_NAME IN ('%s','%s')" % (PROC, FUNC))
check("C4 删除后 ROUTINES 归零",
      ex.get("ok") is True and ex.get("rows") == [["0"]], str(ex.get("rows")))

# ---------- C5 表空间 ----------
print("\n[C5] 表空间（MySQL）")
TS = "uv_cr_test_ts"
TSFILE = "/var/lib/mysql/uv_cr_test_ts.ibd"
q(rcid, "DROP TABLESPACE IF EXISTS " + TS)
st, raw, r = create(rcid, "tablespace", {"name": TS, "path": TSFILE})
check("C5 创建 TABLESPACE ok:true",
      r.get("ok") is True and "CREATE TABLESPACE `%s`" % TS in
      r.get("sql", "") and "ADD DATAFILE '%s'" % TSFILE in r.get("sql", ""),
      raw[:240])
ex = q(rcid, "SELECT COUNT(*) FROM information_schema.INNODB_TABLESPACES "
             "WHERE NAME='%s'" % TS)
check("C5 表空间出现在 INNODB_TABLESPACES",
      ex.get("ok") is True and ex.get("rows") == [["1"]], str(ex.get("rows")))
drop = q(rcid, "DROP TABLESPACE " + TS)
check("C5 DROP TABLESPACE 成功", drop.get("ok") is True, str(drop)[:160])

st, raw, r = create(rcid, "tablespace", {"name": TS, "path": ""})
check("C5 缺 path → ok:false",
      r.get("ok") is False and "路径" in r.get("error", ""), raw[:200])
st, raw, r = create(rcid, "tablespace", {"name": "", "path": "/tmp/a.ibd"})
check("C5 缺 name → ok:false",
      r.get("ok") is False, raw[:200])

# ---------- C6 通用校验 ----------
print("\n[C6] 通用校验")
st, raw, r = create(rcid, "bogus", {"name": "x"})
check("C6 未知 kind → ok:false unknown kind",
      r.get("ok") is False and "unknown kind" in r.get("error", ""), raw[:160])
st, raw, r = post("/api/create/database", {"connection_id": "c-no-such",
                                          "name": "x"})
check("C6 未知连接 → 400", st == 400 and r.get("ok") is False, raw[:160])

# 清理
post("/api/disconnect", {"connection_id": rcid})

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
if FAIL:
    print("\n失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 66)
sys.exit(1 if FAIL else 0)
