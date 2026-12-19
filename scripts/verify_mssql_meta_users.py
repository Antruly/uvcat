#!/usr/bin/env python3
"""SQL Server 登录名 + Oracle / SQL Server 表空间创建验收。

覆盖：
  1. SQL Server `/api/meta/users` 从 sys.server_principals / sys.sql_logins
     读取真实登录名（不再空数组），与 `/api/meta/user_details` 的登录名集合
     一致；字段 name/host/plugin/privileges 齐备，SQL 与 WINDOWS 认证分类正确。
  2. 失败路径有原文：未知 connection_id 返回 ok:false；重复表空间名保留数据库
     原始报错（Oracle ORA-01543 / SQL Server already exists）。
  3. Oracle `/api/create/tablespace`：预览 DDL 转义（标识符/字面量），真实创建
     `CC_TS_76` 并回读 `DBA_TABLESPACES`，再次创建保留 ORA-01543，最后
     `DROP TABLESPACE ... INCLUDING CONTENTS AND DATAFILES` 清理并回读为 0。
  4. SQL Server `/api/create/tablespace`：预览/真实创建文件组 + 数据文件，
     回读 `sys.filegroups` / `sys.database_files`；第二条语句失败时回滚文件组
     并保留数据库原始报错；清理 REMOVE FILE / REMOVE FILEGROUP 并回读为 0。
  5. PostgreSQL 等不支持方言保持明确拒绝（UNSUPPORTED 语义），不伪造成功。

依赖 SQL Server / Oracle 容器；容器不在时对应用例 SKIP，不计失败。
只依赖标准库；服务需已启动（UVCAT_API 可覆盖）。
"""
from verify_creds import cred as _vc
import json
import os
import subprocess
import sys
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
CONTAINER = "uvcat-mssql"
ORACLE_CONTAINER = "uvcat-oracle19c"
PASS, FAIL, SKIP = [], [], []
SECRETS = []


def mask(s):
    for p in SECRETS:
        if p:
            s = str(s).replace(p, "***")
    return s


def post_raw(path, payload, timeout=120):
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")


def get_raw(path, timeout=120):
    try:
        with urllib.request.urlopen(API + path, timeout=timeout) as r:
            return r.status, r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")


def post(path, payload):
    st, raw = post_raw(path, payload)
    try:
        return st, json.loads(raw), raw
    except json.JSONDecodeError:
        return st, {"ok": False, "error": "非 JSON 响应: " + raw[:200]}, raw


def get(path):
    st, raw = get_raw(path)
    try:
        return st, json.loads(raw), raw
    except json.JSONDecodeError:
        return st, {"ok": False, "error": "非 JSON 响应: " + raw[:200]}, raw


def check(name, cond, detail="", raw=None):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    if not cond and raw is not None:
        print("         响应原文: " + mask(str(raw))[:800])
    return cond


def skip(name, reason):
    SKIP.append(name)
    print(f"  [SKIP] {name}  {reason}")


def container_running(name):
    try:
        r = subprocess.run(
            ["docker", "inspect", "-f", "{{.State.Running}}", name],
            capture_output=True, text=True, timeout=20)
        return r.returncode == 0 and r.stdout.strip() == "true"
    except (OSError, subprocess.TimeoutExpired):
        return False


def connect(spec):
    st, r, raw = post("/api/connect", spec)
    if r.get("ok"):
        return r.get("connection_id")
    return None


def disconnect(cid):
    if cid:
        post("/api/disconnect", {"connection_id": cid})


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[1]


print("=" * 70)
print("SQL Server 登录名 + Oracle / SQL Server 表空间验收")
print("=" * 70)

# ---------- 后端可用性 ----------
st, backends, _ = get("/api/backends")
bmap = {b["kind"]: b["available"] for b in backends.get("backends", [])}

