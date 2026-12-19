#!/usr/bin/env python3
"""外键关系图（`GET /api/meta/relations`）验收。

覆盖：
  1. MySQL：建一对有外键的表（子表 → 父表，ON DELETE CASCADE）→ `nodes`
     里两张表都在、列名与 `information_schema.COLUMNS` 一致；`edges` 里那条边
     `from/to/column/ref_column/on_delete` 正确；`rows` 与 `COUNT(*)` 一致。
  2. PostgreSQL：同一组断言，走 `pg_constraint`。
  3. SQLite：`PRAGMA foreign_key_list` 路径；不传 `schema` 时回落到 main。
  4. SQL Server（`sys.foreign_keys`）与 Oracle（`all_constraints`）：有容器时
     同样建一对父子表，断言边与 `rows`；容器不在时跳过并打印原因。
  5. 不支持的后端（MongoDB / Redis）→ `ok:false` + `code:"unsupported"` + 原因，
     不拿空图冒充成功。
  6. 参数校验：未知连接 → 400；PG 缺 schema → 报错；MySQL 缺 schema 时用当前库。
  7. 视图中不出现：只画基表。

依赖与其它套件相同的容器：
  devdb-mysql      127.0.0.1:3306（dev/***, uvcat_test）
  devdb-postgres   127.0.0.1:5432（uvcat_pg）
  uvcat-mssql      127.0.0.1:1433（sa / ***, uvcat_sqlsrv）
  uvcat-oracle19c  127.0.0.1:1521（system / ***, ORCLPDB）
  uvcat-mongo      127.0.0.1:27017
  uvcat-redis      127.0.0.1:6379
SQLite 使用 /tmp/uvcat_relations_test.db（本脚本自己重建）。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")

MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"),
      "database": "uvcat_pg"}
MSSQL = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433, "user": "sa",
         "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "uvcat_sqlsrv"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
          "database": "ORCLPDB"}
SQLITE_DB = "/tmp/uvcat_relations_test.db"

PASS, FAIL, SKIP = [], [], []


# ---------- HTTP ----------
def _request(path, payload=None, method=None, timeout=180):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method=method or ("POST" if data is not None else "GET"))
    status = 200
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        status = e.code
    except Exception as e:
        return {"ok": False, "error": f"{type(e).__name__}: {e}"}
    try:
        body = json.loads(raw)
    except json.JSONDecodeError:
        return {"ok": False, "error": f"非 JSON 响应: {raw[:300]}",
                "_raw": raw, "_status": status}
    body["_status"] = status
    return body


def post(path, payload):
    return _request(path, payload, "POST")


def get(path):
    return _request(path, None, "GET")


def check(name, cond, detail="", raw=None):
    (PASS if cond else FAIL).append(name)
    if cond:
        print(f"  [PASS] {name}" + (f"  {detail}" if detail else ""))
    else:
        print(f"  [FAIL] {name}" + (f"  {detail}" if detail else ""))
        if raw is not None:
            print("         响应原文: "
                  + json.dumps(raw, ensure_ascii=False)[:800])
    return cond


def skip(name, reason):
    SKIP.append(name)
    print(f"  [SKIP] {name}  {reason}")


def preview(obj, n=800):
    return json.dumps(obj, ensure_ascii=False)[:n]


def connect(spec):
    r = post("/api/connect", dict(spec))
    return r.get("connection_id") if r.get("ok") else None


def disconnect(cid):
    if cid:
        post("/api/disconnect", {"connection_id": cid})


def q(cid, sql, params=None):
    p = {"connection_id": cid, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


def backends():
    r = get("/api/backends")
    return {b["kind"]: b["available"] for b in r.get("backends", [])}


def find_node(graph, table):
    return next((n for n in graph.get("nodes", []) if n.get("table") == table),
                None)


def find_edge(graph, frm, to):
    return next((e for e in graph.get("edges", [])
                 if e.get("from") == frm and e.get("to") == to), None)


def check_graph_common(prefix, cid, schema, parent, child, child_col,
                       parent_col, on_delete, detail_label=""):
    """MySQL / PG / SQLite 共用的断言：节点、列、边、行数、只看基表。"""
    path = f"/api/meta/relations?connection_id={cid}"
    if schema is not None:
        path += f"&schema={schema}"
    r = get(path)
    if not check(f"{prefix} relations.ok", r.get("ok") is True,
                 preview(r), r):
        return
    check(f"{prefix} relations.schema", r.get("schema") == (schema or "main"),
          f"{r.get('schema')!r}", r)

    nodes = r.get("nodes") or []
    names = [n.get("table") for n in nodes]
    check(f"{prefix} 父表在 nodes 里", parent in names,
          f"共 {len(names)} 个节点", r)
    check(f"{prefix} 子表在 nodes 里", child in names, str(names[:12]), r)

    pn = find_node(r, parent) or {}
    cn = find_node(r, child) or {}
    check(f"{prefix} 父表列名", pn.get("columns") == ["id", "name"],
          str(pn.get("columns")), r)
    check(f"{prefix} 子表列名", cn.get("columns") == ["id", child_col, "note"],
          str(cn.get("columns")), r)

    e = find_edge(r, child, parent)
    check(f"{prefix} 边存在", e is not None,
          f"{len(r.get('edges') or [])} 条边", r)
    if e:
        check(f"{prefix} 边 from/to 正确",
              e.get("from") == child and e.get("to") == parent, preview(e), r)
        check(f"{prefix} 边 column/ref_column 正确",
              e.get("column") == child_col and e.get("ref_column") == parent_col,
              preview(e), r)
        check(f"{prefix} 边 on_delete={on_delete}",
              e.get("on_delete") == on_delete, preview(e), r)

    # rows 与 COUNT(*) 一致
    for label, table in (("父表", parent), ("子表", child)):
        cnt = q(cid, f"SELECT COUNT(*) FROM {table}")
        actual = int(cnt["rows"][0][0]) if cnt.get("ok") and cnt.get("rows") \
            else None
        node = find_node(r, table) or {}
        check(f"{prefix} {label} rows 与 COUNT(*) 一致",
              node.get("rows") == actual,
              f"API={node.get('rows')} COUNT={actual}", r)


# ======================================================================
# 1. MySQL
# ======================================================================
def test_mysql(avail):
    print("\n[MySQL]")
    if not avail.get("mysql"):
        skip("mysql", "后端未编译或不可用")
        return
    cid = connect(MYSQL)
    if not check("mysql 连接", cid is not None, str(cid)):
        return
    try:
        q(cid, "DROP TABLE IF EXISTS uv_rel_child")
        q(cid, "DROP TABLE IF EXISTS uv_rel_parent")
        q(cid, "DROP VIEW IF EXISTS uv_rel_view")
        r = q(cid, "CREATE TABLE uv_rel_parent("
                   "id INT PRIMARY KEY, name VARCHAR(64))")
        check("mysql 建父表", r.get("ok") is True, preview(r), r)
        r = q(cid, "CREATE TABLE uv_rel_child("
                   "id INT PRIMARY KEY, parent_id INT NOT NULL, note VARCHAR(64),"
                   " CONSTRAINT fk_uv_rel_child_parent FOREIGN KEY (parent_id)"
                   " REFERENCES uv_rel_parent(id) ON DELETE CASCADE)")
        check("mysql 建子表（带外键）", r.get("ok") is True, preview(r), r)
        q(cid, "INSERT INTO uv_rel_parent VALUES (1,'p1'),(2,'p2')")
        q(cid, "INSERT INTO uv_rel_child VALUES (10,1,'c1'),(11,1,'c2'),"
               "(12,2,'c3')")
        q(cid, "CREATE VIEW uv_rel_view AS SELECT id FROM uv_rel_parent")

        check_graph_common("mysql", cid, "uvcat_test", "uv_rel_parent",
                           "uv_rel_child", "parent_id", "id", "CASCADE")

        # 视图不进图（只画基表）
        r = get(f"/api/meta/relations?connection_id={cid}&schema=uvcat_test")
        check("mysql 视图不出现", find_node(r, "uv_rel_view") is None,
              preview(r), r)

        # 省略 schema：MySQL 用当前库
        r2 = get(f"/api/meta/relations?connection_id={cid}")
        check("mysql 省略 schema 用当前库",
              r2.get("ok") is True and r2.get("schema") == "uvcat_test",
              preview(r2), r2)
        check("mysql 省略 schema 结果一致",
              r2.get("edges") == r.get("edges")
              and r2.get("nodes") == r.get("nodes"), "", r2)
    finally:
        q(cid, "DROP VIEW IF EXISTS uv_rel_view")
        q(cid, "DROP TABLE IF EXISTS uv_rel_child")
        q(cid, "DROP TABLE IF EXISTS uv_rel_parent")
        disconnect(cid)


# ======================================================================
# 2. PostgreSQL
# ======================================================================
def test_pg(avail):
    print("\n[PostgreSQL]")
    if not avail.get("postgres"):
        skip("postgres", "后端未编译或不可用")
        return
    cid = connect(PG)
    if not check("pg 连接", cid is not None, str(cid)):
        return
    try:
        q(cid, "DROP TABLE IF EXISTS uv_rel_child CASCADE")
        q(cid, "DROP TABLE IF EXISTS uv_rel_parent CASCADE")
        q(cid, "DROP VIEW IF EXISTS uv_rel_view")
        r = q(cid, "CREATE TABLE uv_rel_parent("
                   "id int PRIMARY KEY, name text)")
        check("pg 建父表", r.get("ok") is True, preview(r), r)
        r = q(cid, "CREATE TABLE uv_rel_child("
                   "id int PRIMARY KEY, parent_id int NOT NULL, note text,"
                   " CONSTRAINT fk_uv_rel_child_parent FOREIGN KEY (parent_id)"
                   " REFERENCES uv_rel_parent(id) ON DELETE CASCADE)")
        check("pg 建子表（带外键）", r.get("ok") is True, preview(r), r)
        q(cid, "INSERT INTO uv_rel_parent VALUES (1,'p1'),(2,'p2')")
        q(cid, "INSERT INTO uv_rel_child VALUES (10,1,'c1'),(11,1,'c2')")
        q(cid, "CREATE VIEW uv_rel_view AS SELECT id FROM uv_rel_parent")

        check_graph_common("pg", cid, "public", "uv_rel_parent",
                           "uv_rel_child", "parent_id", "id", "CASCADE")

        r = get(f"/api/meta/relations?connection_id={cid}&schema=public")
        check("pg 视图不出现", find_node(r, "uv_rel_view") is None,
              preview(r), r)

        # PG 的 schema 是命名空间，没有可靠默认值 → 必须显式给
        r = get(f"/api/meta/relations?connection_id={cid}")
        check("pg 缺 schema → 400",
              r.get("_status") == 400 and r.get("ok") is False,
              preview(r), r)
    finally:
        q(cid, "DROP VIEW IF EXISTS uv_rel_view")
        q(cid, "DROP TABLE IF EXISTS uv_rel_child CASCADE")
        q(cid, "DROP TABLE IF EXISTS uv_rel_parent CASCADE")
        disconnect(cid)


# ======================================================================
# 3. SQLite（PRAGMA foreign_key_list）
# ======================================================================
def test_sqlite(avail):
    print("\n[SQLite]")
    if not avail.get("sqlite"):
        skip("sqlite", "后端未编译或不可用")
        return
    if os.path.exists(SQLITE_DB):
        os.remove(SQLITE_DB)
    cid = connect({"kind": "sqlite", "database": SQLITE_DB})
    if not check("sqlite 连接", cid is not None, str(cid)):
        return
    try:
        for sql in (
            "CREATE TABLE uv_rel_parent(id INTEGER PRIMARY KEY, name TEXT)",
            "CREATE TABLE uv_rel_child(id INTEGER PRIMARY KEY, "
            " parent_id INTEGER NOT NULL, note TEXT, "
            " FOREIGN KEY(parent_id) REFERENCES uv_rel_parent(id) "
            " ON DELETE CASCADE)",
            "CREATE VIEW uv_rel_view AS SELECT id FROM uv_rel_parent",
            "INSERT INTO uv_rel_parent VALUES (1,'p1'),(2,'p2'),(3,'p3')",
            "INSERT INTO uv_rel_child VALUES (10,1,'c1'),(11,2,'c2')",
        ):
            r = q(cid, sql)
            check(f"sqlite {sql.split()[0].lower()} {sql.split()[1]}",
                  r.get("ok") is True, preview(r), r)

        # 不传 schema：SQLite 回落到 main
        check_graph_common("sqlite", cid, None, "uv_rel_parent",
                           "uv_rel_child", "parent_id", "id", "CASCADE")

        r = get(f"/api/meta/relations?connection_id={cid}")
        check("sqlite 视图不出现", find_node(r, "uv_rel_view") is None,
              preview(r), r)

        # 显式 schema=main 与省略等价
        r2 = get(f"/api/meta/relations?connection_id={cid}&schema=main")
        check("sqlite schema=main 与省略一致",
              r2.get("ok") is True and r2.get("nodes") == r.get("nodes")
              and r2.get("edges") == r.get("edges"), preview(r2), r2)
    finally:
        disconnect(cid)


# ======================================================================
# 4. SQL Server（sys.foreign_keys）
# ======================================================================
def test_mssql(avail):
    print("\n[SQL Server]")
    if not avail.get("sqlserver"):
        skip("sqlserver", "后端未编译或不可用")
        return
    cid = connect(MSSQL)
    if cid is None:
        skip("sqlserver", "连接不上（容器未运行）")
        return
    try:
        q(cid, "IF OBJECT_ID('dbo.uv_rel_child') IS NOT NULL "
               "DROP TABLE dbo.uv_rel_child")
        q(cid, "IF OBJECT_ID('dbo.uv_rel_parent') IS NOT NULL "
               "DROP TABLE dbo.uv_rel_parent")
        r = q(cid, "CREATE TABLE dbo.uv_rel_parent("
                   "id int PRIMARY KEY, name nvarchar(64))")
        check("sqlserver 建父表", r.get("ok") is True, preview(r), r)
        r = q(cid, "CREATE TABLE dbo.uv_rel_child("
                   "id int PRIMARY KEY, parent_id int NOT NULL,"
                   " note nvarchar(64),"
                   " CONSTRAINT fk_uv_rel_child_parent FOREIGN KEY (parent_id)"
                   " REFERENCES dbo.uv_rel_parent(id) ON DELETE CASCADE)")
        check("sqlserver 建子表（带外键）", r.get("ok") is True, preview(r), r)
        q(cid, "INSERT INTO dbo.uv_rel_parent VALUES (1,N'p1'),(2,N'p2')")
        q(cid, "INSERT INTO dbo.uv_rel_child VALUES (10,1,N'c1')")

        check_graph_common("sqlserver", cid, "dbo", "uv_rel_parent",
                           "uv_rel_child", "parent_id", "id", "CASCADE")
    finally:
        q(cid, "IF OBJECT_ID('dbo.uv_rel_child') IS NOT NULL "
               "DROP TABLE dbo.uv_rel_child")
        q(cid, "IF OBJECT_ID('dbo.uv_rel_parent') IS NOT NULL "
               "DROP TABLE dbo.uv_rel_parent")
        disconnect(cid)


# ======================================================================
# 5. Oracle（all_constraints）
# ======================================================================
def test_oracle(avail):
    print("\n[Oracle]")
    if not avail.get("oracle"):
        skip("oracle", "后端未编译或不可用")
        return
    cid = connect(ORACLE)
    if cid is None:
        skip("oracle", "连接不上（容器未运行）")
        return
    try:
        q(cid, "DROP TABLE SYSTEM.UV_REL_CHILD PURGE")
        q(cid, "DROP TABLE SYSTEM.UV_REL_PARENT PURGE")
        r = q(cid, "CREATE TABLE SYSTEM.UV_REL_PARENT("
                   "id NUMBER PRIMARY KEY, name VARCHAR2(64))")
        check("oracle 建父表", r.get("ok") is True, preview(r), r)
        r = q(cid, "CREATE TABLE SYSTEM.UV_REL_CHILD("
                   "id NUMBER PRIMARY KEY, parent_id NUMBER NOT NULL,"
                   " note VARCHAR2(64),"
                   " CONSTRAINT FK_UV_REL_CHILD_PARENT FOREIGN KEY (parent_id)"
                   " REFERENCES SYSTEM.UV_REL_PARENT(id) ON DELETE CASCADE)")
        check("oracle 建子表（带外键）", r.get("ok") is True, preview(r), r)
        # Oracle 不支持多行 VALUES，逐条插入并检查
        for sql in ("INSERT INTO SYSTEM.UV_REL_PARENT VALUES (1,'p1')",
                    "INSERT INTO SYSTEM.UV_REL_PARENT VALUES (2,'p2')",
                    "INSERT INTO SYSTEM.UV_REL_CHILD VALUES (10,1,'c1')"):
            r = q(cid, sql)
            check(f"oracle 插入 {sql[sql.rfind('VALUES'):]}",
                  r.get("ok") is True, preview(r), r)

        # Oracle 的标识符默认大写，列名按大写断言
        r = get(f"/api/meta/relations?connection_id={cid}&schema=SYSTEM")
        if check("oracle relations.ok", r.get("ok") is True, preview(r), r):
            names = [n.get("table") for n in r.get("nodes", [])]
            check("oracle 父子表在 nodes 里",
                  "UV_REL_PARENT" in names and "UV_REL_CHILD" in names,
                  f"共 {len(names)} 个节点", r)
            e = find_edge(r, "UV_REL_CHILD", "UV_REL_PARENT")
            check("oracle 边 from/to 正确", e is not None, preview(r), r)
            if e:
                check("oracle 边 column/ref_column 正确",
                      e.get("column") == "PARENT_ID"
                      and e.get("ref_column") == "ID", preview(e), r)
                check("oracle 边 on_delete=CASCADE",
                      e.get("on_delete") == "CASCADE", preview(e), r)
            for table in ("UV_REL_PARENT", "UV_REL_CHILD"):
                cnt = q(cid, f"SELECT COUNT(*) FROM SYSTEM.{table}")
                actual = int(cnt["rows"][0][0]) if cnt.get("ok") else None
                node = find_node(r, table) or {}
                check(f"oracle {table} rows 与 COUNT(*) 一致",
                      node.get("rows") == actual,
                      f"API={node.get('rows')} COUNT={actual}", r)
    finally:
        q(cid, "DROP TABLE SYSTEM.UV_REL_CHILD PURGE")
        q(cid, "DROP TABLE SYSTEM.UV_REL_PARENT PURGE")
        disconnect(cid)


# ======================================================================
# 6. 不支持的后端
# ======================================================================
def test_unsupported(avail):
    print("\n[不支持的后端]")
    cases = [
        ("redis", {"kind": "redis", "host": "127.0.0.1", "port": 6379,
                   "database": "0"}),
        ("mongodb", {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
                     "database": "uvcat_test"}),
    ]
    for kind, spec in cases:
        if not avail.get(kind):
            skip(kind, "后端未编译或不可用")
            continue
        cid = connect(spec)
        if cid is None:
            skip(f"{kind} 连接", "后端服务不可用（连接失败）")
            continue
        try:
            r = get(f"/api/meta/relations?connection_id={cid}&schema=x")
            check(f"{kind} relations → ok:false + unsupported",
                  r.get("ok") is False and r.get("code") == "unsupported",
                  preview(r), r)
            check(f"{kind} 带原因，不返回空图",
                  bool(r.get("error")) and "nodes" not in r
                  and "edges" not in r, preview(r), r)
        finally:
            disconnect(cid)


# ======================================================================
# 7. 参数校验
# ======================================================================
def test_params():
    print("\n[参数校验]")
    r = get("/api/meta/relations?connection_id=no_such_conn")
    check("未知连接 → 400", r.get("_status") == 400 and r.get("ok") is False,
          preview(r), r)


# ======================================================================
# main
# ======================================================================
def main():
    print("=" * 70)
    print("外键关系图验收")
    print("=" * 70)

    r = get("/api/backends")
    if not r.get("ok"):
        print("BLOCKED /api/backends 不可用：" + preview(r))
        return 3
    avail = {b["kind"]: b["available"] for b in r.get("backends", [])}

    test_mysql(avail)
    test_pg(avail)
    test_sqlite(avail)
    test_mssql(avail)
    test_oracle(avail)
    test_unsupported(avail)
    test_params()

    print("\n" + "=" * 70)
    if SKIP:
        print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
        print("跳过原因：")
        for name in SKIP:
            print("  - " + name)
    else:
        print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    if FAIL:
        print("失败项：")
        for name in FAIL:
            print("  - " + name)
    print("=" * 70)
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
