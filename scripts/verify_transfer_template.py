#!/usr/bin/env python3
"""跨数据库传输模板 / 表字段自动映射 / 跨方言 DDL / 脱敏传输验收

覆盖：
  A. SQLite 流程：
     - /api/transfer/template：表映射、字段自动映射（精确/大小写/去下划线）、
       显式列映射、目标缺失表 DDL 预览（含主键/索引）、未映射列告警
     - /api/transfer/apply：按确认后的模板建表+流式搬运、truncate、COUNT 校验
     - 脱敏传输（mask auto_rules：phone/email/姓名等）、where/max_rows 过滤
  B. 跨引擎真实数据库（MySQL → PostgreSQL / SQL Server / Oracle）：
     - 源表含 BIGINT/DECIMAL/VARCHAR/TEXT/DATE/DATETIME/JSON、中文与 NULL
     - 模板自动生成目标方言类型（numeric/text/timestamp/jsonb、nvarchar(max)/datetime2、
       VARCHAR2/CLOB/NUMBER/TIMESTAMP），显式列重命名，脱敏后写入目标
     - /api/sync/data 的 table_map + auto_column_map
     - 各目标库上的真实 /api/mask/table 脱敏
"""
from verify_creds import cred as _vc
import json
import os
import sqlite3
import sys
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SRC_DB = "/tmp/uv_xfer_src.db"
DST_DB = "/tmp/uv_xfer_dst.db"
PASS, FAIL = [], []

ROOT_MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root",
              "password": _vc("UVDB_MYSQL_ROOT_PASS"),
              "database": "mysql"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SS = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433, "user": "sa",
      "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "uvcat_sqlsrv"}
ORA = {"kind": "oracle", "host": "127.0.0.1", "port": 1521, "user": "UVDET",
       "password": _vc("UVCAT_ORACLE_DET_PASSWORD"), "database": "ORCLPDB"}
ORA_SYS = {"kind": "oracle", "host": "127.0.0.1", "port": 1521, "user": "system",
           "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}


def post(path, payload, timeout=300):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            return r.status, raw, json.loads(raw)
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            body = json.loads(raw)
        except Exception:
            body = {"ok": False, "error": raw[:300]}
        return e.code, raw, body


def ck(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def rows(cid, sql):
    r = q(cid, sql)
    if not r.get("ok"):
        return []
    return [[None if v == "\\N" else v for v in row] for row in r.get("rows") or []]


def connect(spec):
    st, raw, r = post("/api/connect", spec)
    return r.get("connection_id") if r.get("ok") else None


def disconnect(cid):
    if cid:
        post("/api/disconnect", {"connection_id": cid})


print("=" * 70)
print("跨数据库传输模板 / 表字段自动映射 / 跨方言 DDL / 脱敏传输验收")
print("=" * 70)

for p in (SRC_DB, DST_DB):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

con = sqlite3.connect(SRC_DB)
con.execute("CREATE TABLE users (id INTEGER PRIMARY KEY, userName TEXT, "
            "phone TEXT, email TEXT, score INTEGER)")
con.executemany("INSERT INTO users VALUES (?,?,?,?,?)",
                [(i, f"用户{i}", f"138{i:08d}", f"u{i}@example.com", i * 10)
                 for i in range(1, 6)])
con.execute("CREATE INDEX ix_users_userName ON users(userName)")
con.execute("CREATE TABLE orders (id INTEGER PRIMARY KEY, user_id INTEGER, amount REAL)")
con.executemany("INSERT INTO orders VALUES (?,?,?)",
                [(i, (i % 5) + 1, i * 1.5) for i in range(1, 21)])
con.execute("CREATE INDEX ix_orders_user ON orders(user_id)")
con.execute("CREATE TABLE log_events (id INTEGER PRIMARY KEY, "
            "event_name TEXT, message TEXT)")
con.execute("INSERT INTO log_events VALUES (1,'login','用户 13800000001 登录'),"
            "(2,'logout','ok'),(3,'pay','x')")
con.commit(); con.close()
con = sqlite3.connect(DST_DB)
con.execute("CREATE TABLE app_users (id INTEGER PRIMARY KEY, user_name TEXT, "
            "phone TEXT, email TEXT, score INTEGER, extra_col TEXT)")
con.commit(); con.close()

sc = connect({"kind": "sqlite", "database": SRC_DB})
dc = connect({"kind": "sqlite", "database": DST_DB})
if not ck("A0 连接源/目标 SQLite", bool(sc and dc)):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)
s_schemas = {"source_schema": "main", "target_schema": "main"}

print("\n[A] SQLite：传输模板 / 自动映射 / 建表 / 脱敏 / 过滤")
st, raw, r = post("/api/transfer/template", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main",
    "tables": ["users", "orders", "log_events"],
    "table_map": {"users": "app_users"},
    "column_maps": {"log_events": {"event_name": "event_title"}},
    "auto_map": True,
})
tmpl = r.get("template") or {}
tb = {t["source_table"]: t for t in tmpl.get("tables") or []}
users_t = tb.get("users") or {}
cols_u = {c["source_column"]: c for c in users_t.get("columns") or []}
orders_t = tb.get("orders") or {}
logs_t = tb.get("log_events") or {}
cols_l = {c["source_column"]: c for c in logs_t.get("columns") or []}
ck("A1 模板生成：3 表（1 已有 + 2 新建）",
   st == 200 and r.get("ok") is True and
   (r.get("summary") or {}).get("tables_total") == 3 and
   (r.get("summary") or {}).get("existing_tables") == 1 and
   (r.get("summary") or {}).get("create_tables") == 2,
   str(r.get("summary")))
