#!/usr/bin/env python3
"""表空间 / 分区浏览验收（`/api/meta/tablespaces`、`/api/meta/partitions`）。

覆盖：
  1. MySQL：建一张 2 分区的 RANGE 表 → `/api/meta/partitions` 返回 2 条，
     名字与 `information_schema.PARTITIONS` 一致；表空间列表至少含
     `innodb_system`（无 PROCESS 权限时降级到 TABLESPACES_EXTENSIONS，
     `source:"user_view"`；有权限时 `source:"catalog"`）。
  2. PostgreSQL：表空间列表含 `pg_default` / `pg_global`；建一张 2 分区
     的 RANGE 表 → 返回 2 条，名字与 `pg_class` 一致；非分区表 → `ok:true`
     + `partitioned:false` + 空数组（真实结果，不是失败）。
  3. Oracle：`system` 账号下至少能列出 `SYSTEM` / `USERS` 之一，且是
     `DBA_TABLESPACES`（`source:"catalog"`）；普通用户降级到
     `USER_TABLESPACES`（`source:"user_view"`），并验证分区列表。
  4. SQL Server：`sys.filegroups` 的 `PRIMARY`；非分区表 → 空数组。
  5. 不支持的后端（SQLite / Redis / MongoDB）→ `ok:false` + `code:"unsupported"`，
     不拿空数组冒充成功。

后端可用性按 `/api/backends` 判断；Oracle / SQL Server 的容器不在时跳过并
打印原因。

依赖与其它套件相同的容器：
  devdb-mysql      127.0.0.1:3306（dev/***, uvcat_test）
  devdb-postgres   127.0.0.1:5432（uvcat_pg）
  uvcat-mssql   127.0.0.1:1433（sa / ***, uvcat_sqlsrv）
  uvcat-oracle19c 127.0.0.1:1521（system / ***, ORCLPDB）
  uvcat-redis   127.0.0.1:6379
  uvcat-mongo   127.0.0.1:27017
"""
from verify_creds import cred as _vc
import json
import subprocess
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
ORACLE_SYS = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
              "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
              "database": "ORCLPDB"}
ORACLE_USER = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
               "user": "UVTSP", "password": _vc("UVCAT_ORACLE_USER_PASSWORD"),
               "database": "ORCLPDB"}
ORACLE_CONTAINER = "uvcat-oracle19c"

PASS, FAIL, SKIP = [], [], []


# ---------- HTTP ----------
def _request(path, payload=None, method=None, timeout=180):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
    except Exception as e:
        return {"ok": False, "error": f"{type(e).__name__}: {e}"}
    try:
        return json.loads(raw)
    except json.JSONDecodeError:
        return {"ok": False, "error": f"非 JSON 响应: {raw[:300]}",
                "_raw": raw}


def post(path, payload):
    return _request(path, payload, "POST")


def get(path):
    return _request(path, None, "GET")


def check(name, cond, detail="", raw=None):
    """记录一项结果。失败时把响应原文一起打出来（`raw` 或 detail）。"""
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


def sqlplus(sql, user="system", password=_vc("UVCAT_ORACLE_PASSWORD")):
    """在 Oracle 容器里以 sqlplus 准备数据 / 用服务端结果交叉验证。"""
    stmt = sql.strip()
    if not stmt.endswith(";"):
        stmt += ";"
    if stmt.upper().startswith(("BEGIN", "DECLARE")):
        stmt += "\n/"
    cmd = ["docker", "exec", "-i",
           "-e", "NLS_LANG=AMERICAN_AMERICA.AL32UTF8",
           ORACLE_CONTAINER, "sqlplus", "-S",
           f"{user}/{password}@//localhost:1521/ORCLPDB"]
    return subprocess.run(cmd, input=stmt + "\nEXIT\n",
                          capture_output=True, text=True)


