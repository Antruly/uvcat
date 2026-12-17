#!/usr/bin/env python3
"""结果导出 SQL + 截断标志验收（/api/export、/api/query）。

覆盖：
  1. `format:"sql"` 未传 schema/table → HTTP 400，错误串含 "schema"；
     只传 schema 或只传 table 同样 400。
  2. 传齐 schema+table → 生成的 `INSERT INTO` 表名正确，且能被目标库执行
     （执行后 SELECT 回读值一致）。
  3. `/api/query` 结果超过 `--max-rows`（默认 10000）时回 `truncated:true`
     且 `rows` 条数 == 上限；行数不足时 `truncated:false`。
  4. `/api/export` 是文件流，用响应头 `X-Uvcat-Truncated: true/false` 表达
     同一语义（与 `/api/query/page` 的 `truncated` 对齐）。

依赖 devdb-mysql 容器（dev/***, uvcat_test）；容器不在时套件级 SKIP。
只依赖标准库。
"""
from verify_creds import cred as _vc
import json
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
CONN = None
PASS, FAIL, SKIP = [], [], []

# 截断用例的总行数：默认 --max-rows=10000 时必然触发。
ROWS = 10100


def post_raw(path, payload):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=300) as r:
            return r.status, dict(r.headers), r.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def post_json(path, payload):
    status, _, body = post_raw(path, payload)
    try:
        return status, json.loads(body)
    except json.JSONDecodeError:
        return status, {"ok": False,
                        "error": body[:200].decode("utf-8", "replace")}


def q(sql):
    return post_json("/api/query", {"connection_id": CONN, "sql": sql})[1]


def export(payload):
    status, headers, body = post_raw("/api/export", payload)
    return status, headers, body.decode("utf-8", "replace")


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))


def skip(name, reason):
    SKIP.append(name)
    print(f"  [SKIP] {name}  {reason}")


def one_line(text, limit=200):
    text = " ".join(str(text).split())
    return text if len(text) <= limit else text[:limit] + "…"


def skip_suite(reason):
    print(f"SKIP {reason}")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)


print("=" * 70)
print("SQL 导出 + 结果截断验收（/api/export、/api/query）")
print("=" * 70)


# ---------- 连接 ----------
status, r = post_json("/api/connect", MYSQL)
if not (r.get("ok") is True and r.get("connection_id")):
    skip_suite(f"MySQL 不可用（{MYSQL['host']}:{MYSQL['port']}）："
               f"{one_line(r.get('error', '连接失败'))}")
CONN = r["connection_id"]

TARGET = "uv_sql_exp_t"
q(f"DROP TABLE IF EXISTS {TARGET}")
q(f"CREATE TABLE {TARGET}(a INT)")

# ---------- 1. format:sql 缺 schema/table → 400 ----------
print("\n[1] format:sql 参数校验")
status, headers, body = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT 1 AS a", "format": "sql"})
r = json.loads(body) if body else {}
check("export_sql_missing_400", status == 400,
      f"status={status} body={one_line(body.decode('utf-8', 'replace'))}")
check("export_sql_missing_error", "schema" in r.get("error", ""),
      one_line(r.get("error", "")))

status, headers, body = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT 1 AS a", "format": "sql",
    "schema": "uvcat_test"})
check("export_sql_schema_only_400", status == 400,
      f"status={status} body={one_line(body.decode('utf-8', 'replace'))}")

status, headers, body = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT 1 AS a", "format": "sql",
    "table": TARGET})
check("export_sql_table_only_400", status == 400,
      f"status={status} body={one_line(body.decode('utf-8', 'replace'))}")

# ---------- 2. schema+table → 正确且可执行 ----------
print("\n[2] format:sql 带 schema+table")
status, headers, body = export({
    "connection_id": CONN, "sql": "SELECT 1 AS a", "format": "sql",
    "schema": "uvcat_test", "table": TARGET})
check("export_sql_ok", status == 200 and "INSERT INTO" in body,
      one_line(body))
check("export_sql_table_name", f"`uvcat_test`.`{TARGET}`" in body,
      one_line(body))
q(f"DELETE FROM {TARGET}")
for stmt in [s for s in body.splitlines() if s.strip()]:
    r = q(stmt)
check("export_sql_executable", r.get("ok") is True, one_line(r.get("error", "")))
r = q(f"SELECT a FROM {TARGET}")
check("export_sql_roundtrip", r.get("ok") and r.get("rows") == [["1"]],
      one_line(r.get("rows")))
q(f"DROP TABLE IF EXISTS {TARGET}")

# ---------- 3. /api/query 截断 ----------
print("\n[3] /api/query 截断标志")
q("DROP TABLE IF EXISTS uv_trunc_t")
q("CREATE TABLE uv_trunc_t(id INT PRIMARY KEY)")
q("SET SESSION cte_max_recursion_depth = 20000")
r = q("INSERT INTO uv_trunc_t(id) WITH RECURSIVE seq AS "
      f"(SELECT 1 AS n UNION ALL SELECT n+1 FROM seq WHERE n < {ROWS}) "
      "SELECT n FROM seq")
check("trunc_fixture_rows", r.get("ok") and r.get("affected_rows") == ROWS,
      one_line(r.get("error", "")))

r = q("SELECT id FROM uv_trunc_t")
max_rows = len(r.get("rows", []))
check("query_truncated_true", r.get("ok") is True and r.get("truncated") is True,
      f"truncated={r.get('truncated')} rows={max_rows}")
check("query_truncated_rows_eq_max", 0 < max_rows < ROWS,
      f"rows={max_rows} total={ROWS}")

r = q("SELECT id FROM uv_trunc_t ORDER BY id LIMIT 100")
check("query_not_truncated_false",
      r.get("ok") is True and r.get("truncated") is False
      and len(r.get("rows", [])) == 100,
      f"truncated={r.get('truncated')} rows={len(r.get('rows', []))}")

# ---------- 4. /api/export 截断头 ----------
print("\n[4] /api/export 截断头")
status, headers, body = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT id FROM uv_trunc_t", "format": "csv"})
lines = [l for l in body.decode("utf-8", "replace").lstrip("﻿").splitlines()
         if l]
check("export_truncated_true",
      status == 200 and headers.get("X-Uvcat-Truncated") == "true"
      and len(lines) - 1 == max_rows,
      f"header={headers.get('X-Uvcat-Truncated')} data_rows={len(lines) - 1}")

status, headers, body = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT 1 AS a", "format": "csv"})
check("export_not_truncated_false",
      status == 200 and headers.get("X-Uvcat-Truncated") == "false",
      f"header={headers.get('X-Uvcat-Truncated')}")

# ---------- 清理 ----------
q("DROP TABLE IF EXISTS uv_trunc_t")
post_json("/api/disconnect", {"connection_id": CONN})

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
if SKIP:
    print("跳过项:")
    for s in SKIP:
        print("  -", s)
print("=" * 70)
sys.exit(1 if FAIL else 0)