ck("A2 表映射 + 字段自动映射（userName→user_name 规范化匹配，extra_col 告警）",
   users_t.get("target_table") == "app_users" and
   cols_u.get("userName", {}).get("target_column") == "user_name" and
   cols_u.get("userName", {}).get("auto_mapped") is True and
   "extra_col" in (users_t.get("unmapped_target") or []) and
   cols_u.get("phone", {}).get("target_column") == "phone",
   str({k: v.get("target_column") for k, v in cols_u.items()}))
ck("A3 缺失表 DDL 预览：建表 + 主键 + 索引 + 显式列重命名",
   "CREATE TABLE" in orders_t.get("create_ddl", "") and
   "PRIMARY KEY" in orders_t.get("create_ddl", "") and
   "ix_orders_user" in orders_t.get("create_ddl", "") and
   cols_l.get("event_name", {}).get("target_column") == "event_title" and
   cols_l.get("event_name", {}).get("auto_mapped") is False and
   "event_title" in logs_t.get("create_ddl", ""),
   str(logs_t.get("create_ddl"))[:160])

st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "template": tmpl, "apply": True, "truncate": True, "verify": True})
rep_tables = {t["source_table"]: t for t in r.get("tables") or []}
ck("A4 按模板执行传输：3 表共 28 行，COUNT 校验通过",
   st == 200 and r.get("ok") is True and r.get("applied") is True and
   r.get("tables_ok") == 3 and r.get("rows_written") == 28 and
   all(t.get("verified") is True for t in rep_tables.values()),
   f"written={r.get('rows_written')} ok={r.get('tables_ok')} "
   f"err={r.get('error')}")
u_rows = rows(dc, "SELECT user_name, phone, email FROM app_users WHERE id=1")
ck("A5 目标已有表按映射写入（列内容一致、extra_col 为 NULL）",
   u_rows == [["用户1", "13800000001", "u1@example.com"]] and
   rows(dc, "SELECT COUNT(*) FROM app_users WHERE extra_col IS NULL") == [["5"]],
   f"row={u_rows}")
ord_sum = rows(dc, "SELECT COUNT(*), SUM(amount) FROM orders")
ck("A6 目标新建表数据与索引正确（orders=20，log_events 使用重命名列）",
   len(ord_sum) == 1 and ord_sum[0][0] == "20" and
   abs(float(ord_sum[0][1]) - 315.0) < 1e-6 and
   rows(dc, "SELECT event_title FROM log_events WHERE id=1") == [["login"]] and
   len(rows(dc, "SELECT name FROM sqlite_master WHERE type='index' "
               "AND name='ix_orders_user'")) == 1,
   str(rows(dc, "SELECT COUNT(*) FROM orders")))

# 再次 apply（truncate）幂等计数
st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main",
    "tables": ["orders"], "truncate": True, "apply": True})
