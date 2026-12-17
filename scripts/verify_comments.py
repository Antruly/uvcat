#!/usr/bin/env python3
"""表 / 列注释修改验收（/api/alter/table 的 table_comment / column_comments）

覆盖：
  MySQL：预览、表注释设置/清空、列注释设置/更新/清空（保留 NOT NULL/DEFAULT）、
         注释列不存在 / 非法类型校验；
  PostgreSQL：COMMENT ON TABLE / COLUMN 设置、更新、清空（IS NULL）；
  SQL Server / Oracle（容器可用时）：extended properties / COMMENT ON 设置与清空；
  SQLite：UNSUPPORTED。
"""
from verify_creds import cred as _vc
import json
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_comments_test.db"}
SQLSERVER = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
             "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
          "database": "ORCLPDB"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], PG["password"], SQLSERVER["password"],
           ORACLE["password"]]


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


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def rows_of(cid, sql):
    r = q(cid, sql)
    return r.get("rows") if r.get("ok") else None


def alter(cid, schema, table, plan, preview=False):
    p = "/api/alter/table/preview" if preview else "/api/alter/table"
    return post(p, {"connection_id": cid, "schema": schema, "table": table,
                    "plan": plan})[2]


def actions(r):
    return [s.get("action") for s in r.get("steps", [])]


def sqls(r):
    return "\n".join(s.get("sql", "") for s in r.get("steps", []))


def table_comment(cid, schema, table):
    r = get(f"/api/meta/tables?connection_id={cid}&schema={schema}")[2]
    for t in r.get("tables", []):
        if t.get("name") == table:
            return t.get("comment")
    return None


def col_comment(cid, schema, table, col):
    r = get(f"/api/meta/columns?connection_id={cid}&schema={schema}&table={table}")[2]
    for c in r.get("columns", []):
        if c.get("name") == col:
            return c.get("comment")
    return None


def teardown(cid, drops=()):
    if cid:
        for sql in drops:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("表 / 列注释修改验收")
print("=" * 66)