def oracle_container_running():
    r = subprocess.run(
        ["docker", "inspect", "-f", "{{.State.Running}}", ORACLE_CONTAINER],
        capture_output=True, text=True)
    return r.stdout.strip() == "true"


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
        # ---------- 表空间 ----------
        r = get(f"/api/meta/tablespaces?connection_id={cid}")
        names = [t.get("name") for t in r.get("tablespaces", [])]
        check("mysql tablespaces.ok", r.get("ok") is True, preview(r), r)
        check("mysql tablespaces.source",
              r.get("source") in ("catalog", "user_view"), preview(r), r)
        # 系统表空间的名字随版本变：MySQL 8.0 叫 innodb_system，8.4 把系统
        # 表空间报成 innodb_temporary（SPACE_TYPE='System'）。这里不写死名字，
        # 而是断言「服务端报出的 System 类型表空间都出现在 API 结果里」。
        srv_all = q(cid, "SELECT NAME, SPACE_TYPE FROM "
                         "information_schema.INNODB_TABLESPACES "
                         "ORDER BY NAME")
        srv_names = {row[0] for row in srv_all.get("rows", [])} \
            if srv_all.get("ok") else set()
        system_names = {row[0] for row in srv_all.get("rows", [])
                        if len(row) > 1 and row[1] == "System"} \
            if srv_all.get("ok") else set()
        check("mysql tablespaces 至少含一个系统表空间",
              bool(system_names) and system_names <= set(names),
              f"服务端 System={sorted(system_names)}，"
              f"API 共 {len(names)} 项", r)
        for t in r.get("tablespaces", [])[:40]:
            if not isinstance(t.get("size_bytes"), int):
                check("mysql tablespaces.size_bytes 为整数", False, preview(t), r)
                break
        else:
            check("mysql tablespaces.size_bytes 为整数", True)

        # 服务端交叉验证：名字集合与 INNODB_TABLESPACES 一致（有权限时）
        if srv_all.get("ok"):
            check("mysql tablespaces 与 INNODB_TABLESPACES 一致",
                  set(names) == srv_names,
                  f"API {len(names)} 项 / 服务端 {len(srv_names)} 项，"
                  f"差异={sorted(set(names) ^ srv_names)[:5]}")

        # ---------- 分区 ----------
        q(cid, "DROP TABLE IF EXISTS uv_tablespace_pt")
        r = q(cid, "CREATE TABLE uv_tablespace_pt(id INT NOT NULL) "
                   "PARTITION BY RANGE(id)"
                   "(PARTITION p0 VALUES LESS THAN (10), "
                   " PARTITION p1 VALUES LESS THAN MAXVALUE)")
        if not check("mysql 建分区表", r.get("ok") is True, preview(r), r):
            return
        q(cid, "INSERT INTO uv_tablespace_pt VALUES (1),(2),(15)")
        r = get(f"/api/meta/partitions?connection_id={cid}"
                f"&schema=uvcat_test&table=uv_tablespace_pt")
        parts = r.get("partitions", [])
        pnames = [p.get("partition") for p in parts]
        check("mysql partitions.ok", r.get("ok") is True, preview(r), r)
        check("mysql partitions 返回 2 条", len(parts) == 2,
              f"{len(parts)} 条: {pnames}", r)
        check("mysql partitions 名字为 p0/p1", pnames == ["p0", "p1"],
              str(pnames), r)
        # 服务端交叉验证：与 information_schema.PARTITIONS 一致
        srv = q(cid, "SELECT PARTITION_NAME FROM information_schema.PARTITIONS "
                     "WHERE TABLE_SCHEMA='uvcat_test' "
                     "AND TABLE_NAME='uv_tablespace_pt' "
                     "AND PARTITION_NAME IS NOT NULL "
                     "ORDER BY PARTITION_ORDINAL_POSITION")
        srv_names = [row[0] for row in srv.get("rows", [])]
        check("mysql partitions 与 information_schema.PARTITIONS 一致",
              pnames == srv_names, f"API={pnames} 服务端={srv_names}", r)
        check("mysql partitions.high_value",
              len(parts) == 2 and parts[0].get("high_value") == "10"
              and parts[1].get("high_value") == "MAXVALUE",
              str([p.get("high_value") for p in parts]), r)
        check("mysql partitions.method=RANGE",
              all(p.get("method") == "RANGE" for p in parts),
              str([p.get("method") for p in parts]), r)

        # 非分区表 → ok:true + 空数组（真实结果）
        r = get(f"/api/meta/partitions?connection_id={cid}"
                f"&schema=uvcat_test&table=users")
        check("mysql 非分区表 → ok:true + 空数组",
              r.get("ok") is True and r.get("partitions") == []
              and r.get("partitioned") is False, preview(r), r)

        # 参数校验：缺 table
        r = get(f"/api/meta/partitions?connection_id={cid}&schema=uvcat_test")
        check("mysql partitions 缺 table → ok:false",
              r.get("ok") is False and "table" in (r.get("error") or ""),
              preview(r), r)
    finally:
        q(cid, "DROP TABLE IF EXISTS uv_tablespace_pt")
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
        # ---------- 表空间 ----------
        r = get(f"/api/meta/tablespaces?connection_id={cid}")
        names = [t.get("name") for t in r.get("tablespaces", [])]
        check("pg tablespaces.ok", r.get("ok") is True, preview(r), r)
        check("pg tablespaces.source=catalog",
              r.get("source") == "catalog", preview(r), r)
        check("pg tablespaces 含 pg_default/pg_global",
              "pg_default" in names and "pg_global" in names,
              f"共 {len(names)} 项: {names}", r)
        srv = q(cid, "SELECT spcname FROM pg_tablespace ORDER BY spcname")
        srv_names = [row[0] for row in srv.get("rows", [])]
        check("pg tablespaces 与 pg_tablespace 一致",
              names == srv_names, f"API={names} 服务端={srv_names}", r)
        dflt = next((t for t in r.get("tablespaces", [])
                     if t.get("name") == "pg_default"), {})
        check("pg tablespaces.pg_default 有大小",
              isinstance(dflt.get("size_bytes"), int)
              and dflt["size_bytes"] > 0, preview(dflt), r)

        # ---------- 分区 ----------
        q(cid, "DROP TABLE IF EXISTS uv_tablespace_pt CASCADE")
        r = q(cid, "CREATE TABLE uv_tablespace_pt(id int) PARTITION BY RANGE(id)")
        check("pg 建分区表", r.get("ok") is True, preview(r), r)
        r = q(cid, "CREATE TABLE uv_tablespace_pt_p0 PARTITION OF "
                   "uv_tablespace_pt FOR VALUES FROM (0) TO (10)")
        check("pg 建分区 p0", r.get("ok") is True, preview(r), r)
        r = q(cid, "CREATE TABLE uv_tablespace_pt_p1 PARTITION OF "
                   "uv_tablespace_pt FOR VALUES FROM (10) TO (20)")
        check("pg 建分区 p1", r.get("ok") is True, preview(r), r)

        r = get(f"/api/meta/partitions?connection_id={cid}"
                f"&schema=public&table=uv_tablespace_pt")
        parts = r.get("partitions", [])
        pnames = [p.get("partition") for p in parts]
        check("pg partitions.ok", r.get("ok") is True, preview(r), r)
        check("pg partitions 返回 2 条", len(parts) == 2,
              f"{len(parts)} 条: {pnames}", r)
        check("pg partitions 名字为 p0/p1 子表",
              pnames == ["uv_tablespace_pt_p0", "uv_tablespace_pt_p1"],
              str(pnames), r)
        srv = q(cid, "SELECT c.relname FROM pg_class c "
                     "JOIN pg_namespace n ON n.oid=c.relnamespace "
                     "WHERE n.nspname='public' AND c.relname LIKE "
                     "'uv_tablespace_pt\\_p%' ORDER BY c.relname")
        srv_names = [row[0] for row in srv.get("rows", [])]
        check("pg partitions 与 pg_class 一致",
              pnames == srv_names, f"API={pnames} 服务端={srv_names}", r)
        check("pg partitions.high_value 含边界",
              all("FOR VALUES" in (p.get("high_value") or "") for p in parts),
              str([p.get("high_value") for p in parts]), r)

        # 非分区表 → ok:true + 空数组
        r = get(f"/api/meta/partitions?connection_id={cid}"
                f"&schema=public&table=users")
        check("pg 非分区表 → ok:true + 空数组",
              r.get("ok") is True and r.get("partitions") == []
              and r.get("partitioned") is False, preview(r), r)
    finally:
        q(cid, "DROP TABLE IF EXISTS uv_tablespace_pt CASCADE")
        disconnect(cid)