ck("A7 直接传选项（无模板）按同一规则建/同步：truncate 后仍 20 行",
   r.get("ok") is True and r.get("rows_written") == 20 and
   rows(dc, "SELECT COUNT(*) FROM orders") == [["20"]],
   f"written={r.get('rows_written')}")

# 脱敏传输：新建 masked_users，自动脱敏 phone/email/name
st, raw, r = post("/api/transfer/template", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main", "tables": ["users"],
    "table_map": {"users": "masked_users"},
    "mask": {"enabled": True, "auto_rules": True, "salt": "xfer-salt-1"}})
mtp = r.get("template")
mt = (mtp or {}).get("tables", [{}])[0]
mcols = {c["source_column"]: c for c in mt.get("columns") or []}
ck("A8 脱敏模板自动标注敏感列（phone/email/名称）",
   mcols.get("phone", {}).get("mask_category") == "phone" and
   mcols.get("email", {}).get("mask_category") == "email" and
   mcols.get("userName", {}).get("mask_category") in ("name", ""),
   str({k: v.get("mask_category") for k, v in mcols.items()}))
r = post("/api/transfer/apply", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "template": mtp, "apply": True, "verify": True})[2]
m_row = rows(dc, "SELECT phone, email FROM masked_users WHERE id=1")
ck("A9 脱敏传输：目标 phone/email 已假名化且格式保持，源库未改",
   r.get("ok") is True and r.get("rows_written") == 5 and
   len(m_row) == 1 and m_row[0][0] != "13800000001" and
   len(m_row[0][0]) == 11 and m_row[0][0].isdigit() and
   m_row[0][1] != "u1@example.com" and "@" in m_row[0][1] and
   rows(sc, "SELECT phone FROM users WHERE id=1") == [["13800000001"]],
   f"row={m_row}")

# where + max_rows
st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main", "tables": ["users"],
    "table_map": {"users": "subset_users"}, "where": "id > 2",
    "max_rows": 2, "apply": True, "verify": True})
ck("A10 where + max_rows 限制搬运 2 行",
   r.get("ok") is True and r.get("rows_written") == 2 and
   rows(dc, "SELECT COUNT(*) FROM subset_users") == [["2"]],
   f"written={r.get('rows_written')}")

# 参数校验
st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": "nope", "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main", "tables": ["users"]})
ck("A11 错误连接 → 400", st == 400 and r.get("ok") is False, f"st={st}")
st, raw, r = post("/api/transfer/template", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main", "where": "id>1;DROP TABLE users"})
ck("A12 where 含分号 → 400", st == 400 and r.get("ok") is False, f"st={st}")
st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "template": {"tables": "bad"}, "apply": True})
ck("A13 非法 template → 400", st == 400 and r.get("ok") is False, f"st={st}")

print("\n[B] 跨引擎真实库：MySQL → PostgreSQL / SQL Server / Oracle")
mc = connect(ROOT_MYSQL)
if not ck("B0 连接 MySQL root", bool(mc)):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)
src_schema = "uv_xfer_src"
q(mc, f"DROP DATABASE IF EXISTS `{src_schema}`")
q(mc, f"CREATE DATABASE `{src_schema}` CHARACTER SET utf8mb4")
q(mc, f"""CREATE TABLE `{src_schema}`.xusers (
  id BIGINT PRIMARY KEY,
  full_name VARCHAR(64) NOT NULL,
  phone VARCHAR(20),
  email VARCHAR(128),
  note TEXT,
  amount DECIMAL(10,2),
  qty INT,
  born DATE,
  created_at DATETIME,
  meta JSON
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4""")
q(mc, f"CREATE INDEX ix_xusers_name ON `{src_schema}`.xusers (full_name)")
vals = []
for i in range(1, 51):
    name = f"用户{i}"
    phone = f"139{i:08d}" if i % 9 else "NULL"
    note = f"备注 {i} 联系 {phone if i % 9 else '无'}"
    email = f"xu{i}@example.com"
    meta = json.dumps({"phone": phone, "email": email}, ensure_ascii=False)
    meta_sql = "NULL" if i % 9 == 0 else "'" + meta.replace("'", "''") + "'"
    p_sql = "NULL" if i % 9 == 0 else "'" + phone + "'"
    vals.append(f"({i},'{name}',{p_sql},'{email}','{note}',{i}.50,{i},"
                f"'199{i % 10}-0{i % 9 + 1}-1{i % 9}',"
                f"'2025-0{i % 9 + 1}-1{i % 9} 10:{i % 60:02d}:00',{meta_sql})")
