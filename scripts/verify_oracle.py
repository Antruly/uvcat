#!/usr/bin/env python3
"""Oracle 19c 后端验收（连接 / 查询 / DML / 元数据 / 导出 / 建对象 / 断开）

依赖 uvcat-oracle19c 容器
（registry.cn-hangzhou.aliyuncs.com/zhuyijun/oracle:19c）在 127.0.0.1:1521
上运行，SID ORCLCDB / PDB ORCLPDB，system / *** 可登录。

前置条件（run-all-tests.sh 已设置）：
  - LD_LIBRARY_PATH 含 Oracle Instant Client 与 unixODBC 的 lib
  - ODBCSYSINI=~/.local/opt/odbc-client/etc-onlydrv（只有 odbcinst.ini）
  - TNS_ADMIN=~/.local/opt/oracle-client/etc-net（sqlnet.ora: DISABLE_OOB=ON）
    Docker 端口映射会丢弃 TCP urgent 数据，不关 OOB 连接会卡到超时（ORA-12637）。

测试用 schema：UVTEST（普通用户，避免动 SYSTEM 下的系统对象）。
脚本会重建该用户。
"""
from verify_creds import cred as _vc
import json
import subprocess
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
CONTAINER = "uvcat-oracle19c"
SYS_USER = "system"
SYS_PWD = _vc("UVCAT_ORACLE_PASSWORD")
SCHEMA = "UVTEST"
USER_PWD = _vc("UVCAT_ORACLE_USER_PASSWORD")
TABLES = ["UV_T_USERS", "UV_T_NOPK", "UV_T_OBJ", "UV_T_SEQ"]
VIEWS = ["UV_V_USERS"]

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
    with urllib.request.urlopen(API + path, timeout=180) as r:
        return json.loads(r.read().decode("utf-8"))


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    if cond:
        print(f"  {name}=ok" + (f"  {detail}" if detail else ""))
    else:
        print(f"  FAIL {name} {detail}")


def one_line(text, limit=240):
    """把多行报错压成一行，便于汇总行/日志阅读。"""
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


def probe_sqlplus():
    """容器在跑不代表数据库可登录：用 sqlplus 真连一次。"""
    r = sqlplus("SELECT 1 FROM dual")
    if r.returncode == 0 and "ORA-" not in r.stdout:
        return None
    raw = one_line((r.stdout or r.stderr).strip() or f"退出码 {r.returncode}")
    return (f"Oracle 连不上（容器 {CONTAINER} 在跑，登录失败）；"
            f"探测：docker exec -i {CONTAINER} sqlplus -S {SYS_USER}/***@"
            f"//localhost:1521/ORCLPDB；报错：{raw}")


def sqlplus(sql, user=SYS_USER, password=SYS_PWD):
    """在容器里以 sqlplus 执行一段 SQL（服务端取证 / 准备 schema）。

    SQL 走 stdin，避免经 shell 引号拼装。
    """
    stmt = sql.strip()
    if not stmt.endswith(";"):
        stmt += ";"
    # PL/SQL 块要用 "/" 单独一行结束
    if stmt.upper().startswith("BEGIN"):
        stmt += "\n/"
    cmd = ["docker", "exec", "-i",
           # 容器里没有 LANG / NLS_LANG，sqlplus 会把经 stdin 送进去的 UTF-8
           # 中文按默认字符集解释，存进库的是 U+FFFD 替换字符。这里显式声明
           # 客户端字符集，保证准备数据与后端读写的是同一份 UTF-8。
           "-e", "NLS_LANG=AMERICAN_AMERICA.AL32UTF8",
           CONTAINER, "sqlplus", "-S",
           f"{user}/{password}@//localhost:1521/ORCLPDB"]
    return subprocess.run(cmd, input=stmt + "\nEXIT\n",
                          capture_output=True, text=True)


def one(sql, user=SYS_USER, password=SYS_PWD):
    """执行一条返回单值的查询，取第一行第一列。"""
    r = sqlplus(sql, user, password)
    lines = [l.strip() for l in r.stdout.splitlines() if l.strip()]
    # sqlplus -S 输出：值 / --------- / 值
    return lines[-1] if lines else ""


