#!/usr/bin/env python3
"""SQL Server 后端验收（连接 / 元数据 / 查询 / 编辑 / 导出 / 建对象 / .bak 备份还原）

依赖 uvcat-mssql 容器（mcr.microsoft.com/mssql/server:2022-latest）在
127.0.0.1:1433 上运行，且 sa / *** 可登录。
"""
from verify_creds import cred as _vc
import json, subprocess, sys, urllib.error, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SA = _vc("UVCAT_MSSQL_PASSWORD")
CONTAINER = "uvcat-mssql"
DB = "uvcat_sqlsrv"
DB_RESTORED = "uvcat_sqlsrv_restored"
BAK = "/var/opt/mssql/backup/uvcat_sqlsrv.bak"
PASS, FAIL = [], []


def post_raw(path, payload):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    with urllib.request.urlopen(req, timeout=300) as r:
        return r.read().decode("utf-8"), dict(r.headers)


def post(path, payload):
    body, _ = post_raw(path, payload)
    return json.loads(body)


def get(path):
    with urllib.request.urlopen(API + path, timeout=120) as r:
        return json.loads(r.read().decode("utf-8"))


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    if cond:
        print(f"  {name}=ok" + (f"  {detail}" if detail else ""))
    else:
        print(f"  FAIL {name} {detail}")


def one_line(text, limit=240):
    text = " ".join(str(text).split())
    return text if len(text) <= limit else text[:limit] + "…"


def skip(reason):
    """能力不足（容器不在 / 连不上）：打印 SKIP，退出码 0，不计入 PASS。"""
    print(f"SKIP {reason}")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)


def probe_container():
    """容器不存在或未运行时返回 SKIP 原因（含探测命令与原始报错）。"""
    cmd = ["docker", "inspect", "-f", "{{.State.Running}}", CONTAINER]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired) as e:
        return (f"容器 {CONTAINER} 不在（无法探测）；探测：{' '.join(cmd)}；"
                f"报错：{one_line(e)}")
    if r.returncode == 0 and r.stdout.strip() == "true":
        return None
    raw = one_line((r.stderr or r.stdout).strip() or "状态不是 Running")
    if "No such object" in raw or "No such container" in raw:
        return f"容器 {CONTAINER} 不在；探测：{' '.join(cmd)}；报错：{raw}"
    return (f"容器 {CONTAINER} 不在（未运行）；探测：{' '.join(cmd)}；"
            f"报错：{raw}")


def probe_sqlcmd():
    """容器在跑不代表服务可登录：用 sqlcmd 真连一次。"""
    r = sqlcmd("SELECT 1")
    if r.returncode == 0:
        return None
    raw = one_line((r.stderr or r.stdout).strip() or f"退出码 {r.returncode}")
    return (f"SQL Server 连不上（容器 {CONTAINER} 在跑，登录失败）；"
            f"探测：docker exec {CONTAINER} sqlcmd -S localhost -U sa -Q 'SELECT 1'；"
            f"报错：{raw}")


def try_post(path, payload):
    """POST 并返回解析后的 JSON；HTTP 错误也取 JSON 里的 error。"""
    try:
        return json.loads(post_raw(path, payload)[0])
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return json.loads(raw)
        except json.JSONDecodeError:
            return {"ok": False, "error": f"HTTP {e.code}: {raw}"}


def sqlcmd(q, db="master"):
    return subprocess.run(
        ["docker", "exec", CONTAINER, "/opt/mssql-tools18/bin/sqlcmd",
         "-S", "localhost", "-U", "sa", "-P", SA, "-C", "-d", db, "-Q", q],
        capture_output=True, text=True)


def docker_exec(*args):
    return subprocess.run(["docker", "exec", CONTAINER, *args],
                          capture_output=True, text=True)


print("=" * 70)
print("SQL Server 后端验收")
print("=" * 70)

# ---------- 能力探测：容器 / 数据库 / 后端 ----------
# 本机没起 SQL Server 时这不是代码坏了：打 SKIP、退出码 0，不计入 PASS。
reason = probe_container() or probe_sqlcmd()
if reason:
    skip(reason)

r = get("/api/backends")
avail = next((b["available"] for b in r["backends"] if b["kind"] == "sqlserver"),
             False)