# ======================================================================
# 3. Oracle
# ======================================================================
def test_oracle(avail):
    print("\n[Oracle]")
    if not avail.get("oracle"):
        skip("oracle", "后端未编译或不可用")
        return
    if not oracle_container_running():
        skip("oracle", "容器 uvcat-oracle19c 未运行")
        return

    # 准备一个普通用户 UVTSP：有可见的表空间 + 一张 2 分区表
    sqlplus("BEGIN "
            "  FOR o IN (SELECT object_name, object_type FROM all_objects "
            "            WHERE owner='UVTSP') LOOP "
            "    BEGIN EXECUTE IMMEDIATE 'DROP ' || o.object_type || ' \"UVTSP\".\"' "
            "      || o.object_name || '\"'; EXCEPTION WHEN OTHERS THEN NULL; END; "
            "  END LOOP; "
            "END;")
    sqlplus("DROP USER UVTSP CASCADE")
    sqlplus('CREATE USER UVTSP IDENTIFIED BY "' + _vc("UVCAT_ORACLE_USER_PASSWORD") + '" '
            "DEFAULT TABLESPACE USERS QUOTA UNLIMITED ON USERS")
    sqlplus("GRANT CREATE SESSION, RESOURCE TO UVTSP")
    sqlplus("CREATE TABLE UVTSP.UV_T_PT(id NUMBER) "
            "PARTITION BY RANGE(id)("
            "PARTITION P0 VALUES LESS THAN (10), "
            "PARTITION P1 VALUES LESS THAN (20))")

    # ---------- system：DBA_* 路径 ----------
    cid = connect(ORACLE_SYS)
    if check("oracle system 连接", cid is not None, str(cid)):
        try:
            r = get(f"/api/meta/tablespaces?connection_id={cid}")
            names = [t.get("name") for t in r.get("tablespaces", [])]
            check("oracle tablespaces.ok", r.get("ok") is True, preview(r), r)
            check("oracle tablespaces.source=catalog",
                  r.get("source") == "catalog", preview(r), r)
            check("oracle tablespaces 含 SYSTEM 或 USERS",
                  "SYSTEM" in names or "USERS" in names,
                  f"共 {len(names)} 项: {names[:8]}", r)
            users_ts = next((t for t in r.get("tablespaces", [])
                             if t.get("name") == "USERS"), {})
            check("oracle tablespaces.USERS 有大小/已用",
                  isinstance(users_ts.get("size_bytes"), int)
                  and users_ts["size_bytes"] > 0
                  and isinstance(users_ts.get("used_bytes"), int),
                  preview(users_ts), r)

            r = get(f"/api/meta/partitions?connection_id={cid}"
                    f"&schema=UVTSP&table=UV_T_PT")
            parts = r.get("partitions", [])
            pnames = [p.get("partition") for p in parts]
            check("oracle partitions.ok", r.get("ok") is True, preview(r), r)
            check("oracle partitions 返回 2 条", len(parts) == 2,
                  f"{len(parts)} 条: {pnames}", r)
            check("oracle partitions 名字为 P0/P1", pnames == ["P0", "P1"],
                  str(pnames), r)
            check("oracle partitions.high_value",
                  [p.get("high_value") for p in parts] == ["10", "20"],
                  str([p.get("high_value") for p in parts]), r)
        finally:
            disconnect(cid)

    # ---------- 普通用户：USER_* 降级路径 ----------
    cid = connect(ORACLE_USER)
    if not check("oracle 普通用户连接", cid is not None, "UVTSP"):
        return
    try:
        r = get(f"/api/meta/tablespaces?connection_id={cid}")
        names = [t.get("name") for t in r.get("tablespaces", [])]
        check("oracle 普通用户 tablespaces.ok", r.get("ok") is True,
              preview(r), r)
        check("oracle 普通用户 source=user_view",
              r.get("source") == "user_view", preview(r), r)
        check("oracle 普通用户 tablespaces 含 USERS", "USERS" in names,
              str(names), r)

        r = get(f"/api/meta/partitions?connection_id={cid}"
                f"&schema=UVTSP&table=UV_T_PT")
        parts = r.get("partitions", [])
        check("oracle 普通用户 partitions.ok", r.get("ok") is True,
              preview(r), r)
        check("oracle 普通用户 source=user_view",
              r.get("source") == "user_view", preview(r), r)
        check("oracle 普通用户 partitions 返回 2 条",
              [p.get("partition") for p in parts] == ["P0", "P1"],
              str([p.get("partition") for p in parts]), r)
    finally:
        disconnect(cid)
        sqlplus("DROP USER UVTSP CASCADE")