def q(sql, params=None):
    p = {"connection_id": CONN, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


# ---------- 连接前：容器与驱动可用 ----------
print("=" * 70)
print("Oracle 19c 后端验收")
print("=" * 70)

# 能力探测：本机没起 Oracle 时这不是代码坏了，打 SKIP、退出码 0，不计入 PASS。
reason = probe_container() or probe_sqlplus()
if reason:
    skip(reason)

backends = get("/api/backends")
avail = next((b["available"] for b in backends["backends"]
              if b["kind"] == "oracle"), False)
check("backend_available", avail)
if not avail:
    skip("构建里 oracle 后端不可用（GET /api/backends）")

# ---------- 准备 schema ----------
# 每次都重建 UVTEST：先 drop 所有对象再 drop user。
sqlplus(f"BEGIN "
        f"  FOR o IN (SELECT object_name, object_type FROM all_objects "
        f"            WHERE owner='{SCHEMA}') LOOP "
        f"    BEGIN EXECUTE IMMEDIATE 'DROP ' || o.object_type || ' \"{SCHEMA}\".\"' "
        f"      || o.object_name || '\"'; EXCEPTION WHEN OTHERS THEN NULL; END; "
        f"  END LOOP; "
        f"END;")
sqlplus(f"DROP USER {SCHEMA} CASCADE")
sqlplus(f'CREATE USER {SCHEMA} IDENTIFIED BY "{USER_PWD}" '
        f"DEFAULT TABLESPACE USERS QUOTA UNLIMITED ON USERS")
sqlplus(f"GRANT CONNECT, RESOURCE, CREATE VIEW TO {SCHEMA}")
sqlplus(f"GRANT UNLIMITED TABLESPACE TO {SCHEMA}")

# 准备测试数据用表（通过 SQL 建，与后端无关）
sqlplus("CREATE TABLE UV_T_USERS ("
        "id NUMBER(10) PRIMARY KEY, "
        "name VARCHAR2(64) NOT NULL, "
        "email VARCHAR2(128), "
        "age NUMBER(3), "
        "balance NUMBER(12,2) DEFAULT 0)", SCHEMA, USER_PWD)
sqlplus("CREATE INDEX UV_IDX_AGE ON UV_T_USERS(age)", SCHEMA, USER_PWD)
sqlplus("INSERT INTO UV_T_USERS(id,name,email,age,balance) VALUES "
        "(1,'张三','z@e.com',28,1500.50)", SCHEMA, USER_PWD)
sqlplus("INSERT INTO UV_T_USERS(id,name,email,age,balance) VALUES "
        "(2,'李四','l@e.com',35,220.00)", SCHEMA, USER_PWD)
sqlplus("CREATE TABLE UV_T_NOPK (a NUMBER(5), b VARCHAR2(20))",
        SCHEMA, USER_PWD)
sqlplus("INSERT INTO UV_T_NOPK(a,b) VALUES (1,'x')", SCHEMA, USER_PWD)
sqlplus("INSERT INTO UV_T_NOPK(a,b) VALUES (2,'y')", SCHEMA, USER_PWD)
sqlplus("COMMIT", SCHEMA, USER_PWD)

# ---------- 连接 ----------
r = post("/api/connect", {"kind": "oracle", "host": "127.0.0.1",
                          "port": 1521, "user": SCHEMA,
                          "password": USER_PWD, "database": "ORCLPDB"})
check("connect", r.get("ok") is True, r.get("connection_id", ""))
CONN = r.get("connection_id")
if not CONN:
    # 探测过了容器与登录，仍连不上：这是接口/实现问题，按失败处理
    print("  连接失败：" + str(r.get("error", ""))[:300])
    print("\n" + "=" * 70)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP 0")
    sys.exit(1)

# ---------- 查询 ----------
r = q("SELECT 1 FROM dual")
check("query_dual", r.get("ok") is True and r["rows"] == [["1"]],
      str(r.get("rows")))

r = q("SELECT id,name,age FROM UV_T_USERS ORDER BY id")
check("query_select", r["ok"] and len(r["rows"]) == 2,
      f"{len(r.get('rows', []))} 行")
check("query_chinese", r["ok"] and r["rows"][0][1] == "张三",
      r["rows"][0][1] if r["ok"] else "")

r = q("INSERT INTO UV_T_USERS(id,name,email,age) VALUES(3,'王五','w@e.com',22)")
check("query_insert", r["ok"] and r["affected_rows"] == 1,
      f"affected={r.get('affected_rows')}")
r = q("SELECT COUNT(*) FROM UV_T_USERS")
check("query_insert_effect", r["ok"] and r["rows"][0][0] == "3",
      r["rows"][0][0] if r["ok"] else "")

r = q("UPDATE UV_T_USERS SET age=23 WHERE email='w@e.com'")
check("query_update", r["ok"] and r["affected_rows"] == 1,
      f"affected={r.get('affected_rows')}")
r = q("DELETE FROM UV_T_USERS WHERE email='w@e.com'")
check("query_delete", r["ok"] and r["affected_rows"] == 1,
      f"affected={r.get('affected_rows')}")

# 参数化插入（宽字符绑定）
r = q("INSERT INTO UV_T_USERS(id,name,email,age) VALUES(?,?,?,?)",
      ["4", "赵六", "zh@e.com", "40"])
check("query_params_insert", r["ok"] and r["affected_rows"] == 1,
      r.get("error", "")[:80])
r = q("SELECT name FROM UV_T_USERS WHERE id=?", ["4"])
check("query_params_chinese", r["ok"] and r["rows"] == [["赵六"]],
      str(r.get("rows")))
r = q("DELETE FROM UV_T_USERS WHERE id=?", ["4"])
check("query_params_delete", r["ok"] and r["affected_rows"] == 1,
      f"affected={r.get('affected_rows')}")

# 无主键表：UPDATE 全部行（affected 校验）
r = q("UPDATE UV_T_NOPK SET b='z'")
check("query_update_nopk", r["ok"] and r["affected_rows"] == 2,
      f"affected={r.get('affected_rows')}")
sqlplus("UPDATE UV_T_NOPK SET b='x' WHERE a=1", SCHEMA, USER_PWD)
sqlplus("UPDATE UV_T_NOPK SET b='y' WHERE a=2", SCHEMA, USER_PWD)
sqlplus("COMMIT", SCHEMA, USER_PWD)

# ---------- 元数据 ----------
r = get(f"/api/meta/schemas?connection_id={CONN}")
names = [s["name"] for s in r.get("schemas", [])]
check("meta_schemas", r["ok"] and SCHEMA in names, f"{len(names)} 个 schema")

r = get(f"/api/meta/tables?connection_id={CONN}&schema={SCHEMA}")
tbl = {t["name"]: t for t in r.get("tables", [])}
check("meta_tables", r["ok"] and "UV_T_USERS" in tbl and "UV_T_NOPK" in tbl,
      str(sorted(tbl)))
check("meta_table_type", tbl.get("UV_T_USERS", {}).get("type") == "BASE TABLE",
      tbl.get("UV_T_USERS", {}).get("type", ""))

r = get(f"/api/meta/columns?connection_id={CONN}&schema={SCHEMA}"
        "&table=UV_T_USERS")
cols = {c["name"]: c for c in r.get("columns", [])}
check("meta_columns", len(cols) == 5, f"{len(cols)} 列")
check("meta_columns_pk", cols.get("ID", {}).get("key") == "PRI")
check("meta_columns_type", cols.get("NAME", {}).get("column_type") == "VARCHAR2(64)",
      cols.get("NAME", {}).get("column_type", ""))
check("meta_columns_nullable",
      cols.get("NAME", {}).get("nullable") == "N"
      and cols.get("EMAIL", {}).get("nullable") == "Y")

r = get(f"/api/meta/indexes?connection_id={CONN}&schema={SCHEMA}"
        "&table=UV_T_USERS")
idxs = r.get("indexes", [])
check("meta_indexes", r["ok"]
      and any(i["name"] == "UV_IDX_AGE" and i["column"] == "AGE" for i in idxs),
      str(sorted({i["name"] for i in idxs})))

r = post("/api/create/view", {"connection_id": CONN, "schema": SCHEMA,
                              "name": "UV_V_USERS",
                              "select": "SELECT id, name FROM UV_T_USERS"})
check("create_view", r["ok"] is True, r.get("error", "")[:80])

r = get(f"/api/meta/views?connection_id={CONN}&schema={SCHEMA}")
check("meta_views", r["ok"]
      and any(v["name"] == "UV_V_USERS" for v in r["views"]),
      str([v["name"] for v in r.get("views", [])]))

r = get(f"/api/meta/ddl?connection_id={CONN}&schema={SCHEMA}"
        "&table=UV_T_USERS")
ddl = r.get("ddl") or ""
check("meta_ddl", r["ok"] and "CREATE TABLE" in ddl.upper()
      and "UV_T_USERS" in ddl, ddl[:60].replace("\n", " "))

# ---------- 编辑（主键定位） ----------
r = get(f"/api/edit/locator?connection_id={CONN}&schema={SCHEMA}"
        "&table=UV_T_USERS")
check("edit_locator", r["ok"] and r["keys"] == ["ID"] and r["editable"],
      str(r.get("keys")))

r = get(f"/api/edit/locator?connection_id={CONN}&schema={SCHEMA}"
        "&table=UV_T_NOPK")
check("edit_locator_nokey", r["ok"] and r["keys"] == [] and not r["editable"],
      str(r.get("keys")))

r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_USERS",
    "column": "AGE", "value": "29", "key_columns": ["ID"], "key_values": ["1"]})