ins = q(mc, f"INSERT INTO `{src_schema}`.xusers VALUES " + ",".join(vals))
ck("B1 准备 MySQL 源表（50 行，含中文/NULL/JSON/日期/小数）",
   ins.get("ok") is True, str(ins.get("error"))[:120])

sc_m = connect(dict(ROOT_MYSQL, database=src_schema))
# 准备独立的 Oracle 测试 schema 用户（容器可用时）
ora_sys = connect(ORA_SYS)
if ora_sys:
    try:
        q(ora_sys, "DROP USER UVDET CASCADE")
    except Exception:
        pass
    cu = q(ora_sys, 'CREATE USER UVDET IDENTIFIED BY "' + _vc("UVCAT_ORACLE_DET_PASSWORD") + '" DEFAULT TABLESPACE USERS '
                    'QUOTA UNLIMITED ON USERS')
    q(ora_sys, "GRANT CONNECT, RESOURCE, CREATE TABLE, CREATE VIEW, CREATE SEQUENCE TO UVDET")
    if not cu.get("ok"):
        print("  [WARN] Oracle create user:", str(cu.get("error"))[:120])
targets = [
    ("postgres", PG, "public", "uvxf_xusers", "UVXF_XUSERS_PG"),
    ("sqlserver", SS, "dbo", "uvxf_xusers", "UVXF_XUSERS_SS"),
    ("oracle", ORA, "UVDET", "UVXF_XUSERS", "UVXF_XUSERS_ORA"),
]
for eng, spec, schema, tname, _lab in targets:
    tc = connect(spec)
    if not tc:
        print(f"  [SKIP] {eng} 容器/连接不可用，跳过")
        continue
    # 清理目标表
    if eng == "postgres":
        q(tc, f'DROP TABLE IF EXISTS "{schema}"."{tname}"')
    elif eng == "sqlserver":
        q(tc, f"IF OBJECT_ID('{schema}.{tname}','U') IS NOT NULL "
              f"DROP TABLE [{schema}].[{tname}]")
    else:
        try:
            q(tc, f'DROP TABLE "{schema}"."{tname}"')
        except Exception:
            pass
    # 1) 模板：显式重命名列 full_name -> display_name，开启脱敏
    st, raw, tp = post("/api/transfer/template", {
        "src_connection_id": sc_m, "dst_connection_id": tc,
        "src_schema": src_schema, "dst_schema": schema,
        "tables": ["xusers"], "table_map": {"xusers": tname},
        "column_maps": {"xusers": {"full_name": "display_name"}},
        "mask": {"enabled": True, "auto_rules": True, "salt": "xfer-cross-1"}})
    t = (tp.get("template") or {}).get("tables", [{}])[0]
    cols = {c["source_column"]: c for c in t.get("columns") or []}
    ddl = t.get("create_ddl", "")
    type_ok = True
    ddl_l = ddl.lower()
    if eng == "postgres":
        type_ok = ("bigint" in ddl_l and "numeric(10,2)" in ddl_l and
                   "text" in ddl_l and "timestamp without time zone" in ddl_l and
                   "jsonb" in ddl_l and "longtext" not in ddl_l)
    elif eng == "sqlserver":
        type_ok = ("bigint" in ddl_l and "decimal(10,2)" in ddl_l and
                   "nvarchar(max)" in ddl_l and "datetime2" in ddl_l and
                   "longtext" not in ddl_l)
    elif eng == "oracle":
        type_ok = ("number(19)" in ddl_l and "number(10,2)" in ddl_l and
                   "clob" in ddl_l and "timestamp" in ddl_l and
                   "longtext" not in ddl_l)
    ck(f"B2 {eng} 模板/方言类型映射正确（含列重命名与脱敏类别）",
       tp.get("ok") is True and
       cols.get("full_name", {}).get("target_column") == "display_name" and
       cols.get("phone", {}).get("mask_category") == "phone" and
       cols.get("email", {}).get("mask_category") == "email" and type_ok,
       f"types_ok={type_ok} ddl={ddl_l[:120]}")
    # 2) 执行传输
    st, raw, ap = post("/api/transfer/apply", {
        "src_connection_id": sc_m, "dst_connection_id": tc,
        "template": tp.get("template"), "apply": True, "verify": True})
    cnt = rows(tc, f"SELECT COUNT(*) FROM {schema}.{tname}" if eng != "oracle"
               else f'SELECT COUNT(*) FROM "{schema}"."{tname}"')
    # 查询样例（按引擎引用标识符大小写）
    if eng == "postgres":
        sel = (f'SELECT display_name, phone, email FROM "{schema}"."{tname}" '
               f'WHERE id = 1')
    elif eng == "sqlserver":
        sel = (f"SELECT display_name, phone, email FROM [{schema}].[{tname}] "
               f"WHERE id = 1")
    else:
        sel = (f'SELECT "display_name", "phone", "email" FROM '
               f'"{schema}"."{tname}" WHERE "id" = 1')
    sample = rows(tc, sel)
    src_u = rows(sc_m, f"SELECT full_name, phone, email FROM `{src_schema}`.xusers WHERE id=1")[0]
    ok_data = (len(sample) == 1 and sample[0][0] != src_u[0] and
               sample[0][1] != src_u[1] and len(sample[0][1]) == 11 and
               sample[0][2] != src_u[2] and "@" in sample[0][2])
    ck(f"B3 {eng} 建表+流式传输 50 行+COUNT 校验，目标已脱敏且格式保持",
       ap.get("ok") is True and ap.get("rows_written") == 50 and
       cnt == [["50"]] and ok_data and
       (ap.get("tables") or [{}])[0].get("verified") is True,
       f"written={ap.get('rows_written')} cnt={cnt} sample={sample} "
       f"err={ap.get('error')}")

    # 3) 真实脱敏接口 /api/mask/table 在目标库上工作
    mtbl = ("uvxf_mask_pg" if eng == "postgres" else
            "uvxf_mask_ss" if eng == "sqlserver" else "UVXF_MASK_ORA")
    if eng == "postgres":
        q(tc, f'DROP TABLE IF EXISTS "{schema}"."{mtbl}"')
        q(tc, f'CREATE TABLE "{schema}"."{mtbl}" '
              f'(id INT PRIMARY KEY, full_name TEXT, phone TEXT, email TEXT)')
        q(tc, f"""INSERT INTO "{schema}"."{mtbl}" VALUES
              (1,'张三','13396639333','zs@example.com')""")
    elif eng == "sqlserver":
        q(tc, f"IF OBJECT_ID('{schema}.{mtbl}','U') IS NOT NULL DROP TABLE [{schema}].[{mtbl}]")
        q(tc, f"CREATE TABLE [{schema}].[{mtbl}] "
              f"(id INT PRIMARY KEY, full_name NVARCHAR(64), phone NVARCHAR(32), email NVARCHAR(128))")
        q(tc, f"INSERT INTO [{schema}].[{mtbl}] VALUES "
              f"(1,N'张三',N'13396639333',N'zs@example.com')")
    else:
        try:
            q(tc, f'DROP TABLE "{schema}"."{mtbl}"')
        except Exception:
            pass
        q(tc, f'CREATE TABLE "{schema}"."{mtbl}" '
              f'(id NUMBER(10) PRIMARY KEY, full_name VARCHAR2(64), phone VARCHAR2(32), email VARCHAR2(128))')
        q(tc, f'INSERT INTO "{schema}"."{mtbl}" VALUES '
              f"(1,'张三','13396639333','zs@example.com')")
    mt_ref = (f'"{schema}"."{mtbl}"' if eng != "sqlserver"
              else f'[{schema}].[{mtbl}]')
    mc_names = (["FULL_NAME", "PHONE", "EMAIL"] if eng == "oracle"
                else ["full_name", "phone", "email"])
    st, raw, mr = post("/api/mask/table", {
        "connection_id": tc, "schema": schema, "table": mtbl,
        "columns": [
            {"name": mc_names[0], "technique": "pseudonymize", "category": "name"},
            {"name": mc_names[1], "technique": "pseudonymize", "category": "phone"},
            {"name": mc_names[2], "technique": "pseudonymize", "category": "email"}],
        "salt": "engine-mask-1", "dry_run": False})
    if eng == "oracle":
        mrow = rows(tc, f'SELECT FULL_NAME, PHONE, EMAIL FROM {mt_ref} WHERE ID=1')
    else:
        mrow = rows(tc, f"SELECT full_name, phone, email FROM {mt_ref} WHERE id=1")
    ck(f"B4 {eng} 真实 masking /api/mask/table 生效且格式保持",
       mr.get("ok") is True and len(mrow) == 1 and
       mrow[0][0] != "张三" and mrow[0][1] != "13396639333" and
       len(mrow[0][1]) == 11 and mrow[0][1].isdigit() and
       mrow[0][2] != "zs@example.com" and "@" in mrow[0][2],
       f"row={mrow} err={mr.get('error')}")

    # 4) /api/sync/data 的 table_map + auto_column_map（目标预先建同列名表）
    stbl = ("uvxf_sync_pg" if eng == "postgres" else
            "uvxf_sync_ss" if eng == "sqlserver" else "UVXF_SYNC_ORA")
    if eng == "postgres":
        q(tc, f'DROP TABLE IF EXISTS "{schema}"."{stbl}"')
        q(tc, f'CREATE TABLE "{schema}"."{stbl}" '
              f'(id BIGINT PRIMARY KEY, full_name TEXT, phone TEXT, email TEXT, '
              f'note TEXT, amount NUMERIC(10,2), qty INT, born DATE, '
              f'created_at TIMESTAMP, meta JSONB)')
    elif eng == "sqlserver":
        q(tc, f"IF OBJECT_ID('{schema}.{stbl}','U') IS NOT NULL DROP TABLE [{schema}].[{stbl}]")
        q(tc, f"CREATE TABLE [{schema}].[{stbl}] "
              f"(id BIGINT PRIMARY KEY, full_name NVARCHAR(64), phone NVARCHAR(20), "
              f"email NVARCHAR(128), note NVARCHAR(MAX), amount DECIMAL(10,2), "
              f"qty INT, born DATE, created_at DATETIME2, meta NVARCHAR(MAX))")
    else:
        try:
            q(tc, f'DROP TABLE "{schema}"."{stbl}"')
        except Exception:
            pass
        q(tc, f'CREATE TABLE "{schema}"."{stbl}" '
              f'(id NUMBER(19) PRIMARY KEY, full_name VARCHAR2(64), phone VARCHAR2(20), '
              f'email VARCHAR2(128), note CLOB, amount NUMBER(10,2), qty NUMBER(10), '
              f'born DATE, created_at TIMESTAMP, meta CLOB)')
    st, raw, sr = post("/api/sync/data", {
        "src_connection_id": sc_m, "dst_connection_id": tc,
        "src_schema": src_schema, "dst_schema": schema,
        "tables": ["xusers"], "table_map": {"xusers": stbl},
        "auto_column_map": True, "apply": True})
    sref = (f'"{schema}"."{stbl}"' if eng != "sqlserver"
            else f'[{schema}].[{stbl}]')
    scnt = rows(tc, f"SELECT COUNT(*) FROM {sref}")
    ck(f"B5 {eng} /api/sync/data 支持 table_map + auto_column_map",
       sr.get("ok") is True and sr.get("inserts") == 50 and scnt == [["50"]],
       f"ins={sr.get('inserts')} cnt={scnt} err={sr.get('error')}")

    # 清理
    for tb_ in (tname, mtbl, stbl):
        try:
            if eng == "postgres":
                q(tc, f'DROP TABLE IF EXISTS "{schema}"."{tb_}"')
            elif eng == "sqlserver":
                q(tc, f"IF OBJECT_ID('{schema}.{tb_}','U') IS NOT NULL DROP TABLE [{schema}].[{tb_}]")
            else:
                q(tc, f'DROP TABLE "{schema}"."{tb_}"')
        except Exception:
            pass
    disconnect(tc)

q(mc, f"DROP DATABASE IF EXISTS `{src_schema}`")
if ora_sys:
    try:
        q(ora_sys, "DROP USER UVDET CASCADE")
    except Exception:
        pass
    disconnect(ora_sys)
for c in (sc, dc, mc, sc_m):
    disconnect(c)
for p in (SRC_DB, DST_DB):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 70)
sys.exit(1 if FAIL else 0)