# ======================= MySQL =======================
print("\n[M] MySQL")
st, raw, cc = post("/api/connect", MYSQL)
if not check("M0 连接 MySQL", cc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = cc["connection_id"]
S, T = "uvcat_test", "uv_com_t"
for sql in [f"DROP TABLE IF EXISTS {S}.{T}",
            f"CREATE TABLE {S}.{T} (id INT PRIMARY KEY, "
            f"name VARCHAR(32) NOT NULL DEFAULT 'anon', note VARCHAR(32))"]:
    q(cid, sql)
r = alter(cid, S, T, {"table_comment": "用户表"}, preview=True)
check("M1 表注释预览 action=set_table_comment",
      r.get("ok") is True and actions(r) == ["set_table_comment"] and
      "ALTER TABLE `uvcat_test`.`uv_com_t` COMMENT = '用户表'" in sqls(r),
      str(r)[:260])
check("M1 预览不改注释", table_comment(cid, S, T) in ("", None),
      str(table_comment(cid, S, T)))
r = alter(cid, S, T, {"table_comment": "用户表"})
check("M1 设置表注释生效",
      r.get("ok") is True and table_comment(cid, S, T) == "用户表",
      str(r)[:220] + " " + str(table_comment(cid, S, T)))
r = alter(cid, S, T, {"column_comments": [
    {"name": "name", "comment": "姓名"}]}, preview=True)
check("M1 列注释预览 action=set_column_comment",
      r.get("ok") is True and actions(r) == ["set_column_comment"] and
      "MODIFY COLUMN `name` varchar(32) NOT NULL DEFAULT 'anon' COMMENT '姓名'"
      in sqls(r), str(r)[:300])
r = alter(cid, S, T, {"column_comments": [
    {"name": "name", "comment": "姓名"},
    {"name": "note", "comment": "备注"}]})
check("M1 设置多列注释生效",
      r.get("ok") is True and col_comment(cid, S, T, "name") == "姓名" and
      col_comment(cid, S, T, "note") == "备注",
      str(r)[:220] + " " + str(col_comment(cid, S, T, "name")))
q(cid, f"INSERT INTO {S}.{T} (id) VALUES (1)")
got = rows_of(cid, f"SELECT name FROM {S}.{T} WHERE id=1")
check("M1 设置列注释后 DEFAULT/约束保留（默认 anon）",
      got == [["anon"]], str(got))
r = alter(cid, S, T, {"column_comments": [
    {"name": "name", "comment": "新姓名"}]})
check("M2 更新列注释",
      r.get("ok") is True and col_comment(cid, S, T, "name") == "新姓名",
      str(r)[:200] + " " + str(col_comment(cid, S, T, "name")))
r = alter(cid, S, T, {"column_comments": [{"name": "name", "comment": ""}]})
check("M2 清空列注释",
      r.get("ok") is True and (col_comment(cid, S, T, "name") or "") == "",
      str(r)[:200] + " " + str(col_comment(cid, S, T, "name")))
r = alter(cid, S, T, {"table_comment": ""})
check("M2 清空表注释",
      r.get("ok") is True and (table_comment(cid, S, T) or "") == "",
      str(r)[:200] + " " + str(table_comment(cid, S, T)))

r = alter(cid, S, T, {"column_comments": [
    {"name": "no_such_col", "comment": "x"}]})
check("M3 列不存在 → invalid_plan",
      r.get("ok") is False and "列不存在" in r.get("error", ""), str(r)[:200])
r = alter(cid, S, T, {"column_comments": [
    {"name": "name", "comment": "a"}, {"name": "name", "comment": "b"}]})
check("M3 重复列注释 → invalid_plan",
      r.get("ok") is False and "重复" in r.get("error", ""), str(r)[:200])
st, raw, r = post("/api/alter/table", {
    "connection_id": cid, "schema": S, "table": T,
    "plan": {"table_comment": 123}})
check("M3 table_comment 非字符串 → 400",
      st == 400 and "table_comment" in raw, raw[:180])
teardown(cid, [f"DROP TABLE IF EXISTS {S}.{T}"])

# ======================= PostgreSQL =======================
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    PS, PT = "public", "uv_com_pg"
    q(pcid, f"DROP TABLE IF EXISTS {PS}.{PT}")
    q(pcid, f"CREATE TABLE {PS}.{PT} (id int PRIMARY KEY, name text, note text)")
    r = alter(pcid, PS, PT, {"table_comment": "PG表", "column_comments": [
        {"name": "name", "comment": "名字"}]})
    tc = rows_of(pcid, f"SELECT obj_description('{PS}.{PT}'::regclass, 'pg_class')")
    cc1 = rows_of(pcid, f"SELECT col_description('{PS}.{PT}'::regclass, 2)")
    check("P1 PG 表/列注释设置生效",
          r.get("ok") is True and tc == [["PG表"]] and cc1 == [["名字"]],
          str(r)[:220] + " " + str(tc) + " " + str(cc1))
    r = alter(pcid, PS, PT, {"column_comments": [{"name": "name", "comment": ""}]})
    cc2 = rows_of(pcid, f"SELECT col_description('{PS}.{PT}'::regclass, 2)")
    check("P1 PG 清空列注释（IS NULL）",
          r.get("ok") is True and cc2 == [["\\N"]],
          str(r)[:200] + " " + str(cc2))
    r = alter(pcid, PS, PT, {"table_comment": ""})
    tc2 = rows_of(pcid, f"SELECT obj_description('{PS}.{PT}'::regclass, 'pg_class')")
    check("P1 PG 清空表注释（IS NULL）",
          r.get("ok") is True and tc2 == [["\\N"]],
          str(r)[:200] + " " + str(tc2))
    teardown(pcid, [f"DROP TABLE IF EXISTS {PS}.{PT}"])

# ======================= SQLite =======================
print("\n[S] SQLite")
st, raw, sc = post("/api/connect", SQLITE)
if check("S0 连接 SQLite", sc.get("ok") is True, raw[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_com_sq")
    q(scid, "CREATE TABLE uv_com_sq (id INTEGER PRIMARY KEY)")
    r = alter(scid, "main", "uv_com_sq", {"table_comment": "x"})
    check("S1 SQLite 注释 → UNSUPPORTED",
          r.get("ok") is False and r.get("code") == "UNSUPPORTED", str(r)[:200])
    teardown(scid, ["DROP TABLE IF EXISTS uv_com_sq"])

# ======================= SQL Server / Oracle =======================
for tag, spec, schema, table, tcol in [
    ("SS", SQLSERVER, "dbo", "uv_com_ss", "uv_com_ss"),
    ("OR", ORACLE, "SYSTEM", "UV_COM_OR", "UV_COM_OR")]:
    print(f"\n[{tag}] {'SQL Server' if tag == 'SS' else 'Oracle'}")
    cc = post("/api/connect", spec)[2]
    if not cc.get("ok"):
        print(f"  [SKIP] {tag} 连接失败（容器未启动）")
        continue
    ocid = cc["connection_id"]
    q(ocid, f"DROP TABLE {schema}.{table}")
    q(ocid, f"CREATE TABLE {schema}.{table} (id INT PRIMARY KEY, "
            f"name VARCHAR(32))")
    colname = "name" if tag == "SS" else "NAME"
    r = alter(ocid, schema, table, {
        "table_comment": "测试表", "column_comments": [
            {"name": colname, "comment": "姓名"}]})
    if tag == "SS":
        tc = rows_of(ocid, "SELECT CONVERT(NVARCHAR(100), ep.value) FROM "
                           "sys.extended_properties ep JOIN sys.objects o "
                           "ON o.object_id=ep.major_id JOIN sys.schemas s "
                           "ON s.schema_id=o.schema_id WHERE ep.class=1 "
                           "AND ep.name=N'MS_Description' AND ep.minor_id=0 "
                           "AND o.name=N'uv_com_ss'")
        cc1 = rows_of(ocid, "SELECT CONVERT(NVARCHAR(100), ep.value) FROM "
                            "sys.extended_properties ep JOIN sys.objects o "
                            "ON o.object_id=ep.major_id JOIN sys.schemas s "
                            "ON s.schema_id=o.schema_id JOIN sys.columns c "
                            "ON c.object_id=ep.major_id AND c.column_id=ep.minor_id "
                            "WHERE ep.class=1 AND ep.name=N'MS_Description' "
                            "AND o.name=N'uv_com_ss' AND c.name=N'name'")
    else:
        tc = rows_of(ocid, "SELECT comments FROM user_tab_comments "
                           "WHERE table_name='UV_COM_OR'")
        cc1 = rows_of(ocid, "SELECT comments FROM user_col_comments "
                            "WHERE table_name='UV_COM_OR' AND column_name='NAME'")
    check(f"{tag} 设置表/列注释生效",
          r.get("ok") is True and tc == [["测试表"]] and cc1 == [["姓名"]],
          str(r)[:240] + " " + str(tc) + " " + str(cc1))
    r = alter(ocid, schema, table, {
        "table_comment": "", "column_comments": [
            {"name": colname, "comment": ""}]})
    if tag == "SS":
        cnt = rows_of(ocid, "SELECT COUNT(*) FROM sys.extended_properties ep "
                             "JOIN sys.objects o ON o.object_id=ep.major_id "
                             "WHERE ep.class=1 AND ep.name=N'MS_Description' "
                             "AND o.name=N'uv_com_ss'")
    else:
        tc2 = rows_of(ocid, "SELECT comments FROM user_tab_comments "
                            "WHERE table_name='UV_COM_OR'")
        cc2 = rows_of(ocid, "SELECT comments FROM user_col_comments "
                            "WHERE table_name='UV_COM_OR' AND column_name='NAME'")
    check(f"{tag} 清空表/列注释",
          r.get("ok") is True and
          ((cnt == [["0"]]) if tag == "SS"
           else (tc2 in ([["\\N"]], [[""]]) and cc2 in ([["\\N"]], [[""]]))),
          str(r)[:200] + " " + str(tc2 if tag != "SS" else cnt))
    teardown(ocid, [f"DROP TABLE {schema}.{table}"])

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