check("edit_update", r["ok"] and r["affected"] == 1,
      r.get("error", "") or r.get("sql", ""))
r = q("SELECT age FROM UV_T_USERS WHERE id=1")
check("edit_update_effect", r["ok"] and r["rows"][0][0] == "29",
      r["rows"][0][0] if r["ok"] else "")

r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_USERS",
    "column": "EMAIL", "is_null": True,
    "key_columns": ["ID"], "key_values": ["1"]})
check("edit_null", r["ok"] and r["affected"] == 1, r.get("error", ""))
r = q("SELECT email FROM UV_T_USERS WHERE id=1")
check("edit_null_effect", r["ok"] and r["rows"][0][0] == "\\N",
      r["rows"][0][0] if r["ok"] else "")

r = post("/api/edit/update_cell", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_NOPK",
    "column": "B", "value": "z", "key_columns": [], "key_values": []})
check("edit_nokey_refuse", not r["ok"] and "主键" in r.get("error", ""),
      r.get("error", "")[:40])

# 主键删除
r = q("INSERT INTO UV_T_USERS(id,name,email,age) VALUES(5,'待删','del@e.com',30)")
r = post("/api/edit/delete_row", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_USERS",
    "key_columns": ["ID"], "key_values": ["5"]})
check("edit_delete", r["ok"] and r["affected"] == 1, r.get("error", ""))
r = q("SELECT COUNT(*) FROM UV_T_USERS WHERE id=5")
check("edit_delete_effect", r["ok"] and r["rows"][0][0] == "0",
      r["rows"][0][0] if r["ok"] else "")