# ---------- 1. SQL Server meta/users ----------
print("\n[1] SQL Server /api/meta/users 与 user_details 一致性")
if not container_running(CONTAINER) or not bmap.get("sqlserver"):
    skip("mssql", "SQL Server 容器或后端不可用")
else:
    sa = _vc("UVCAT_MSSQL_PASSWORD")
    SECRETS.append(sa)
    cid = connect({"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                   "user": "sa", "password": sa, "database": "master"})
    if not check("M1 连接 SQL Server", cid is not None):
        skip("mssql", "连接失败")
    else:
        st, r, raw = get("/api/meta/users?connection_id=" + cid)
        users = r.get("users", []) if r.get("ok") else []
        names = [u.get("name") for u in users]
        check("M2 /api/meta/users ok:true 且返回真实登录名（4 条）",
              st == 200 and r.get("ok") is True and len(users) == 4,
              f"names={mask(str(names))}", raw)
        check("M3 sa 出现且 plugin=SQL",
              any(u.get("name") == "sa" and u.get("plugin") == "SQL"
                  for u in users), mask(str(raw)))
        check("M4 WINDOWS 登录插件分类",
              any(u.get("plugin") == "WINDOWS" for u in users),
              mask(str(raw)))
        check("M5 每条字段齐备（user/name/host/plugin/privileges）",
              all(all(k in u for k in ("user", "name", "host", "plugin",
                                       "privileges")) for u in users),
              mask(str(raw)))

        st2, ud, raw2 = get("/api/meta/user_details?connection_id=" + cid)
        ud_names = [u.get("name") for u in ud.get("users", [])] \
            if ud.get("ok") else []
        check("M6 user_details 与 users 登录名集合一致",
              st2 == 200 and ud.get("ok") is True and
              sorted(names) == sorted(ud_names) and len(names) == 4,
              f"users={mask(str(names))} details={mask(str(ud_names))}",
              raw2)

        stx, rx, rawx = get("/api/meta/users?connection_id=c-no-such-conn")
        check("M7 未知连接返回 400 + ok:false 错误原文",
              stx == 400 and rx.get("ok") is False and
              "unknown connection" in rx.get("error", ""),
              f"HTTP {stx}", rawx)

        # ---------- 2. SQL Server 表空间（文件组） ----------
        print("\n[2] SQL Server /api/create/tablespace")
        tmp_db = "uvcat_ts76"
        q(cid, f"IF DB_ID('{tmp_db}') IS NOT NULL "
               f"DROP DATABASE [{tmp_db}]")
        mk = q(cid, f"IF DB_ID('{tmp_db}') IS NULL CREATE DATABASE [{tmp_db}]")
        check("S1 准备临时数据库 uvcat_ts76", mk.get("ok") is True,
              str(mk)[:160])
        ts_cid = connect({"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                          "user": "sa", "password": sa, "database": tmp_db})
        if check("S2 连接临时数据库", ts_cid is not None,
                 (mk.get("error") or "")[:160]):
            st, r, raw = post("/api/create/tablespace", {
                "connection_id": ts_cid, "name": "cc_fg_76",
                "path": "/var/opt/mssql/data/cc_fg_76.ndf", "preview": True})
            sql = r.get("sql", "")
            check("S3 预览生成文件组 + 数据文件完整 DDL",
                  st == 200 and r.get("ok") is True and
                  f"ALTER DATABASE [{tmp_db}] ADD FILEGROUP [cc_fg_76]" in sql and
                  "ADD FILE (NAME = N'cc_fg_76', FILENAME = "
                  "N'/var/opt/mssql/data/cc_fg_76.ndf', SIZE = 16MB, "
                  "FILEGROWTH = 16MB) TO FILEGROUP [cc_fg_76]" in sql,
                  mask(str(raw)))

            st, r, raw = post("/api/create/tablespace", {
                "connection_id": ts_cid, "name": "cc]fg'76",
                "path": "C:\\a'b\\x.ndf", "preview": True})
            sql = r.get("sql", "")
            check("S4 预览转义 [] 标识符与 N'' 字面量",
                  r.get("ok") is True and "[cc]]fg'76]" in sql and
                  r"N'C:\a''b\x.ndf'" in sql,
                  mask(str(raw)))

            st, r, raw = post("/api/create/tablespace", {
                "connection_id": ts_cid, "name": "", "path": "/tmp/x.ndf"})
            check("S5 缺 name → ok:false 明确错误",
                  st == 200 and r.get("ok") is False and
                  "表空间名和路径不能为空" in r.get("error", ""),
                  mask(str(raw)))
            st, r, raw = post("/api/create/tablespace", {
                "connection_id": ts_cid, "name": "cc_fg_76", "path": ""})
            check("S6 缺 path → ok:false 明确错误",
                  st == 200 and r.get("ok") is False and
                  "表空间名和路径不能为空" in r.get("error", ""),
                  mask(str(raw)))

            st, r, raw = post("/api/create/tablespace", {
                "connection_id": ts_cid, "name": "cc_fg_76",
                "path": "/var/opt/mssql/data/cc_fg_76.ndf"})
            sql = r.get("sql", "")
            check("S7 真实创建文件组 + 数据文件 ok:true 且 sql 完整",
                  st == 200 and r.get("ok") is True and
                  f"ALTER DATABASE [{tmp_db}] ADD FILEGROUP [cc_fg_76]" in sql and
                  "ADD FILE (NAME = N'cc_fg_76'" in sql,
                  mask(str(raw)))
            rb = q(ts_cid, "SELECT fg.name, mf.name, mf.physical_name "
                           "FROM sys.filegroups fg JOIN sys.database_files mf "
                           "ON mf.data_space_id=fg.data_space_id "
                           "WHERE fg.name=N'cc_fg_76'")
            check("S8 sys.filegroups / sys.database_files 回读存在",
                  rb.get("ok") is True and
                  rb.get("rows") == [["cc_fg_76", "cc_fg_76",
                                      "/var/opt/mssql/data/cc_fg_76.ndf"]],
                  str(rb.get("rows")))

            st, r, raw = post("/api/create/tablespace", {
                "connection_id": ts_cid, "name": "cc_fg_76",
                "path": "/var/opt/mssql/data/cc_fg_76_b.ndf"})
            check("S9 重复文件组保留数据库原文",
                  st == 200 and r.get("ok") is False and
                  "already exists" in r.get("error", ""), mask(str(raw)))

            st, r, raw = post("/api/create/tablespace", {
                "connection_id": ts_cid, "name": "cc_fg_76_rb",
                "path": "/no/such/dir/cc_fg_76_rb.ndf"})
            err = r.get("error", "")
            check("S10 第二条失败保留原文并回滚文件组",
                  st == 200 and r.get("ok") is False and
                  ("could not be found" in err or "Access is denied" in err or
                   "operating system error" in err) and
                  "已回滚文件组 cc_fg_76_rb" in err, mask(str(raw)))
            rb2 = q(ts_cid, "SELECT COUNT(*) FROM sys.filegroups "
                            "WHERE name=N'cc_fg_76_rb'")
            check("S11 失败回滚后不留文件组",
                  rb2.get("ok") is True and rb2.get("rows") == [["0"]],
                  str(rb2.get("rows")))

            # 清理 SQL Server 测试对象
            rm1 = q(ts_cid, f"ALTER DATABASE [{tmp_db}] REMOVE FILE cc_fg_76")
            rm2 = q(ts_cid, f"ALTER DATABASE [{tmp_db}] REMOVE FILEGROUP cc_fg_76")
            check("S12 REMOVE FILE / REMOVE FILEGROUP 清理成功",
                  rm1.get("ok") is True and rm2.get("ok") is True,
                  f"{rm1.get('error','')} {rm2.get('error','')}")
            rb3 = q(ts_cid, "SELECT "
                    "(SELECT COUNT(*) FROM sys.filegroups WHERE name=N'cc_fg_76'), "
                    "(SELECT COUNT(*) FROM sys.database_files WHERE name=N'cc_fg_76')")
            check("S13 清理后回读 filegroups=0 database_files=0",
                  rb3.get("ok") is True and rb3.get("rows") == [["0", "0"]],
                  str(rb3.get("rows")))
            disconnect(ts_cid)
            q(cid, f"ALTER DATABASE [{tmp_db}] SET SINGLE_USER WITH "
                   f"ROLLBACK IMMEDIATE")
            drop = q(cid, f"DROP DATABASE [{tmp_db}]")
            check("S14 删除临时数据库 uvcat_ts76",
                  drop.get("ok") is True, str(drop)[:160])

        # 会话被 KILL 后目录查询失败：必须把数据库原始报错带出来
        cid2 = connect({"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                        "user": "sa", "password": sa, "database": "master"})
        if cid2:
            sp = q(cid, "SELECT @@SPID")
            if sp.get("ok") and sp.get("rows"):
                spid = sp["rows"][0][0]
                killed = q(cid2, "KILL " + spid)
                stk, rk, rawk = get("/api/meta/users?connection_id=" + cid)
                check("M8 断连/查询失败时保留 SQL 原始报错",
                      killed.get("ok") is True and rk.get("ok") is False and
                      ("ODBC 执行失败" in rk.get("error", "") or
                       "EOF" in rk.get("error", "")),
                      f"HTTP {stk}", rawk)
            disconnect(cid2)
        disconnect(cid)

# ---------- 3. Oracle 表空间 ----------
print("\n[3] Oracle /api/create/tablespace")
if not container_running(ORACLE_CONTAINER) or not bmap.get("oracle"):
    skip("oracle", "Oracle 容器或后端不可用")
else:
    ora_pw = _vc("UVCAT_ORACLE_PASSWORD")
    SECRETS.append(ora_pw)
    cid = connect({"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                   "user": "system", "password": ora_pw,
                   "database": "ORCLPDB"})
    if not check("O1 连接 Oracle", cid is not None):
        skip("oracle", "连接失败")
    else:
        ts_dir = "/opt/oracle/oradata/ORCL"
        ts_file = ts_dir + "/cc_ts_76.dbf"
        # 容器里示例目录不存在时由 oracle 用户创建，清理时再删掉
        try:
            subprocess.run(
                ["docker", "exec", "-u", "oracle", ORACLE_CONTAINER,
                 "mkdir", "-p", ts_dir],
                capture_output=True, text=True, timeout=30)
        except (OSError, subprocess.TimeoutExpired):
            pass
        q(cid, 'BEGIN EXECUTE IMMEDIATE '
               '\'DROP TABLESPACE "CC_TS_76" INCLUDING CONTENTS AND DATAFILES\'; '
               'EXCEPTION WHEN OTHERS THEN NULL; END;')

        st, r, raw = post("/api/create/tablespace", {
            "connection_id": cid, "name": "CC_TS_76", "path": ts_file,
            "preview": True})
        check("O2 预览 Oracle 表空间 DDL",
              st == 200 and r.get("ok") is True and r.get("sql") ==
              'CREATE TABLESPACE "CC_TS_76" DATAFILE \'%s\' '
              'SIZE 16M AUTOEXTEND ON NEXT 16M MAXSIZE UNLIMITED' % ts_file,
              mask(str(raw)))

        st, r, raw = post("/api/create/tablespace", {
            "connection_id": cid, "name": 'CC"TS', "path": "/x/y'a.dbf",
            "preview": True})
        check("O3 预览转义双引号标识符与单引号字面量",
              r.get("ok") is True and
              r.get("sql", "").startswith(
                  'CREATE TABLESPACE "CC""TS" DATAFILE \'/x/y\'\'a.dbf\''),
              mask(str(raw)))

        st, r, raw = post("/api/create/tablespace", {
            "connection_id": cid, "name": "", "path": ts_file})
        check("O4 缺 name → ok:false 明确错误",
              st == 200 and r.get("ok") is False and
              "表空间名和路径不能为空" in r.get("error", ""),
              mask(str(raw)))
        st, r, raw = post("/api/create/tablespace", {
            "connection_id": cid, "name": "CC_TS_76", "path": ""})
        check("O5 缺 path → ok:false 明确错误",
              st == 200 and r.get("ok") is False and
              "表空间名和路径不能为空" in r.get("error", ""),
              mask(str(raw)))

        st, r, raw = post("/api/create/tablespace", {
            "connection_id": cid, "name": "CC_TS_76", "path": ts_file})
        check("O6 真实创建表空间 ok:true 且 sql 为实际执行语句",
              st == 200 and r.get("ok") is True and
              r.get("sql", "").startswith('CREATE TABLESPACE "CC_TS_76" '),
              mask(str(raw)))
        rb = q(cid, "SELECT TABLESPACE_NAME FROM DBA_TABLESPACES "
                    "WHERE TABLESPACE_NAME='CC_TS_76'")
        check("O7 DBA_TABLESPACES 回读存在",
              rb.get("ok") is True and rb.get("rows") == [["CC_TS_76"]],
              str(rb.get("rows")))

        st, r, raw = post("/api/create/tablespace", {
            "connection_id": cid, "name": "CC_TS_76",
            "path": ts_dir + "/cc_ts_76_dup.dbf"})
        check("O8 已存在时保留 ORA-01543 原文",
              st == 200 and r.get("ok") is False and
              "ORA-01543" in r.get("error", ""), mask(str(raw)))

        dr = q(cid, 'DROP TABLESPACE "CC_TS_76" INCLUDING CONTENTS AND DATAFILES')
        check("O9 DROP TABLESPACE 清理成功", dr.get("ok") is True,
              str(dr)[:160])
        rb2 = q(cid, "SELECT COUNT(*) FROM DBA_TABLESPACES "
                     "WHERE TABLESPACE_NAME='CC_TS_76'")
        check("O10 清理后回读为 0",
              rb2.get("ok") is True and rb2.get("rows") == [["0"]],
              str(rb2.get("rows")))
        try:
            subprocess.run(
                ["docker", "exec", "-u", "oracle", ORACLE_CONTAINER,
                 "rmdir", ts_dir],
                capture_output=True, text=True, timeout=30)
        except (OSError, subprocess.TimeoutExpired):
            pass
        disconnect(cid)

# ---------- 4. 不支持的后端保持明确拒绝（PostgreSQL） ----------
print("\n[4] 不支持方言（PostgreSQL）保持明确拒绝")
if not bmap.get("postgres"):
    skip("postgres", "PostgreSQL 后端不可用")
else:
    try:
        pg_pw = _vc("UVCAT_PG_PASSWORD")
    except RuntimeError:
        pg_pw = None
    if not pg_pw:
        skip("postgres", "缺少 PG 口令")
    else:
        SECRETS.append(pg_pw)
        cid = connect({"kind": "postgres", "host": "127.0.0.1", "port": 5432,
                       "user": "dev", "password": pg_pw,
                       "database": "uvcat_pg"})
        if not cid:
            skip("postgres", "连接失败")
        else:
            st, r, raw = post("/api/create/tablespace", {
                "connection_id": cid, "name": "cc_ts_76",
                "path": "/tmp/cc_ts_76"})
            check("P1 PostgreSQL tablespace → ok:false 明确不支持",
                  st == 200 and r.get("ok") is False and
                  "不支持表空间创建" in r.get("error", ""),
                  mask(str(raw)))
            disconnect(cid)

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
if FAIL:
    print("\n失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 70)
sys.exit(1 if FAIL else 0)