# ======================================================================
# 4. SQL Server
# ======================================================================
def test_mssql(avail):
    print("\n[SQL Server]")
    if not avail.get("sqlserver"):
        skip("sqlserver", "后端未编译或不可用")
        return
    cid = connect(MSSQL)
    if cid is None:
        skip("sqlserver 连接", "SQL Server 容器未启动")
        return
    try:
        r = get(f"/api/meta/tablespaces?connection_id={cid}")
        names = [t.get("name") for t in r.get("tablespaces", [])]
        check("sqlserver tablespaces.ok", r.get("ok") is True, preview(r), r)
        check("sqlserver tablespaces 含 PRIMARY", "PRIMARY" in names,
              str(names), r)
        prim = next((t for t in r.get("tablespaces", [])
                     if t.get("name") == "PRIMARY"), {})
        check("sqlserver PRIMARY 有大小",
              isinstance(prim.get("size_bytes"), int)
              and prim["size_bytes"] > 0, preview(prim), r)

        r = get(f"/api/meta/partitions?connection_id={cid}"
                f"&schema=dbo&table=users")
        check("sqlserver 非分区表 → ok:true + 空数组",
              r.get("ok") is True and r.get("partitions") == [],
              preview(r), r)

        # 建一张分区表验证分区列表
        q(cid, "IF OBJECT_ID('dbo.uv_pt') IS NOT NULL DROP TABLE dbo.uv_pt")
        q(cid, "CREATE PARTITION FUNCTION uv_pt_pf(int) AS RANGE RIGHT "
               "FOR VALUES (10)")
        q(cid, "CREATE PARTITION SCHEME uv_pt_ps AS PARTITION uv_pt_pf "
               "ALL TO ([PRIMARY])")
        r = q(cid, "CREATE TABLE dbo.uv_pt(id int) ON uv_pt_ps(id)")
        check("sqlserver 建分区表", r.get("ok") is True, preview(r), r)
        r = get(f"/api/meta/partitions?connection_id={cid}"
                f"&schema=dbo&table=uv_pt")
        parts = r.get("partitions", [])
        check("sqlserver partitions 返回 2 条", len(parts) == 2,
              f"{len(parts)} 条: {preview(parts)}\n{r}", r)
        # 边界：RANGE RIGHT 只给了一条边界 10，落在分区 1；分区 2 没有上界。
        hvs = [p.get("high_value") for p in parts]
        check("sqlserver partitions 边界值",
              hvs == ["10", None], str(hvs), r)
        check("sqlserver partitions 分区号 1/2",
              [p.get("partition") for p in parts] == ["1", "2"],
              str([p.get("partition") for p in parts]), r)
    finally:
        q(cid, "IF OBJECT_ID('dbo.uv_pt') IS NOT NULL DROP TABLE dbo.uv_pt")
        q(cid, "IF EXISTS (SELECT 1 FROM sys.partition_schemes "
               "WHERE name='uv_pt_ps') DROP PARTITION SCHEME uv_pt_ps")
        q(cid, "IF EXISTS (SELECT 1 FROM sys.partition_functions "
               "WHERE name='uv_pt_pf') DROP PARTITION FUNCTION uv_pt_pf")
        disconnect(cid)