check("backend_available", avail)
if not avail:
    skip("构建里 sqlserver 后端不可用（GET /api/backends）")

# ---------- 测试库与表 ----------
sqlcmd(f"IF DB_ID('{DB}') IS NULL CREATE DATABASE {DB}")
sqlcmd(f"IF DB_ID('{DB_RESTORED}') IS NOT NULL DROP DATABASE {DB_RESTORED}")
sqlcmd("IF OBJECT_ID('dbo.v_users') IS NOT NULL DROP VIEW dbo.v_users", DB)
sqlcmd("IF OBJECT_ID('dbo.nopk') IS NOT NULL DROP TABLE dbo.nopk", DB)
sqlcmd("IF OBJECT_ID('dbo.users') IS NOT NULL DROP TABLE dbo.users", DB)
sqlcmd("""CREATE TABLE users (
  id INT IDENTITY(1,1) PRIMARY KEY,
  name NVARCHAR(64) NOT NULL,
  email NVARCHAR(128) NULL,
  age INT NULL,
  balance DECIMAL(12,2) DEFAULT 0
)""", DB)
sqlcmd("CREATE INDEX idx_age ON users(age)", DB)
sqlcmd("""INSERT INTO users (name,email,age,balance)
VALUES (N'张三',N'z@e.com',28,1500.50),(N'李四',N'l@e.com',35,220.00)""", DB)
sqlcmd("CREATE TABLE nopk (a INT, b NVARCHAR(20))", DB)
sqlcmd("INSERT INTO nopk(a,b) VALUES (1,N'x'),(2,N'y')", DB)

# ---------- 连接 / ping ----------
r = try_post("/api/connect", {"kind": "sqlserver", "host": "127.0.0.1",
                              "port": 1433, "user": "sa", "password": SA,
                              "database": DB})
check("connect", r.get("ok") is True, r.get("connection_id", ""))
CONN = r.get("connection_id")
if not CONN:
    # 探测过了容器与登录，仍连不上：这是接口/实现问题，按失败处理
    print("\n" + "=" * 70)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP 0")
    print(f"  连接失败：{one_line(r.get('error', ''))}")
    sys.exit(1)


