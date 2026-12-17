#!/usr/bin/env python3
"""改表（ALTER 设计器）验收 —— 五个后端各跑一遍：

   加列 → 断言数据还在 → 改类型 → 断言类型变了 → 加索引 → 断言索引列表里有
   → 删列 → 断言列没了

 SQLite 的改类型不在 rebuild 模式下必须回 UNSUPPORTED；SQL Server 的
 IDENTITY 加列、SQLite 无默认值的 NOT NULL 加列同样回 UNSUPPORTED。
 所有 UNSUPPORTED 错误串必须含后端名。

 依赖（与全量验收一致）：
   - uvcat 已启动：build/uvcat --data-dir build/data（127.0.0.1:8730）
   - MySQL 127.0.0.1:3306 dev/***，库 uvcat_test
   - PostgreSQL 127.0.0.1:5432 dev/<见 verify_pg>，库 uvcat_pg
   - SQL Server / Oracle 容器（不在时该后端 SKIP，不计 PASS）
   - SQLite：脚本自建 /tmp/uvcat_alter_test.db
"""
from verify_creds import cred as _vc
import json
import os
import subprocess
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
PASS, FAIL, SKIP = [], [], []

PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
MSSQL = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
         "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}


# --------------------------------------------------------------------------
# HTTP 辅助
# --------------------------------------------------------------------------

def post(path, payload):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        try:
            return json.loads(e.read().decode("utf-8"))
        except Exception:
            return {"ok": False, "error": f"HTTP {e.code}"}


def get(path):
    with urllib.request.urlopen(API + path, timeout=120) as r:
        return json.loads(r.read().decode("utf-8"))


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))


def skip(label, reason):
    SKIP.append(f"{label}（{reason}）")
    print(f"  [SKIP] {label}  {reason}")