# ---------- 插入行 ----------
q("DELETE FROM UV_T_USERS WHERE email IN ('ins_row@e.com','ins_upper@e.com',"
  "'ins_bad@e.com')")
# UV_T_USERS 的 ID 不是自增列，插入必须显式给；小写 schema / 表名 / 列名
# 都要能定位（Oracle 字典里是大写）。
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": SCHEMA.lower(), "table": "uv_t_users",
    "values": {"id": 100, "name": "插入行", "email": "ins_row@e.com",
               "age": 33, "balance": None}})
check("edit_insert", r["ok"] and r.get("affected_rows") == 1,
      str(r.get("error", ""))[:120])
check("edit_insert_null_id", r.get("insert_id") is None,
      f"insert_id={r.get('insert_id')!r}")
check("edit_insert_sql_params", ":" in r.get("sql", "")
      and "插入行" not in r.get("sql", ""), r.get("sql", ""))

r = q("SELECT name,email,age,balance FROM UV_T_USERS WHERE email=:1",
      ["ins_row@e.com"])
check("edit_insert_effect", r["ok"] and r["rows"]
      and r["rows"][0][0] == "插入行" and r["rows"][0][2] == "33"
      and r["rows"][0][3] == "\\N", str(r.get("rows")))

# 大写列名（原样）也应可用
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_USERS",
    "values": {"ID": 101, "NAME": "大写列", "EMAIL": "ins_upper@e.com"}})
check("edit_insert_upper", r["ok"] and r.get("affected_rows") == 1,
      r.get("error", "")[:120])

# 自增主键（IDENTITY 列）能取到 insert_id
sqlplus("CREATE TABLE UV_T_IDID (id NUMBER GENERATED BY DEFAULT AS IDENTITY "
        "PRIMARY KEY, name VARCHAR2(20))", SCHEMA, USER_PWD)
r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_IDID",
    "values": {"name": "自增"}})