def q(sql, params=None):
    p = {"connection_id": CONN, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


r = q("SELECT 1 AS ping")
check("ping", r.get("ok") is True and r["rows"][0][0] == "1")

# ---------- 查询：SELECT / DML / 多语句 ----------
r = q("SELECT id,name,age FROM users ORDER BY id")
check("query_select", r["ok"] and len(r["rows"]) == 2,
      f"{len(r.get('rows', []))} 行")
check("query_chinese", r["ok"] and r["rows"][0][1] == "张三",
      r["rows"][0][1] if r["ok"] else "")

r = q("INSERT INTO users(name,email,age) VALUES(N'王五',N'w@e.com',22)")
check("query_insert", r["ok"] and r["affected_rows"] == 1,
      f"affected={r.get('affected_rows')}")
r = q("SELECT COUNT(*) FROM users")
check("query_insert_effect", r["ok"] and r["rows"][0][0] == "3",
      r["rows"][0][0] if r["ok"] else "")

r = q("UPDATE users SET age=23 WHERE email=N'w@e.com'")
check("query_update", r["ok"] and r["affected_rows"] == 1,
      f"affected={r.get('affected_rows')}")
r = q("DELETE FROM users WHERE email=N'w@e.com'")
check("query_delete", r["ok"] and r["affected_rows"] == 1,
      f"affected={r.get('affected_rows')}")

# 多语句分号批处理：DML 批与 SELECT 批
r = q("INSERT INTO users(name,email,age) VALUES(N'批甲',N'b1@e.com',40);"
      "INSERT INTO users(name,email,age) VALUES(N'批乙',N'b2@e.com',41)")
check("query_batch_dml", r["ok"] is True)
r = q("SELECT COUNT(*) FROM users WHERE email LIKE N'b%@e.com'")
check("query_batch_dml_effect", r["ok"] and r["rows"][0][0] == "2",
      r["rows"][0][0] if r["ok"] else "")
r = q("DELETE FROM users WHERE email LIKE N'b%@e.com'")
check("query_batch_cleanup", r["ok"] and r["affected_rows"] == 2,
      f"affected={r.get('affected_rows')}")

r = q("SELECT 1 AS a; SELECT 2 AS b")
# 多语句：results 收齐每个结果集；rows 兼容字段仍等于第一个。
check("query_batch_select",
      r["ok"] and r.get("results") and len(r["results"]) == 2
      and r["results"][0]["rows"] == [["1"]]
      and r["results"][1]["rows"] == [["2"]]
      and r["rows"] == [["1"]],
      str(r.get("results")))

# ---------- 元数据 ----------
r = get(f"/api/meta/schemas?connection_id={CONN}")
names = [s["name"] for s in r.get("schemas", [])]
check("meta_schemas", r["ok"] and "dbo" in names, f"{len(names)} 个 schema")

r = get(f"/api/meta/tables?connection_id={CONN}&schema=dbo")
tbl = {t["name"]: t for t in r.get("tables", [])}
check("meta_tables", r["ok"] and "users" in tbl and "nopk" in tbl,
      str(sorted(tbl)))
check("meta_table_type", tbl.get("users", {}).get("type") == "BASE TABLE")

r = get(f"/api/meta/columns?connection_id={CONN}&schema=dbo&table=users")
cols = {c["name"]: c for c in r.get("columns", [])}
check("meta_columns", len(cols) == 5, f"{len(cols)} 列")
check("meta_columns_pk", cols.get("id", {}).get("key") == "PRI")
check("meta_columns_type", cols.get("name", {}).get("column_type") == "nvarchar(64)",
      cols.get("name", {}).get("column_type", ""))
check("meta_columns_nullable",
      cols.get("name", {}).get("nullable") == "NO"
      and cols.get("email", {}).get("nullable") == "YES")
check("meta_columns_decimal",
      cols.get("balance", {}).get("column_type") == "decimal(12,2)",
      cols.get("balance", {}).get("column_type", ""))

r = get(f"/api/meta/indexes?connection_id={CONN}&schema=dbo&table=users")
idxs = r.get("indexes", [])
check("meta_indexes", r["ok"]
      and any(i["name"] == "idx_age" and i["column"] == "age" for i in idxs),
      str(sorted({i["name"] for i in idxs})))

# 建视图后检查视图列表与 DDL
r = post("/api/create/view", {"connection_id": CONN, "schema": "dbo",
                              "name": "v_users",
                              "select": "SELECT id, name FROM users"})
check("create_view", r["ok"] is True, r.get("sql", "")[:80])

r = get(f"/api/meta/views?connection_id={CONN}&schema=dbo")
check("meta_views", r["ok"] and any(v["name"] == "v_users" for v in r["views"]),
      str([v["name"] for v in r.get("views", [])]))

r = get(f"/api/meta/ddl?connection_id={CONN}&schema=dbo&table=users")
check("ddl", r["ok"] and "CREATE TABLE" in r["ddl"]
      and "[users]" in r["ddl"], (r.get("ddl") or "")[:60].replace("\n", " "))

# ---------- 数据编辑 ----------
r = get(f"/api/edit/locator?connection_id={CONN}&schema=dbo&table=users")
check("edit_locator", r["ok"] and r["keys"] == ["id"] and r["editable"],
      str(r.get("keys")))

r = get(f"/api/edit/locator?connection_id={CONN}&schema=dbo&table=nopk")
check("edit_locator_nokey", r["ok"] and r["keys"] == [] and not r["editable"],
      str(r.get("keys")))

# 定位张三那行
r = q("SELECT id FROM users WHERE email=N'z@e.com'")
uid = r["rows"][0][0]

r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": "dbo", "table": "users",
    "column": "age", "value": "29", "key_columns": ["id"], "key_values": [uid]})
check("edit_update", r["ok"] and r["affected"] == 1,
      r.get("error", "") or r.get("sql", ""))
r = q(f"SELECT age FROM users WHERE id={uid}")
check("edit_update_effect", r["ok"] and r["rows"][0][0] == "29",
      r["rows"][0][0] if r["ok"] else "")

# 设为 NULL
r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": "dbo", "table": "users",
    "column": "email", "is_null": True,
    "key_columns": ["id"], "key_values": [uid]})