def q(conn, sql, params=None):
    p = {"connection_id": conn, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


def columns(conn, schema, table):
    r = get(f"/api/meta/columns?connection_id={conn}&schema={schema}&table={table}")
    return {c["name"]: c for c in r.get("columns", [])}


def index_names(conn, schema, table):
    r = get(f"/api/meta/indexes?connection_id={conn}&schema={schema}&table={table}")
    return {i["name"] for i in r.get("indexes", [])}


def one_value(conn, sql):
    r = q(conn, sql)
    if r.get("ok") and r.get("rows") and r["rows"][0]:
        return r["rows"][0][0]
    return None


def alter(conn, schema, table, plan, preview=False):
    path = "/api/alter/table/preview" if preview else "/api/alter/table"
    return post(path, {"connection_id": conn, "schema": schema, "table": table,
                       "plan": plan})


def steps_contain(body, needles):
    """preview 返回的 sql 数组里是否包含全部关键片段（大小写不敏感）。"""
    sqls = body.get("sql") or []
    blob = "\n".join(sqls).upper()
    return all(n.upper() in blob for n in needles)


# --------------------------------------------------------------------------
# 通用场景
# --------------------------------------------------------------------------

def ci_get(d, name):
    """按名字大小写不敏感地取字典项（Oracle 把未加引号的列报成大写）。"""
    for k, v in d.items():
        if k.lower() == name.lower():
            return v
    return None


def run_suite(label, conn, schema, table, type_sql, expect_type,
              unsupported_modify=False, rebuild=False, supports_drop=True,
              name_type_needle=None, data_expr=None, data_needle=None):
    """加列 → 数据还在 → 改类型 → 类型变了 → 加索引 → 索引在 → 删列 → 列没了。

    `data_expr` / `data_needle` 由各后端决定怎么查、期望什么值（SQL Server
    经 FreeTDS 的字符集行为不同，只验行数与整数列，不验中文往返）。
    """
    print(f"\n[{label}]")
    # 起始表：id + name + old_col（删列用），插一行数据
    cols = columns(conn, schema, table)
    check(f"{label} pre.columns",
          ci_get(cols, "id") is not None and ci_get(cols, "name") is not None,
          str(sorted(cols)))

    # ---- 1. preview：加列 + 加索引，不落库 ----
    plan = {"add_columns": [{"name": "age", "type": type_sql, "nullable": True,
                             "default": "0"}],
            "add_indexes": [{"name": "idx_age", "columns": ["age"], "unique": False}]}
    r = alter(conn, schema, table, plan, preview=True)
    check(f"{label} preview.ok", r.get("ok") is True, str(r.get("error", ""))[:120])
    check(f"{label} preview.sql[]", isinstance(r.get("sql"), list) and
          len(r["sql"]) == 2, str(r.get("sql"))[:160])
    ids_before = columns(conn, schema, table)
    check(f"{label} preview 未落库", "age" not in ids_before, str(sorted(ids_before)))

    # ---- 2. 加列 ----
    r = alter(conn, schema, table, plan)
    check(f"{label} add_column", r.get("ok") is True, str(r.get("error", ""))[:160])
    cols = columns(conn, schema, table)
    age = ci_get(cols, "age")
    check(f"{label} add_column 列存在",
          age is not None and age["nullable"] in ("YES", "Y"),
          str(age))
    idxs = index_names(conn, schema, table)
    check(f"{label} add_index 已建", "idx_age" in idxs, str(sorted(idxs)))

    # ---- 3. 数据还在 ----
    n = one_value(conn, "SELECT COUNT(*) FROM " + _tbl(label, schema, table))
    check(f"{label} 数据还在", n == "1", f"COUNT={n}")
    if data_expr is None:
        data_expr, data_needle = "name", "张三"
    got = one_value(conn, "SELECT " + data_expr + " FROM " +
                    _tbl(label, schema, table) + " WHERE id = 1")
    check(f"{label} 数据内容未变", got == data_needle, repr(got))

    # ---- 4. 改类型 ----
    mod = {"name": "name", "type": _wide_type(label)}
    if label != "Oracle":
        # Oracle 的 MODIFY 对「已经是 NOT NULL 再写 NOT NULL」会报 ORA-01442；
        # 只给类型即可（不会丢可空性）。其它后端需要显式给出。
        mod["nullable"] = False
    plan = {"modify_columns": [mod]}
    r = alter(conn, schema, table, plan)
    if unsupported_modify and not rebuild:
        check(f"{label} modify → UNSUPPORTED", r.get("ok") is False and
              r.get("code") == "UNSUPPORTED", str(r.get("code")))
        check(f"{label} UNSUPPORTED 含后端名", label.lower() in str(r.get("error", "")).lower(),
              str(r.get("error", ""))[:120])
        # 不支持的用例到此为止：后续删列仍要能跑
        _drop_column_and_index(conn, schema, table, label)
        return
    check(f"{label} modify_column", r.get("ok") is True, str(r.get("error", ""))[:160])
    cols = columns(conn, schema, table)
    # 各后端把同一种类型报成不同写法（varchar / character varying / VARCHAR2），
    # 这里只断言「类型串里出现了目标形状」，具体方言由用例传 needle。
    needle = name_type_needle or expect_type
    ncol = ci_get(cols, "name") or {}
    parts = [ncol.get("column_type", "")]
    # Oracle 的 data_type 只有 VARCHAR2，长度/精度在另一个字段（列元数据里
    # 目前没有单独的 length），接口回的是 column_type。真实长度用
    # all_tab_columns.char_length 复核，避免只看类型名。
    if label == "Oracle":
        length = one_value(conn, "SELECT char_length FROM all_tab_columns "
                                 f"WHERE owner='{schema}' AND table_name='{table}' "
                                 "AND column_name='NAME'")
        parts.append("(" + str(length) + ")")
    got_type = "".join(parts)
    check(f"{label} 类型已变", needle.lower() in got_type.lower(), got_type)

    # ---- 5. 加索引（已在上一步加过；这里再验一次列表） ----
    idxs = index_names(conn, schema, table)
    check(f"{label} 索引列表含 idx_age", "idx_age" in idxs, str(sorted(idxs)))

    # ---- 6. 删列：先删索引（索引依赖 age），再删列 ----
    plan = {"drop_indexes": ["idx_age"]}
    r = alter(conn, schema, table, plan)
    check(f"{label} drop_index", r.get("ok") is True, str(r.get("error", ""))[:160])
    check(f"{label} 索引已删", "idx_age" not in index_names(conn, schema, table))

    if not supports_drop:
        r = alter(conn, schema, table, {"drop_columns": ["age"]})
        check(f"{label} drop_column → UNSUPPORTED", r.get("ok") is False and
              r.get("code") == "UNSUPPORTED", str(r.get("code")))
        check(f"{label} UNSUPPORTED 含后端名", label.lower() in str(r.get("error", "")).lower(),
              str(r.get("error", ""))[:120])
        return

    if label == "SQL Server":
        # SQL Server 把 DEFAULT 存成独立约束，删列前必须先删它 —— 生成器要
        # 自己找出约束名（ADD ... DEFAULT 产生的是自动命名约束）。
        r = alter(conn, schema, table, {"drop_columns": ["age"]})
        check("SQL Server 带 DEFAULT 约束的列可删", r.get("ok") is True,
              str(r.get("error", ""))[:160])
        check("SQL Server 列已删", ci_get(columns(conn, schema, table), "age") is None)
        r = alter(conn, schema, table, {"drop_columns": ["old_col"]})
        check("SQL Server drop_column", r.get("ok") is True, str(r.get("error", ""))[:160])
        check("SQL Server old_col 已删",
              ci_get(columns(conn, schema, table), "old_col") is None)
    else:
        r = alter(conn, schema, table, {"drop_columns": ["age"]})
        check(f"{label} drop_column", r.get("ok") is True, str(r.get("error", ""))[:160])
        check(f"{label} 列已删", ci_get(columns(conn, schema, table), "age") is None)
    n = one_value(conn, "SELECT COUNT(*) FROM " + _tbl(label, schema, table))
    check(f"{label} 删列后数据还在", n == "1", f"COUNT={n}")


def _drop_column_and_index(conn, schema, table, label):
    alter(conn, schema, table, {"drop_indexes": ["idx_age"]})
    r = alter(conn, schema, table, {"drop_columns": ["age"]})
    check(f"{label} 不支持的 modify 之后仍可删列", r.get("ok") is True,
          str(r.get("error", ""))[:160])
    check(f"{label} 列已删", "age" not in columns(conn, schema, table))


def _tbl(label, schema, table):
    if label == "MySQL":
        return f"`{schema}`.`{table}`"
    if label == "PostgreSQL":
        return f'"{schema}"."{table}"'
    if label == "SQL Server":
        return f"[{schema}].[{table}]"
    if label == "Oracle":
        return f'"{schema}"."{table}"'
    return f'"{schema}"."{table}"'


def _wide_type(label):
    if label == "Oracle":
        return "VARCHAR2(200)"
    if label == "SQL Server":
        return "VARCHAR(200)"
    if label == "PostgreSQL":
        return "varchar(200)"
    return "VARCHAR(200)"


# --------------------------------------------------------------------------
# 各后端
# --------------------------------------------------------------------------

def suite_sqlite():
    print("\n" + "=" * 70)
    print("SQLite")
    print("=" * 70)
    db = "/tmp/uvcat_alter_test.db"
    if os.path.exists(db):
        os.remove(db)
    r = post("/api/connect", {"kind": "sqlite", "database": db})
    if not r.get("ok") or not r.get("connection_id"):
        skip("SQLite", "连不上：" + str(r.get("error", ""))[:100])
        return
    check("SQLite 连接", True, r.get("connection_id"))
    conn = r["connection_id"]
    q(conn, "CREATE TABLE users(id INTEGER PRIMARY KEY AUTOINCREMENT, "
            "name TEXT NOT NULL, old_col TEXT)")
    q(conn, "INSERT INTO users(name, old_col) VALUES('张三', 'x')")
    conn_kind = "sqlite"

    # 加列（可空）→ 数据 → 改类型 UNSUPPORTED → 加索引 → 删列
    print("\n[SQLite]")
    plan = {"add_columns": [{"name": "age", "type": "INTEGER", "nullable": True,
                             "default": "0"}],
            "add_indexes": [{"name": "idx_age", "columns": ["age"], "unique": False}]}
    r = alter(conn, "main", "users", plan, preview=True)
    check("SQLite preview.ok", r.get("ok") is True, str(r.get("error", ""))[:120])
    check("SQLite preview 两条 SQL", len(r.get("sql") or []) == 2, str(r.get("sql"))[:160])
    r = alter(conn, "main", "users", plan)
    check("SQLite add_column", r.get("ok") is True, str(r.get("error", ""))[:160])
    check("SQLite add_column 列存在", "age" in columns(conn, "main", "users"))
    check("SQLite add_index 已建", "idx_age" in index_names(conn, "main", "users"))
    check("SQLite 数据还在", one_value(conn, "SELECT COUNT(*) FROM users") == "1")
    check("SQLite 中文未变",
          one_value(conn, "SELECT name FROM users WHERE id=1") == "张三")

    r = alter(conn, "main", "users",
              {"modify_columns": [{"name": "name", "type": "VARCHAR(200)"}]})
    check("SQLite modify → UNSUPPORTED", r.get("ok") is False and
          r.get("code") == "UNSUPPORTED", str(r.get("code")))
    check("SQLite UNSUPPORTED 含后端名", "sqlite" in str(r.get("error", "")).lower(),
          str(r.get("error", ""))[:120])

    # 重建模式：改类型（TEXT → VARCHAR(200)）走临时表
    r = alter(conn, "main", "users",
              {"modify_columns": [{"name": "name", "type": "VARCHAR(200)"}],
               "rebuild": True})
    check("SQLite rebuild modify", r.get("ok") is True, str(r.get("error", ""))[:200])
    check("SQLite rebuild 标记", r.get("rebuilt") is True)
    cols = columns(conn, "main", "users")
    check("SQLite 类型已变", "VARCHAR(200)" in cols.get("name", {}).get("column_type", ""),
          cols.get("name", {}).get("column_type", ""))
    check("SQLite rebuild 后数据还在",
          one_value(conn, "SELECT COUNT(*) FROM users") == "1")
    check("SQLite rebuild 后中文还在",
          one_value(conn, "SELECT name FROM users WHERE id=1") == "张三")
    check("SQLite rebuild 后索引仍在", "idx_age" in index_names(conn, "main", "users"))
    check("SQLite rebuild 后 AUTOINCREMENT 仍可用",
          q(conn, "INSERT INTO users(name) VALUES('李四')").get("ok") is True)
    check("SQLite rebuild 后自增超过原 id",
          one_value(conn, "SELECT id FROM users WHERE name='李四'") == "2")

    # 重建的 preview：临表、数据搬迁、改名都能先看到
    pv = alter(conn, "main", "users",
               {"modify_columns": [{"name": "name", "type": "VARCHAR(300)"}],
                "rebuild": True}, preview=True)
    actions = [x.get("action") for x in (pv.get("steps") or [])]
    # 预览也要能看到重建的每一步（临表 / 搬迁 / 改名 / 索引）
    pv = alter(conn, "main", "users",
               {"modify_columns": [{"name": "name", "type": "VARCHAR(300)"}],
                "rebuild": True}, preview=True)
    actions = [x.get("action") for x in (pv.get("steps") or [])]
    check("SQLite 重建 preview 有临表", steps_contain(pv, ["__uvcat_new"]))
    check("SQLite 重建 preview 有数据搬迁", "copy_data" in actions, str(actions))
    check("SQLite 重建 preview 有改名", "rename_table" in actions, str(actions))
    check("SQLite 重建 preview 标注 rebuilt", pv.get("rebuilt") is True)

    # 删列（3.35+ 原生支持）
    r = alter(conn, "main", "users", {"drop_indexes": ["idx_age"]})
    check("SQLite drop_index", r.get("ok") is True, str(r.get("error", ""))[:160])
    r = alter(conn, "main", "users", {"drop_columns": ["old_col"]})
    check("SQLite drop_column", r.get("ok") is True, str(r.get("error", ""))[:160])
    check("SQLite 列已删", "old_col" not in columns(conn, "main", "users"))

    # 不支持的动作：NOT NULL 无默认值
    r = alter(conn, "main", "users",
              {"add_columns": [{"name": "nn", "type": "INTEGER", "nullable": False}]})
    check("SQLite NOT NULL 无默认值 → UNSUPPORTED", r.get("ok") is False and
          r.get("code") == "UNSUPPORTED", str(r.get("code")))
    check("SQLite NOT NULL UNSUPPORTED 含后端名",
          "sqlite" in str(r.get("error", "")).lower(), str(r.get("error", ""))[:120])

    # 主键列不能删
    r = alter(conn, "main", "users", {"drop_columns": ["id"]})
    check("SQLite 删主键 → UNSUPPORTED", r.get("ok") is False and
          r.get("code") == "UNSUPPORTED", str(r.get("code")))

    # UNIQUE / PRIMARY KEY 的隐式索引（sqlite_autoindex_*）不能用 DROP INDEX
    # 删除。要生成前就识别出来回 UNSUPPORTED，而不是抛一条必然失败的 SQL。
    q(conn, "DROP TABLE IF EXISTS auto_ix")
    q(conn, "CREATE TABLE auto_ix(k TEXT PRIMARY KEY, u TEXT UNIQUE, v INT)")
    auto = [n for n in index_names(conn, "main", "auto_ix")
            if n.startswith("sqlite_autoindex_")]
    check("SQLite 约束自动索引可见", len(auto) >= 1, str(sorted(auto)))
    if auto:
        r = alter(conn, "main", "auto_ix", {"drop_indexes": [auto[0]]})
        check("SQLite 删约束自动索引 → UNSUPPORTED",
              r.get("ok") is False and r.get("code") == "UNSUPPORTED",
              str(r.get("code")))
        check("SQLite 约束自动索引 UNSUPPORTED 含后端名",
              "sqlite" in str(r.get("error", "")).lower(),
              str(r.get("error", ""))[:120])
        check("SQLite 约束自动索引未生成 SQL", not (r.get("sql") or []),
              str(r.get("sql"))[:120])
    q(conn, "DROP TABLE IF EXISTS auto_ix")

    # 只改 nullable/default（不改类型）同样没有 ALTER COLUMN 语法：明说
    # UNSUPPORTED，而不是回一条含糊的「没有产生任何变更」
    r = alter(conn, "main", "users",
              {"modify_columns": [{"name": "name", "nullable": False}]})
    check("SQLite 只改 nullable → UNSUPPORTED", r.get("ok") is False and
          r.get("code") == "UNSUPPORTED" and "rebuild" in str(r.get("error", "")),
          str(r.get("error", ""))[:120])
    check("SQLite 只改 nullable UNSUPPORTED 含后端名",
          "sqlite" in str(r.get("error", "")).lower(), str(r.get("error", ""))[:120])

    # schema 省略（SQLite 默认 main）：preview 里要落到 main，不能拼出 ""."t"
    r = alter(conn, "", "users",
              {"add_columns": [{"name": "probe_schema", "type": "INT"}]},
              preview=True)
    check("SQLite 省略 schema → main", r.get("ok") is True and
          any('"main"."users"' in s for s in (r.get("sql") or [])),
          str(r.get("sql"))[:160])

    # 重建场景的失败回滚：modify 成非法类型，DDL 由 SQLite 拒绝，事务回滚
    before = columns(conn, "main", "users")
    r = alter(conn, "main", "users",
              {"modify_columns": [{"name": "name", "type": "NOPE("}], "rebuild": True})
    # SQL 语法错误在 CREATE TABLE 阶段就失败；原表必须完好
    check("SQLite 重建失败 → ok:false", r.get("ok") is False, str(r.get("code")))
    after = columns(conn, "main", "users")
    check("SQLite 重建失败 → 原表结构未变", before == after)
    check("SQLite 重建失败 → 无残留临时表",
          "users__uvcat_new" not in
          [t["name"] for t in get(f"/api/meta/tables?connection_id={conn}&schema=main").get("tables", [])])
    check("SQLite 重建失败 → 数据仍在",
          one_value(conn, "SELECT COUNT(*) FROM users") == "2")

    # 重建失败后不能把 PRAGMA foreign_keys 留在 OFF（那会让这条会话之后的
    # 写入一直跳过外键检查）。建一对父子表，故意让重建失败，再验证设置已恢复。
    q(conn, "DROP TABLE IF EXISTS fk_child")
    q(conn, "DROP TABLE IF EXISTS fk_parent")
    q(conn, "CREATE TABLE fk_parent(id INTEGER PRIMARY KEY)")
    q(conn, "CREATE TABLE fk_child(id INTEGER PRIMARY KEY, "
            "pid INTEGER REFERENCES fk_parent(id))")
    fk_before = one_value(conn, "PRAGMA foreign_keys")
    r = alter(conn, "main", "fk_child",
              {"modify_columns": [{"name": "pid", "type": "NOPE("}], "rebuild": True})
    check("SQLite 重建失败（外键表）→ ok:false", r.get("ok") is False,
          str(r.get("code")))
    fk_after = one_value(conn, "PRAGMA foreign_keys")
    check("SQLite 重建失败后 foreign_keys 已恢复", fk_after == fk_before,
          f"{fk_before} -> {fk_after}")
    bad = q(conn, "INSERT INTO fk_child(id,pid) VALUES(99,424242)")
    check("SQLite 重建失败后外键仍强制生效", bad.get("ok") is False,
          str(bad.get("error", ""))[:80])

    post("/api/disconnect", {"connection_id": conn})


def suite_mysql():
    print("\n" + "=" * 70)
    print("MySQL")
    print("=" * 70)
    r = post("/api/connect", {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                              "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
                              "database": "uvcat_test"})
    if not r.get("ok") or not r.get("connection_id"):
        # CI 子集没有 MySQL 服务（也就没有 ODBC 驱动）：整后端 SKIP，不计 FAIL
        skip("MySQL", "连不上：" + str(r.get("error", ""))[:100])
        return
    conn = r["connection_id"]
    setup(conn, "`uvcat_test`", "alter_users_mysql")
    run_suite("MySQL", conn, "uvcat_test", "alter_users_mysql", "INT", "varchar(200)")
    # 改类型同时把 nullable 一起给，验证完整 MODIFY 不丢 NOT NULL
    r = alter(conn, "uvcat_test", "alter_users_mysql",
              {"modify_columns": [{"name": "name", "type": "VARCHAR(300)",
                                   "nullable": False}]})
    check("MySQL modify 保留 NOT NULL", r.get("ok") is True and
          columns(conn, "uvcat_test", "alter_users_mysql")["name"]["nullable"] == "NO",
          str(r.get("error", ""))[:120])
    post("/api/disconnect", {"connection_id": conn})


def suite_pg():
    print("\n" + "=" * 70)
    print("PostgreSQL")
    print("=" * 70)
    r = post("/api/connect", PG)
    if not r.get("ok") or not r.get("connection_id"):
        skip("PostgreSQL", "连不上：" + str(r.get("error", ""))[:100])
        return
    check("PostgreSQL 连接", True, r.get("connection_id"))
    conn = r["connection_id"]
    setup(conn, '"public"', "alter_users_pg")
    run_suite("PostgreSQL", conn, "public", "alter_users_pg", "INT", "varchar(200)",
              name_type_needle="varying(200)")
    post("/api/disconnect", {"connection_id": conn})


def setup(conn, tbl, table):
    q(conn, f"DROP TABLE IF EXISTS {tbl}.{table}")
    q(conn, f"CREATE TABLE {tbl}.{table} (id INT PRIMARY KEY, "
            f"name VARCHAR(50) NOT NULL, old_col VARCHAR(20))")
    q(conn, f"INSERT INTO {tbl}.{table}(id, name, old_col) VALUES(1, '张三', 'x')")


def suite_non_sql():
    """非 SQL 后端（Redis / MongoDB）没有表结构：必须回 UNSUPPORTED，
    错误串含后端名，且不能假装生成 SQL。连不上的后端跳过（容器缺失）。"""
    print("\n" + "=" * 70)
    print("非 SQL 后端（UNSUPPORTED）")
    print("=" * 70)
    cases = [
        ("redis", {"kind": "redis", "host": "127.0.0.1", "port": 6379}),
        ("mongodb", {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
                     "database": "uvcat_alter_probe"}),
    ]
    for label, spec in cases:
        r = post("/api/connect", spec)
        if not r.get("ok") or not r.get("connection_id"):
            skip(label, "连不上：" + str(r.get("error", ""))[:100])
            continue
        conn = r["connection_id"]
        r = alter(conn, "x", "t",
                  {"add_columns": [{"name": "a", "type": "INT"}]})
        check(f"{label} alter → UNSUPPORTED",
              r.get("ok") is False and r.get("code") == "UNSUPPORTED",
              str(r.get("code")))
        check(f"{label} UNSUPPORTED 含后端名",
              label in str(r.get("error", "")).lower() or
              label in str(r.get("backend", "")).lower(),
              str(r.get("error", ""))[:120])
        check(f"{label} UNSUPPORTED 不生成 SQL",
              not (r.get("sql") or []), str(r.get("sql"))[:120])
        post("/api/disconnect", {"connection_id": conn})


def probe_container(name):
    try:
        out = subprocess.run(["docker", "inspect", "-f", "{{.State.Running}}", name],
                             capture_output=True, text=True, timeout=20)
    except (OSError, subprocess.TimeoutExpired) as e:
        return str(e)
    if out.returncode == 0 and out.stdout.strip() == "true":
        return None
    return (out.stderr or out.stdout).strip()[:160] or "未运行"


def suite_mssql():
    print("\n" + "=" * 70)
    print("SQL Server")
    print("=" * 70)
    reason = probe_container("uvcat-mssql")
    if reason:
        skip("SQL Server", "容器 uvcat-mssql 不可用：" + reason)
        return
    db = "uvcat_alter_mssql"
    r = post("/api/connect", MSSQL)
    if not r.get("ok"):
        skip("SQL Server", "连接失败：" + str(r.get("error", ""))[:120])
        return
    root = r["connection_id"]
    post("/api/query", {"connection_id": root,
                        "sql": f"IF DB_ID('{db}') IS NULL CREATE DATABASE {db}"})
    post("/api/disconnect", {"connection_id": root})

    r = post("/api/connect", dict(MSSQL, database=db))
    check("SQL Server 连接", r.get("ok") is True, str(r.get("error", ""))[:80])
    conn = r.get("connection_id")
    if not conn:
        return
    q(conn, "DROP TABLE IF EXISTS dbo.alter_users_mssql")
    q(conn, "CREATE TABLE dbo.alter_users_mssql (id INT PRIMARY KEY, "
            "name VARCHAR(50) NOT NULL, old_col VARCHAR(20))")
    q(conn, "INSERT INTO dbo.alter_users_mssql(id, name, old_col) VALUES(1, N'张三', 'x')")
    # FreeTDS 连接把 N'张三' 送进去后读回的是 u674e... 形式：既有测试也按
    # 英文断言（verify_mssql 的中文来自 sqlcmd 直接写入）。这里只验行数与
    # 整数列，不把驱动的字符集行为算到 ALTER 头上。
    run_suite("SQL Server", conn, "dbo", "alter_users_mssql", "INT", "varchar(200)",
              data_expr="id", data_needle="1")

    # 带 DEFAULT 约束的列改类型：ALTER COLUMN 会被 DF__... 约束挡住，生成器
    # 必须先删约束、改列、再把默认值加回去（整组在同一个事务里）。
    q(conn, "DROP TABLE IF EXISTS dbo.alter_def_mssql")
    q(conn, "CREATE TABLE dbo.alter_def_mssql(id INT PRIMARY KEY, age INT DEFAULT 7)")
    q(conn, "INSERT INTO dbo.alter_def_mssql(id) VALUES(1)")
    r = alter(conn, "dbo", "alter_def_mssql",
              {"modify_columns": [{"name": "age", "type": "BIGINT"}]})
    check("SQL Server 带 DEFAULT 的列可改类型", r.get("ok") is True,
          str(r.get("error", ""))[:200])
    age = ci_get(columns(conn, "dbo", "alter_def_mssql"), "age") or {}
    check("SQL Server 改后类型已变", "bigint" in age.get("column_type", "").lower(),
          age.get("column_type", ""))
    check("SQL Server 改后默认值保留", "7" in str(age.get("default", "")),
          str(age.get("default")))
    check("SQL Server 改后数据还在",
          one_value(conn, "SELECT age FROM dbo.alter_def_mssql WHERE id=1") == "7")

    # 空表加 NOT NULL 列不需要 DEFAULT（SQL Server 允许）；非空表才拒绝。
    q(conn, "DROP TABLE IF EXISTS dbo.alter_empty_mssql")
    q(conn, "CREATE TABLE dbo.alter_empty_mssql(id INT PRIMARY KEY)")
    r = alter(conn, "dbo", "alter_empty_mssql",
              {"add_columns": [{"name": "nn", "type": "INT", "nullable": False}]})
    check("SQL Server 空表可加 NOT NULL 列", r.get("ok") is True,
          str(r.get("error", ""))[:160])
    q(conn, "INSERT INTO dbo.alter_empty_mssql(id, nn) VALUES(1, 0)")
    r = alter(conn, "dbo", "alter_empty_mssql",
              {"add_columns": [{"name": "nn2", "type": "INT", "nullable": False}]},
              preview=True)
    check("SQL Server 非空表 NOT NULL 无默认 → invalid_plan",
          r.get("ok") is False and r.get("code") == "invalid_plan" and
          "default" in str(r.get("error", "")),
          str(r.get("error", ""))[:120])
    q(conn, "DROP TABLE IF EXISTS dbo.alter_empty_mssql")
    post("/api/disconnect", {"connection_id": conn})


def suite_oracle():
    print("\n" + "=" * 70)
    print("Oracle")
    print("=" * 70)
    reason = probe_container("uvcat-oracle19c")
    if reason:
        skip("Oracle", "容器 uvcat-oracle19c 不可用：" + reason)
        return
    r = post("/api/connect", ORACLE)
    if not r.get("ok"):
        skip("Oracle", "连接失败：" + str(r.get("error", ""))[:120])
        return
    conn = r.get("connection_id")
    check("Oracle 连接", True, "system")
    q(conn, 'BEGIN EXECUTE IMMEDIATE \'DROP TABLE "ALTER_USERS_ORA" PURGE\'; '
            'EXCEPTION WHEN OTHERS THEN NULL; END;')
    q(conn, 'CREATE TABLE "ALTER_USERS_ORA" (id NUMBER(10) PRIMARY KEY, '
            'name VARCHAR2(50) NOT NULL, old_col VARCHAR2(20))')
    q(conn, "INSERT INTO \"ALTER_USERS_ORA\"(id, name, old_col) VALUES(1, '张三', 'x')")
    run_suite("Oracle", conn, "SYSTEM", "ALTER_USERS_ORA", "NUMBER(5)", "varchar2(200)",
              name_type_needle="varchar2(200)")
    # 新增列在 Oracle 上必须按未加引号的规则落成大写，否则以后 SELECT AGE 查不到
    r = alter(conn, "SYSTEM", "ALTER_USERS_ORA",
              {"add_columns": [{"name": "upper_probe", "type": "NUMBER(5)"}]})
    check("Oracle 新增列可建", r.get("ok") is True, str(r.get("error", ""))[:120])
    actual = one_value(conn, "SELECT column_name FROM all_tab_columns "
                             "WHERE owner='SYSTEM' AND table_name='ALTER_USERS_ORA' "
                             "AND column_name='UPPER_PROBE'")
    check("Oracle 新增列落为大写", actual == "UPPER_PROBE", repr(actual))
    check("Oracle 未加引号可查新列",
          q(conn, 'SELECT UPPER_PROBE FROM "SYSTEM"."ALTER_USERS_ORA" '
                  'WHERE ROWNUM < 1').get("ok") is True)
    # 非空表加 NOT NULL 无默认值：Oracle 报 ORA-01758，生成阶段就要拒绝。
    r = alter(conn, "SYSTEM", "ALTER_USERS_ORA",
              {"add_columns": [{"name": "nn_probe", "type": "NUMBER(5)",
                                "nullable": False}]}, preview=True)
    check("Oracle 非空表 NOT NULL 无默认 → invalid_plan",
          r.get("ok") is False and r.get("code") == "invalid_plan" and
          "default" in str(r.get("error", "")),
          str(r.get("error", ""))[:120])
    post("/api/disconnect", {"connection_id": conn})


# --------------------------------------------------------------------------
# 不改类型的公共场景（preview / 校验 / 方言 SQL 形状）
# --------------------------------------------------------------------------

def suite_shapes():
    print("\n" + "=" * 70)
    print("方言 SQL 形状（preview）")
    print("=" * 70)
    r = post("/api/connect", {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                              "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
                              "database": "uvcat_test"})
    conn = r.get("connection_id")
    if not conn:
        skip("方言形状", "MySQL 连不上")
        return
    setup(conn, "`uvcat_test`", "alter_shape_mysql")
    plan = {"add_columns": [{"name": "c1", "type": "INT", "nullable": True}],
            "modify_columns": [{"name": "name", "type": "VARCHAR(200)",
                                "nullable": False}],
            "drop_columns": ["old_col"],
            "add_indexes": [{"name": "ix_c1", "columns": ["c1"]}],
            "drop_indexes": ["ix_c1"]}
    # ix_c1 还不存在：drop_indexes 校验会拒绝
    r = alter(conn, "uvcat_test", "alter_shape_mysql", plan, preview=True)
    check("MySQL 不存在的索引 → invalid_plan", r.get("ok") is False and
          r.get("code") == "invalid_plan", str(r.get("code")))

    r = alter(conn, "uvcat_test", "alter_shape_mysql",
              {"add_columns": [{"name": "c1", "type": "INT"}],
               "modify_columns": [{"name": "name", "type": "VARCHAR(200)",
                                   "nullable": False}],
               "drop_columns": ["old_col"],
               "add_indexes": [{"name": "ix_c1", "columns": ["c1"]}]}, preview=True)
    sqls = r.get("sql") or []
    check("MySQL preview 条数", len(sqls) == 4, str(sqls)[:200])
    check("MySQL ADD COLUMN", steps_contain(r, ["ADD COLUMN"]))
    check("MySQL MODIFY COLUMN", steps_contain(r, ["MODIFY COLUMN"]))
    check("MySQL DROP COLUMN", steps_contain(r, ["DROP COLUMN"]))
    check("MySQL CREATE INDEX", steps_contain(r, ["CREATE INDEX"]))
    # 唯一索引 + 已有重复值：生成前就要拒绝，不能把必然失败的 SQL 抛出去
    q(conn, "INSERT INTO `uvcat_test`.`alter_shape_mysql` VALUES(2, 'dup', 'y')")
    q(conn, "INSERT INTO `uvcat_test`.`alter_shape_mysql` VALUES(3, 'dup', 'z')")
    r = alter(conn, "uvcat_test", "alter_shape_mysql",
              {"add_indexes": [{"name": "ix_dup", "columns": ["name"],
                                "unique": True}]}, preview=True)
    check("MySQL UNIQUE 有重复值 → invalid_plan", r.get("ok") is False and
          r.get("code") == "invalid_plan" and "重复" in str(r.get("error", "")),
          str(r.get("error", ""))[:100])
    # 同一列既 add 又 modify：自相矛盾的计划，明说而不是生成两条冲突 SQL
    r = alter(conn, "uvcat_test", "alter_shape_mysql",
              {"add_columns": [{"name": "z", "type": "INT"}],
               "modify_columns": [{"name": "z", "type": "BIGINT"}]}, preview=True)
    check("MySQL 同列既加又改 → invalid_plan", r.get("ok") is False and
          r.get("code") == "invalid_plan" and "既添加又修改" in str(r.get("error", "")),
          str(r.get("error", ""))[:100])
    # 非空表加 NOT NULL 列又没给 default：MySQL 会拒绝或静默填默认值，
    # 生成前就说清楚（带了数据的表才有这一条）
    r = alter(conn, "uvcat_test", "alter_shape_mysql",
              {"add_columns": [{"name": "nn_no_default", "type": "INT",
                                "nullable": False}]}, preview=True)
    check("MySQL 非空表 NOT NULL 无默认 → invalid_plan",
          r.get("ok") is False and r.get("code") == "invalid_plan" and
          "default" in str(r.get("error", "")),
          str(r.get("error", ""))[:100])
    # DEFAULT CURRENT_TIMESTAMP 的列在 MySQL 8 的 EXTRA 里带 DEFAULT_GENERATED，
    # 不是生成列：改类型必须允许（早先误判成 STORED/VIRTUAL GENERATED 会拒）。
    q(conn, "DROP TABLE IF EXISTS `uvcat_test`.`alter_ts_col`")
    q(conn, "CREATE TABLE `uvcat_test`.`alter_ts_col`(id INT PRIMARY KEY, "
            "updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP "
            "ON UPDATE CURRENT_TIMESTAMP)")
    r = alter(conn, "uvcat_test", "alter_ts_col",
              {"modify_columns": [{"name": "updated_at", "type": "DATETIME",
                                   "nullable": True}]})
    check("MySQL 可改 DEFAULT CURRENT_TIMESTAMP 列类型",
          r.get("ok") is True, str(r.get("error", ""))[:160])
    check("MySQL 改后仍保留 ON UPDATE",
          "on update" in columns(conn, "uvcat_test", "alter_ts_col")
          ["updated_at"]["extra"].lower(),
          str(columns(conn, "uvcat_test", "alter_ts_col")["updated_at"]))
    # "default": null 表示「没有默认值」：不能拼成 DEFAULT '' 去撞数值列。
    r = alter(conn, "uvcat_test", "alter_ts_col",
              {"add_columns": [{"name": "probe_null_def", "type": "INT",
                                "default": None}]})
    check("MySQL default:null 视为无默认值", r.get("ok") is True,
          str(r.get("error", ""))[:160])
    q(conn, "DROP TABLE IF EXISTS `uvcat_test`.`alter_ts_col`")
    post("/api/disconnect", {"connection_id": conn})

    r = post("/api/connect", PG)
    conn = r.get("connection_id")
    if not conn:
        skip("方言形状 PG", "PG 连不上：" + str(r.get("error", ""))[:100])
        return
    setup(conn, '"public"', "alter_shape_pg")
    r = alter(conn, "public", "alter_shape_pg",
              {"add_columns": [{"name": "c1", "type": "INT"}],
               "modify_columns": [{"name": "name", "type": "varchar(200)",
                                   "nullable": False}],
               "drop_columns": ["old_col"],
               "add_indexes": [{"name": "ix_c1", "columns": ["c1"]}]}, preview=True)
    check("PG ALTER COLUMN TYPE", steps_contain(r, ["ALTER COLUMN", "TYPE"]))
    check("PG USING 转换", steps_contain(r, ["USING"]))
    check("PG SET NOT NULL", steps_contain(r, ["SET NOT NULL"]))
    check("PG 不用 MODIFY COLUMN", "MODIFY COLUMN" not in
          "\n".join(r.get("sql") or []).upper())
    # 不存在的列：明说是计划错误，而不是生成一条注定失败的 SQL
    r = alter(conn, "public", "alter_shape_pg",
              {"drop_columns": ["no_such_col"]}, preview=True)
    check("PG 删不存在的列 → invalid_plan", r.get("ok") is False and
          r.get("code") == "invalid_plan" and "no_such_col" in str(r.get("error", "")),
          str(r.get("error", ""))[:100])
    # 空 plan
    r = alter(conn, "public", "alter_shape_pg", {}, preview=True)
    check("PG 空 plan → invalid_plan", r.get("ok") is False and
          r.get("code") == "invalid_plan", str(r.get("code")))
    # 非空表加 NOT NULL 列、无默认值：PG 执行时必然 "contains null values"，
    # 生成阶段就要拒绝，不能把注定失败的 SQL 抛给用户。
    q(conn, 'DROP TABLE IF EXISTS "public"."alter_nn_pg"')
    q(conn, 'CREATE TABLE "public"."alter_nn_pg"(id INT PRIMARY KEY)')
    q(conn, 'INSERT INTO "public"."alter_nn_pg" VALUES(1)')
    r = alter(conn, "public", "alter_nn_pg",
              {"add_columns": [{"name": "x", "type": "INT", "nullable": False}]},
              preview=True)
    check("PG 非空表 NOT NULL 无默认 → invalid_plan",
          r.get("ok") is False and r.get("code") == "invalid_plan" and
          "default" in str(r.get("error", "")),
          str(r.get("error", ""))[:100])
    q(conn, 'DROP TABLE IF EXISTS "public"."alter_nn_pg"')
    # 不存在的表
    r = alter(conn, "public", "no_such_table_xyz",
              {"add_columns": [{"name": "a", "type": "int"}]}, preview=True)
    check("PG 不存在的表 → invalid_plan", r.get("ok") is False and
          r.get("code") == "invalid_plan", str(r.get("code")))
    # 主键索引各后端名字不同（PRIMARY / xxx_pkey / PK__... / SYS_C...），
    # 都不能通过这个接口删掉。
    pk_name = one_value(conn, "SELECT indexname FROM pg_indexes "
                              "WHERE schemaname='public' AND tablename='alter_shape_pg' "
                              "AND indexname LIKE '%_pkey'")
    r = alter(conn, "public", "alter_shape_pg", {"drop_indexes": [pk_name]}, preview=True)
    check("PG 不许删主键索引", r.get("ok") is False and
          r.get("code") == "invalid_plan" and "主键" in str(r.get("error", "")),
          str(r.get("error", ""))[:100])
    post("/api/disconnect", {"connection_id": conn})


# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------

if __name__ == "__main__":
    health = None
    try:
        health = get("/api/health")
    except Exception as e:
        print(f"SKIP 服务未启动（{API}）：{e}")
        print("PASS 0  FAIL 0  SKIP 1")
        sys.exit(0)
    if not health or not health.get("ok"):
        print("SKIP 服务健康检查失败")
        print("PASS 0  FAIL 0  SKIP 1")
        sys.exit(0)

    print("=" * 70)
    print("uvcat 改表（ALTER 设计器）验收")
    print("=" * 70)

    suite_shapes()
    suite_sqlite()
    suite_mysql()
    suite_pg()
    suite_mssql()
    suite_oracle()
    suite_non_sql()

    print("\n" + "=" * 70)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
    if SKIP:
        for s in SKIP:
            print("  跳过：", s)
    if FAIL:
        for f in FAIL:
            print("  ✗", f)
    print("=" * 70)
    sys.exit(1 if FAIL else 0)