check("edit_insert_identity", r["ok"] and r.get("affected_rows") == 1,
      r.get("error", "")[:120])
# Oracle 的 ODBC 驱动报不出自增值：必须是 null，不能编一个 0
check("edit_insert_identity_id_null", r.get("insert_id") is None,
      f"insert_id={r.get('insert_id')!r}")
r2 = q("SELECT id,name FROM UV_T_IDID")
check("edit_insert_identity_effect", r2["ok"] and r2["rows"]
      and r2["rows"][0][1] == "自增", str(r2.get("rows")))

r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_USERS",
    "values": {"no_such_col": "x"}})
check("edit_insert_bad_col", not r["ok"] and "no_such_col" in r.get("error", ""),
      r.get("error", "")[:100])

r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_USERS",
    "values": {}})
check("edit_insert_empty", not r["ok"] and r.get("error", ""),
      r.get("error", "")[:100])

r = post("/api/edit/insert_row", {
    "connection_id": CONN, "schema": SCHEMA, "table": "UV_T_USERS",
    "values": {"ID": 102, "NAME": "类型错", "EMAIL": "ins_bad@e.com",
               "AGE": "abc"}})
check("edit_insert_type_err", not r["ok"] and "ORA-" in r.get("error", ""),
      r.get("error", "")[:100])

q("DELETE FROM UV_T_USERS WHERE email IN ('ins_row@e.com','ins_upper@e.com',"
  "'ins_bad@e.com')")

# ---------- 导出 ----------
body, headers = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT name,email FROM UV_T_USERS ORDER BY id",
    "format": "csv"})
lines = [l for l in body.lstrip("﻿").splitlines() if l]
check("export_csv", len(lines) >= 3 and lines[0].upper() == "NAME,EMAIL"
      and "张三" in body, f"{len(lines) - 1} 行")
check("export_csv_header",
      "attachment" in headers.get("Content-Disposition", ""), "")

body, _ = post_raw("/api/export", {
    "connection_id": CONN, "sql": "SELECT name,email FROM UV_T_USERS ORDER BY id",
    "format": "json"})
data = json.loads(body)
check("export_json", isinstance(data, list) and len(data) == 2
      and data[0]["NAME"] == "张三" and data[0]["EMAIL"] is None
      and data[1]["EMAIL"] == "l@e.com", f"{len(data)} 条")

# ---------- 建表 / 对象操作 ----------
r = post("/api/create/table", {
    "connection_id": CONN, "schema": SCHEMA, "name": "UV_T_OBJ",
    "columns": ["ID NUMBER(10) PRIMARY KEY", "LABEL VARCHAR2(20) NOT NULL"]})
check("create_table", r["ok"] is True, r.get("error", "")[:80])
r = q("INSERT INTO UV_T_OBJ(ID,LABEL) VALUES(1,'a')")
q("INSERT INTO UV_T_OBJ(ID,LABEL) VALUES(2,'b')")
check("create_table_usable", r["ok"], r.get("error", "")[:80])

r = post("/api/object/op", {"connection_id": CONN, "op": "truncate",
                            "kind": "table", "schema": SCHEMA,
                            "name": "UV_T_OBJ"})
check("object_truncate", r["ok"] is True, r.get("sql", ""))
r = q("SELECT COUNT(*) FROM UV_T_OBJ")
check("object_truncate_effect", r["ok"] and r["rows"][0][0] == "0",
      r["rows"][0][0] if r["ok"] else "")

r = post("/api/object/op", {"connection_id": CONN, "op": "drop",
                            "kind": "view", "schema": SCHEMA,
                            "name": "UV_V_USERS"})
check("object_drop_view", r["ok"] is True, r.get("error", "")[:80])
r = q("SELECT COUNT(*) FROM UV_V_USERS")
check("object_drop_view_effect", not r["ok"])

r = post("/api/object/op", {"connection_id": CONN, "op": "drop",
                            "kind": "table", "schema": SCHEMA,
                            "name": "UV_T_OBJ"})
check("object_drop_table", r["ok"] is True, r.get("error", "")[:80])

# ---------- 断开 ----------
r = post("/api/disconnect", {"connection_id": CONN})
check("disconnect", r.get("ok") is True)

# 清理测试 schema（保留容器本身）
sqlplus(f"DROP USER {SCHEMA} CASCADE")

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP 0")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 70)
sys.exit(1 if FAIL else 0)