check("edit_null", r["ok"] and r["affected"] == 1, r.get("error", ""))
r = q(f"SELECT email FROM users WHERE id={uid}")
check("edit_null_effect", r["ok"] and r["rows"][0][0] == "\\N",
      r["rows"][0][0] if r["ok"] else "")

# 无主键拒绝
r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": "dbo", "table": "nopk",
    "column": "b", "value": "z", "key_columns": [], "key_values": []})
check("edit_nokey_refuse", not r["ok"] and "主键" in r.get("error", ""),
      r.get("error", "")[:40])

r = post("/api/edit/delete_row", {
    "connection_id": CONN, "schema": "dbo", "table": "nopk",
    "key_columns": [], "key_values": []})
check("edit_nokey_delete_refuse", not r["ok"] and "主键" in r.get("error", ""),
      r.get("error", "")[:40])

# force：无定位条件时执行全表更新
r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": "dbo", "table": "nopk",
    "column": "b", "value": "forced", "key_columns": [], "key_values": [],
    "force": True})
check("edit_force", r["ok"] and r["affected"] == 2,
      r.get("error", "") or f"affected={r.get('affected')}")
r = q("SELECT COUNT(*) FROM nopk WHERE b=N'forced'")
check("edit_force_effect", r["ok"] and r["rows"][0][0] == "2",
      r["rows"][0][0] if r["ok"] else "")

# 删除行（主键定位）
r = q("INSERT INTO users(name,email,age) VALUES(N'待删',N'del@e.com',30)")
rid = q("SELECT id FROM users WHERE email=N'del@e.com'")["rows"][0][0]
r = post("/api/edit/delete_row", {
    "connection_id": CONN, "schema": "dbo", "table": "users",
    "key_columns": ["id"], "key_values": [rid]})
check("edit_delete", r["ok"] and r["affected"] == 1, r.get("error", ""))
r = q(f"SELECT COUNT(*) FROM users WHERE id={rid}")
check("edit_delete_effect", r["ok"] and r["rows"][0][0] == "0",
      r["rows"][0][0] if r["ok"] else "")

# 插入行
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "dbo", "table": "users",
    "values": {"name": "插入行", "email": "ins_row@test.com", "age": 33}})
check("edit_insert", r["ok"] and r.get("affected_rows") == 1,
      r.get("error", "")[:80])
# 该 ODBC 驱动报不出自增值：必须是 null，不能编一个 0
check("edit_insert_id_null", r.get("insert_id") is None,
      f"insert_id={r.get('insert_id')!r}")
r2 = q("SELECT name,email,age FROM users WHERE email=N'ins_row@test.com'")
check("edit_insert_effect", r2["ok"] and r2["rows"]
      and r2["rows"][0][0] == "插入行" and r2["rows"][0][2] == "33",
      str(r2.get("rows")))
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "dbo", "table": "users",
    "values": {"no_such_col": "x"}})
check("edit_insert_bad_col", not r["ok"] and "no_such_col" in r.get("error", ""),
      r.get("error", "")[:60])
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": "dbo", "table": "users", "values": {}})
check("edit_insert_empty", not r["ok"] and r.get("error", ""),
      r.get("error", "")[:60])
q("DELETE FROM users WHERE email=N'ins_row@test.com'")

# ---------- 导出 ----------
body, headers = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT name,email FROM users ORDER BY id",
    "format": "csv"})
lines = [l for l in body.lstrip("﻿").split("\r\n") if l]
check("export_csv", lines and lines[0] == "name,email" and "张三" in body,
      f"{len(lines) - 1} 行")
check("export_csv_header",
      "attachment" in headers.get("Content-Disposition", ""), "")

body, _ = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT name,email FROM users ORDER BY id",
    "format": "json"})
data = json.loads(body)
check("export_json", isinstance(data, list) and data[0]["name"] == "张三"
      and data[0]["email"] is None and data[1]["email"] == "l@e.com",
      f"{len(data)} 条")

# ---------- 建表 / 对象操作 ----------
r = post("/api/create/table", {
    "connection_id": CONN, "schema": "dbo", "name": "obj_t",
    "columns": ["id INT PRIMARY KEY", "label NVARCHAR(20) NOT NULL"]})