# ======================================================================
# 5. 不支持的后端
# ======================================================================
def test_unsupported(avail):
    print("\n[不支持的后端]")
    cases = [
        ("sqlite", {"kind": "sqlite", "database": "/tmp/uvcat_ts_test.db"}),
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
            skip(f"{kind} 连接", "后端服务不可用")
            continue
        try:
            for label, path in (
                ("tablespaces", f"/api/meta/tablespaces?connection_id={cid}"),
                ("partitions", f"/api/meta/partitions?connection_id={cid}"
                               f"&schema=main&table=t"),
            ):
                r = get(path)
                check(f"{kind} {label} → ok:false + unsupported",
                      r.get("ok") is False and r.get("code") == "unsupported",
                      preview(r), r)
                check(f"{kind} {label} 不返回空数组冒充成功",
                      "tablespaces" not in r and "partitions" not in r,
                      preview(r), r)
        finally:
            disconnect(cid)


# ======================================================================
# main
# ======================================================================
def main():
    print("=" * 70)
    print("表空间 / 分区浏览验收")
    print("=" * 70)

    r = get("/api/backends")
    if not r.get("ok"):
        print("BLOCKED /api/backends 不可用：" + preview(r))
        return 3
    avail = {b["kind"]: b["available"] for b in r.get("backends", [])}

    test_mysql(avail)
    test_pg(avail)
    test_oracle(avail)
    test_mssql(avail)
    test_unsupported(avail)

    print("\n" + "=" * 70)
    if SKIP:
        print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  (跳过 {len(SKIP)} 项)")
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
