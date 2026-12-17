#!/usr/bin/env python3
"""外键 / 约束设计器验收

在 /api/alter/table 与 /api/alter/table/preview 的 plan 上新增：
  add_foreign_keys / drop_foreign_keys
  add_constraints (primary_key / unique / check) / drop_constraints
覆盖：

MySQL（主）：
  C1 外键预览 + 应用 + 元数据可见 + 非法引用被拒 + 删除外键恢复
  C2 UNIQUE 约束：重复值预检拒绝、添加、重复插入被拒、drop_constraints 删除
  C3 CHECK 约束：表达式校验、非法值被拒、drop_constraints 删除
  C4 PRIMARY KEY（复合主键）：添加、重复主键被拒、删除
  C5 校验：列不存在 / ref_columns 数量不符 / 非法 on_delete / 重复外键 /
     外键不存在 / 未知 kind / 缺少 columns / 缺少 expression / 约束名重复 /
     表已有主键 / 空名称 / 非字符串数组
PostgreSQL：外键 + unique + check 添加与删除
SQLite：约束操作返回 UNSUPPORTED
SQL Server / Oracle（有容器时）：外键 + check 添加/删除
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
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_cons_test.db"}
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


def alter(cid, schema, table, plan, preview=False):
    path = "/api/alter/table/preview" if preview else "/api/alter/table"
    return post(path, {"connection_id": cid, "schema": schema,
                       "table": table, "plan": plan})[2]


def actions(r):
    return [s.get("action") for s in r.get("steps", [])]


def sqls(r):
    return "\n".join(s.get("sql", "") for s in r.get("steps", []))


def fk_names(cid, schema, table):
    r = get(f"/api/meta/foreign_keys?connection_id={cid}&schema={schema}"
            f"&table={table}")[2]
    return [x.get("name") for x in r.get("foreign_keys", [])]


def index_names(cid, schema, table):
    r = get(f"/api/meta/indexes?connection_id={cid}&schema={schema}"
            f"&table={table}")[2]
    return [x.get("name") for x in r.get("indexes", [])]


def teardown(cid, drops=()):
    if cid:
        for sql in drops:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("外键 / 约束设计器验收")
print("=" * 66)

# ---------------- MySQL ----------------
print("\n[M] MySQL 外键 / UNIQUE / CHECK / PRIMARY KEY")
st, raw, c = post("/api/connect", MYSQL)
if not check("M0 连接 MySQL", c.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = c["connection_id"]
S, T, P, N = "uvcat_test", "uv_con_child", "uv_con_parent", "uv_con_nopk"
for sql in [f"DROP TABLE IF EXISTS {S}.{T}", f"DROP TABLE IF EXISTS {S}.{P}",
            f"DROP TABLE IF EXISTS {S}.{N}",
            f"CREATE TABLE {S}.{P} (id INT PRIMARY KEY, code VARCHAR(16) UNIQUE)",
            f"CREATE TABLE {S}.{T} (id INT PRIMARY KEY, pid INT NULL, score INT, code VARCHAR(16))",
            f"CREATE TABLE {S}.{N} (a INT, b INT)",
            f"INSERT INTO {S}.{P} VALUES (1,'p1'),(2,'p2')",
            f"INSERT INTO {S}.{T} VALUES (1,1,10,'c1'),(2,2,20,'c2')"]:
    q(cid, sql)

# C1 外键
FK = {"name": "fk_child_parent", "columns": ["pid"],
      "ref_table": P, "ref_columns": ["id"],
      "on_delete": "SET NULL", "on_update": "CASCADE"}
r = alter(cid, S, T, {"add_foreign_keys": [FK]}, preview=True)
check("C1 外键预览 action=add_foreign_key 且 SQL 含 CONSTRAINT/FOREIGN KEY/ON UPDATE CASCADE/ON DELETE SET NULL",
      r.get("ok") is True and actions(r) == ["add_foreign_key"] and
      "CONSTRAINT `fk_child_parent` FOREIGN KEY (`pid`)" in sqls(r) and
      "REFERENCES `uvcat_test`.`uv_con_parent` (`id`)" in sqls(r) and
      "ON UPDATE CASCADE" in sqls(r) and "ON DELETE SET NULL" in sqls(r),
      raw[:240])
check("C1 预览不落库", fk_names(cid, S, T) == [], str(fk_names(cid, S, T)))
r = alter(cid, S, T, {"add_foreign_keys": [FK]})
check("C1 应用外键 ok", r.get("ok") is True and actions(r) == ["add_foreign_key"],
      str(r)[:260])
check("C1 元数据可见 fk_child_parent", fk_names(cid, S, T) == ["fk_child_parent"],
      str(fk_names(cid, S, T)))
bad = q(cid, f"INSERT INTO {S}.{T} VALUES (3,999,5,'c3')")
check("C1 非法外键引用被拒绝", bad.get("ok") is False,
      str(bad.get("error", ""))[:160])
good = q(cid, f"INSERT INTO {S}.{T} VALUES (4,1,5,'c4')")
check("C1 合法外键引用可插入", good.get("ok") is True, str(good)[:160])

r = alter(cid, S, T, {"drop_foreign_keys": ["fk_child_parent"]}, preview=True)
check("C1 删外键预览 DROP FOREIGN KEY", r.get("ok") is True and
      actions(r) == ["drop_foreign_key"] and
      "DROP FOREIGN KEY `fk_child_parent`" in sqls(r), raw[:220])
r = alter(cid, S, T, {"drop_foreign_keys": ["fk_child_parent"]})
check("C1 删除外键生效且元数据清空",
      r.get("ok") is True and fk_names(cid, S, T) == [], raw[:220])
bad = q(cid, f"INSERT INTO {S}.{T} VALUES (5,888,5,'c5')")
check("C1 删外键后不再校验引用",
      bad.get("ok") is True, str(bad)[:160])
q(cid, f"DELETE FROM {S}.{T} WHERE id=5")

# C2 UNIQUE
q(cid, f"UPDATE {S}.{T} SET code='dup' WHERE id IN (1,2)")
r = alter(cid, S, T, {"add_constraints": [
    {"kind": "unique", "name": "uq_child_code", "columns": ["code"]}]})
check("C2 列上已有重复值 → 预检拒绝",
      r.get("ok") is False and "重复值" in r.get("error", ""), str(r)[:220])
q(cid, f"UPDATE {S}.{T} SET code='c1' WHERE id=1")
q(cid, f"UPDATE {S}.{T} SET code='c2' WHERE id=2")
r = alter(cid, S, T, {"add_constraints": [
    {"kind": "unique", "name": "uq_child_code", "columns": ["code"]}]},
    preview=True)
check("C2 UNIQUE 预览 action=add_unique",
      r.get("ok") is True and actions(r) == ["add_unique"] and
      "UNIQUE (`code`)" in sqls(r), raw[:220])
r = alter(cid, S, T, {"add_constraints": [
    {"kind": "unique", "name": "uq_child_code", "columns": ["code"]}]})
check("C2 添加 UNIQUE 约束成功",
      r.get("ok") is True and "uq_child_code" in index_names(cid, S, T),
      str(r)[:220])
dup = q(cid, f"INSERT INTO {S}.{T} VALUES (6,1,5,'c1')")
check("C2 重复值插入被拒绝", dup.get("ok") is False, str(dup.get("error", ""))[:160])
r = alter(cid, S, T, {"drop_constraints": ["uq_child_code"]})
check("C2 drop_constraints 删除唯一约束（DROP INDEX）",
      r.get("ok") is True and actions(r) == ["drop_index"] and
      "uq_child_code" not in index_names(cid, S, T), raw[:240])
dup2 = q(cid, f"INSERT INTO {S}.{T} VALUES (6,1,5,'c1')")
check("C2 删唯一约束后重复值可插入", dup2.get("ok") is True, str(dup2)[:160])
q(cid, f"DELETE FROM {S}.{T} WHERE id=6")

# C3 CHECK
r = alter(cid, S, T, {"add_constraints": [
    {"kind": "check", "name": "chk_score", "expression": "score >= 0"}]},
    preview=True)
check("C3 CHECK 预览 action=add_check",
      r.get("ok") is True and actions(r) == ["add_check"] and
      "CONSTRAINT `chk_score` CHECK (score >= 0)" in sqls(r), raw[:220])
r = alter(cid, S, T, {"add_constraints": [
    {"kind": "check", "name": "chk_score", "expression": "score >= 0"}]})
check("C3 添加 CHECK 成功", r.get("ok") is True, raw[:220])
neg = q(cid, f"INSERT INTO {S}.{T} VALUES (7,1,-1,'c7')")
check("C3 违反 CHECK 的插入被拒绝", neg.get("ok") is False,
      str(neg.get("error", ""))[:160])
r = alter(cid, S, T, {"drop_constraints": ["chk_score"]})
check("C3 drop_constraints 删除 CHECK（DROP CHECK）",
      r.get("ok") is True and actions(r) == ["drop_check"] and
      "DROP CHECK `chk_score`" in sqls(r), raw[:240])
neg2 = q(cid, f"INSERT INTO {S}.{T} VALUES (8,1,-1,'c8')")
check("C3 删 CHECK 后负分可插入", neg2.get("ok") is True, str(neg2)[:160])
q(cid, f"DELETE FROM {S}.{T} WHERE id=8")

# C4 PRIMARY KEY
q(cid, f"INSERT INTO {S}.{N} VALUES (1,1),(1,2)")
r = alter(cid, S, N, {"add_constraints": [
    {"kind": "primary_key", "name": "pk_ab", "columns": ["a", "b"]}]},
    preview=True)
check("C4 复合主键预览 action=add_primary_key",
      r.get("ok") is True and actions(r) == ["add_primary_key"] and
      "ADD PRIMARY KEY (`a`, `b`)" in sqls(r), raw[:220])
r = alter(cid, S, N, {"add_constraints": [
    {"kind": "primary_key", "name": "pk_ab", "columns": ["a", "b"]}]})
check("C4 添加复合主键成功", r.get("ok") is True, raw[:240])
r2 = alter(cid, S, N, {"add_constraints": [
    {"kind": "primary_key", "name": "pk_ab2", "columns": ["a"]}]})
check("C4 表已有主键再加主键被拒",
      r2.get("ok") is False and "已有主键" in r2.get("error", ""), str(r2)[:220])
dup = q(cid, f"INSERT INTO {S}.{N} VALUES (1,1)")
check("C4 重复主键插入被拒", dup.get("ok") is False,
      str(dup.get("error", ""))[:160])
r = alter(cid, S, N, {"drop_constraints": ["PRIMARY"]})
check("C4 drop_constraints 删除主键（DROP PRIMARY KEY）",
      r.get("ok") is True and actions(r) == ["drop_primary_key"] and
      "DROP PRIMARY KEY" in sqls(r), raw[:240])
dup2 = q(cid, f"INSERT INTO {S}.{N} VALUES (2,2)")
check("C4 删主键后可插入", dup2.get("ok") is True, str(dup2)[:160])

# C5 校验
print("\n[M] 校验")
cases = [
    ("未知列", {"add_foreign_keys": [{"name": "fk_x", "columns": ["nope"],
        "ref_table": P, "ref_columns": ["id"]}]}, "不存在的列"),
    ("ref_columns 数量不符", {"add_foreign_keys": [{"name": "fk_x",
        "columns": ["pid"], "ref_table": P, "ref_columns": ["id", "code"]}]},
        "数量必须"),
    ("非字符串数组", {"drop_foreign_keys": "fk_x"}, "必须是数组"),
    ("外键不存在", {"drop_foreign_keys": ["no_such_fk"]}, "外键不存在"),
    ("非法 on_delete", {"add_foreign_keys": [{"name": "fk_x",
        "columns": ["pid"], "ref_table": P, "ref_columns": ["id"],
        "on_delete": "BOGUS"}]}, "on_delete 非法"),
    ("外键名重复", {"add_foreign_keys": [{"name": "dup", "columns": ["pid"],
        "ref_table": P, "ref_columns": ["id"]}, {"name": "dup",
        "columns": ["pid"], "ref_table": P, "ref_columns": ["id"]}]}, "重复"),
    ("未知约束类型", {"add_constraints": [{"kind": "trigger", "name": "c",
        "columns": ["pid"]}]}, "未知约束类型"),
    ("约束缺列", {"add_constraints": [{"kind": "unique", "name": "u"}]},
        "需要 columns"),
    ("CHECK 缺表达式", {"add_constraints": [{"kind": "check", "name": "c",
        "expression": "  "}]}, "非空 expression"),
    ("约束引用未知列", {"add_constraints": [{"kind": "unique", "name": "u",
        "columns": ["nope"]}]}, "不存在的列"),
    ("约束名已存在（索引）", {"add_constraints": [{"kind": "unique",
        "name": "PRIMARY", "columns": ["pid"]}]}, "已存在"),
    ("约束空名", {"add_constraints": [{"kind": "unique", "name": "",
        "columns": ["pid"]}]}, "空约束名"),
]
for label, plan, needle in cases:
    r = alter(cid, S, T, plan)
    check(f"C5 {label} → 拒绝并含「{needle}」",
          r.get("ok") is False and needle in r.get("error", ""), str(r)[:200])
bad_json = post("/api/alter/table", {
    "connection_id": cid, "schema": S, "table": T,
    "plan": {"add_constraints": [{"kind": "check", "name": "c",
                                  "columns": "not-array"}]}})
check("C5 add_constraints.columns 非数组 → 400",
      bad_json[0] == 400 and "必须是字符串数组" in bad_json[1], bad_json[1][:180])

teardown(cid, [f"DROP TABLE IF EXISTS {S}.{T}", f"DROP TABLE IF EXISTS {S}.{P}",
               f"DROP TABLE IF EXISTS {S}.{N}"])

# ---------------- PostgreSQL ----------------
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if not check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    print("PASS %d  FAIL %d" % (len(PASS), len(FAIL)))
    sys.exit(1)
pcid = pc["connection_id"]
PS, PT, PP = "public", "uv_pg_child", "uv_pg_parent"
for sql in [f"DROP TABLE IF EXISTS {PS}.{PT}", f"DROP TABLE IF EXISTS {PS}.{PP}",
            f"CREATE TABLE {PS}.{PP} (id INT PRIMARY KEY)",
            f"CREATE TABLE {PS}.{PT} (id INT PRIMARY KEY, pid INT, score INT, code VARCHAR(16))",
            f"INSERT INTO {PS}.{PP} VALUES (1),(2)",
            f"INSERT INTO {PS}.{PT} VALUES (1,1,10,'c1'),(2,2,20,'c2')"]:
    q(pcid, sql)
r = alter(pcid, PS, PT, {"add_foreign_keys": [{"name": "fk_pg_child",
    "columns": ["pid"], "ref_table": PP, "ref_columns": ["id"],
    "on_delete": "CASCADE"}]})
check("P1 添加外键（ADD CONSTRAINT ... REFERENCES）",
      r.get("ok") is True and "ADD CONSTRAINT \"fk_pg_child\" FOREIGN KEY" in sqls(r)
      and fk_names(pcid, PS, PT) == ["fk_pg_child"], str(r)[:260])
bad = q(pcid, f"INSERT INTO {PS}.{PT} VALUES (3,99,1,'c3')")
check("P1 非法外键引用被拒", bad.get("ok") is False, str(bad.get("error", ""))[:160])
r = alter(pcid, PS, PT, {"add_constraints": [
    {"kind": "unique", "name": "uq_pg_code", "columns": ["code"]},
    {"kind": "check", "name": "chk_pg_score", "expression": "score >= 0"}]})
check("P1 添加 UNIQUE + CHECK",
      r.get("ok") is True and actions(r) == ["add_unique", "add_check"],
      str(r)[:260])
neg = q(pcid, f"INSERT INTO {PS}.{PT} VALUES (4,1,-5,'c4')")
check("P1 CHECK 生效", neg.get("ok") is False, str(neg.get("error", ""))[:160])
r = alter(pcid, PS, PT, {"drop_foreign_keys": ["fk_pg_child"],
                         "drop_constraints": ["uq_pg_code", "chk_pg_score"]})
check("P1 删除外键/UNIQUE/CHECK",
      r.get("ok") is True and actions(r) ==
      ["drop_foreign_key", "drop_constraint", "drop_constraint"] and
      fk_names(pcid, PS, PT) == [], str(r)[:300])
ok_ins = q(pcid, f"INSERT INTO {PS}.{PT} VALUES (5,77,-5,'c5')")
check("P1 删除约束后均可插入", ok_ins.get("ok") is True, str(ok_ins)[:180])
teardown(pcid, [f"DROP TABLE IF EXISTS {PS}.{PT}", f"DROP TABLE IF EXISTS {PS}.{PP}"])

# ---------------- SQLite ----------------
print("\n[S] SQLite")
st, raw, sc = post("/api/connect", SQLITE)
if check("S0 连接 SQLite", sc.get("ok") is True, raw[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_sq_child")
    q(scid, "DROP TABLE IF EXISTS uv_sq_parent")
    q(scid, "CREATE TABLE uv_sq_parent (id INTEGER PRIMARY KEY)")
    q(scid, "CREATE TABLE uv_sq_child (id INTEGER PRIMARY KEY, pid INTEGER)")
    r = alter(scid, "main", "uv_sq_child", {"add_foreign_keys": [
        {"name": "fk_sq", "columns": ["pid"], "ref_table": "uv_sq_parent",
         "ref_columns": ["id"]}]})
    check("S1 SQLite 约束操作 → UNSUPPORTED",
          r.get("ok") is False and r.get("code") == "UNSUPPORTED" and
          "SQLite" in r.get("error", ""), str(r)[:220])
    r = alter(scid, "main", "uv_sq_child", {"add_constraints": [
        {"kind": "unique", "name": "uq_sq", "columns": ["pid"]}]})
    check("S1 SQLite add_constraints → UNSUPPORTED",
          r.get("ok") is False and r.get("code") == "UNSUPPORTED", str(r)[:200])
    teardown(scid, ["DROP TABLE IF EXISTS uv_sq_child",
                    "DROP TABLE IF EXISTS uv_sq_parent"])

# ---------------- SQL Server / Oracle ----------------
for tag, spec, schema, ptab, ctab in [
    ("SS", SQLSERVER, "dbo", "uv_c_pt_ss", "uv_c_ct_ss"),
    ("OR", ORACLE, "SYSTEM", "UV_C_PT_OR", "UV_C_CT_OR"),
]:
    print(f"\n[{tag}] {'SQL Server' if tag == 'SS' else 'Oracle'}")
    st, raw, cc = post("/api/connect", spec)
    if not cc.get("ok"):
        print(f"  [SKIP] {tag} 连接失败（容器未启动）")
        continue
    ccid = cc["connection_id"]
    q(ccid, f"DROP TABLE {schema}.{ctab}")
    q(ccid, f"DROP TABLE {schema}.{ptab}")
    q(ccid, f"CREATE TABLE {schema}.{ptab} (id INT PRIMARY KEY)")
    q(ccid, f"CREATE TABLE {schema}.{ctab} (id INT PRIMARY KEY, pid INT NULL, score INT)")
    q(ccid, f"INSERT INTO {schema}.{ptab} VALUES (1)")
    q(ccid, f"INSERT INTO {schema}.{ctab} VALUES (1,1,10)")
    fkname = f"fk_c_{tag.lower()}"
    chkname = f"chk_c_{tag.lower()}"
    fkcol = "id" if tag == "SS" else "ID"
    pcols = ["id"] if tag == "SS" else ["ID"]
    r = alter(ccid, schema, ctab, {"add_foreign_keys": [{
        "name": fkname, "columns": ["pid"], "ref_table": ptab,
        "ref_columns": [fkcol], "on_delete": "CASCADE"}]})
    check(f"{tag} 添加外键", r.get("ok") is True, str(r)[:260])
    bad = q(ccid, f"INSERT INTO {schema}.{ctab} VALUES (2,99,10)")
    check(f"{tag} 外键约束生效", bad.get("ok") is False,
          str(bad.get("error", ""))[:140])
    r = alter(ccid, schema, ctab, {"add_constraints": [
        {"kind": "check", "name": chkname, "expression": "score >= 0"}]})
    check(f"{tag} 添加 CHECK", r.get("ok") is True, str(r)[:240])
    neg = q(ccid, f"INSERT INTO {schema}.{ctab} VALUES (3,1,-1)")
    check(f"{tag} CHECK 生效", neg.get("ok") is False,
          str(neg.get("error", ""))[:140])
    r = alter(ccid, schema, ctab, {"drop_foreign_keys": [fkname],
                                   "drop_constraints": [chkname]})
    check(f"{tag} 删除外键与 CHECK", r.get("ok") is True, str(r)[:260])
    teardown(ccid, [f"DROP TABLE {schema}.{ctab}", f"DROP TABLE {schema}.{ptab}"])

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