check("create_table", r["ok"] is True, r.get("error", "")[:80])
r = q("INSERT INTO obj_t(id,label) VALUES(1,N'a'),(2,N'b')")
check("create_table_usable", r["ok"] and r["affected_rows"] == 2,
      f"affected={r.get('affected_rows')}")

r = post("/api/object/op", {"connection_id": CONN, "op": "rename",
                            "kind": "table", "schema": "dbo",
                            "name": "obj_t", "new_name": "obj_t2"})
check("object_rename", r["ok"] is True, r.get("error", "")[:80])
r = q("SELECT COUNT(*) FROM obj_t2")
check("object_rename_effect", r["ok"] and r["rows"][0][0] == "2",
      r["rows"][0][0] if r["ok"] else "")

r = post("/api/object/op", {"connection_id": CONN, "op": "truncate",
                            "kind": "table", "schema": "dbo", "name": "obj_t2"})
check("object_truncate", r["ok"] is True, r.get("sql", ""))
r = q("SELECT COUNT(*) FROM obj_t2")
check("object_truncate_effect", r["ok"] and r["rows"][0][0] == "0",
      r["rows"][0][0] if r["ok"] else "")

r = post("/api/object/op", {"connection_id": CONN, "op": "drop",
                            "kind": "view", "schema": "dbo", "name": "v_users"})
check("object_drop_view", r["ok"] is True, r.get("error", "")[:80])
r = q("SELECT COUNT(*) FROM v_users")
check("object_drop_view_effect", not r["ok"])

r = post("/api/object/op", {"connection_id": CONN, "op": "drop",
                            "kind": "table", "schema": "dbo", "name": "obj_t2"})
check("object_drop_table", r["ok"] is True, r.get("error", "")[:80])

# ---------- .bak 备份 ----------
r = post("/api/backup/native", {"connection_id": CONN, "schema": DB,
                                "output": BAK, "format": "mssql_bak"})
check("bak_backup", r["ok"] is True, (r.get("error") or "")[:80])

out = docker_exec("ls", "-l", BAK)
check("bak_file", out.returncode == 0 and "uvcat_sqlsrv.bak" in out.stdout,
      out.stdout.strip().split("\n")[-1] if out.stdout else out.stderr[:60])

# ---------- 从 .bak 还原 ----------
sqlcmd(f"CREATE DATABASE {DB_RESTORED}")
c2 = post("/api/connect", {"kind": "sqlserver", "host": "127.0.0.1",
                           "port": 1433, "user": "sa", "password": SA,
                           "database": "master"})["connection_id"]
r = post("/api/backup/native", {"connection_id": c2,
                                "schema": DB_RESTORED,
                                "restore_from": BAK,
                                "format": "mssql_bak"})
check("bak_restore", r["ok"] is True, (r.get("error") or "")[:120])

# 还原后数据（张三的 email 已被置 NULL，只剩李四有 email；行数应为 2）
c3 = post("/api/connect", {"kind": "sqlserver", "host": "127.0.0.1",
                           "port": 1433, "user": "sa", "password": SA,
                           "database": DB_RESTORED})["connection_id"]
r = post("/api/query", {"connection_id": c3,
                        "sql": "SELECT COUNT(*) FROM users"})
check("bak_restore_rows", r["ok"] and r["rows"][0][0] == "2",
      r["rows"][0][0] if r["ok"] else r.get("error", "")[:60])
r = post("/api/query", {"connection_id": c3,
                        "sql": "SELECT name FROM users WHERE email=N'l@e.com'"})
check("bak_restore_data", r["ok"] and r["rows"] and r["rows"][0][0] == "李四",
      r["rows"][0][0] if r["ok"] and r["rows"] else "")

# ---------- 断开 ----------
for cid in (CONN, c2, c3):
    r = post("/api/disconnect", {"connection_id": cid})
    check(f"disconnect_{cid}", r.get("ok") is True)

# 清理还原库
sqlcmd(f"IF DB_ID('{DB_RESTORED}') IS NOT NULL DROP DATABASE {DB_RESTORED}")

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP 0")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 70)
sys.exit(1 if FAIL else 0)
