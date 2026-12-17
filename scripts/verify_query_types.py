#!/usr/bin/env python3
"""结果集列类型验收（`/api/query` 的 `columns[].type` / `type_name`）。

钉住三件事：

  1. `columns[i].type` **非空**，且落在通用档集合里；
  2. `columns[i].type_name` 有值才出现（空串时整个字段不输出）；
  3. DECIMAL 列的原生名与后端对得上：MySQL 含 `decimal`、PG 含 `numeric`、
     Oracle 含 `NUMBER`（Oracle 走 ODBC，驱动不上报原生名时由 uvcat 按
     Oracle 的规范名 `NUMBER` 兜底）。

建一张覆盖 `INT / DECIMAL(18,2) / VARCHAR / TEXT / DATETIME / BLOB / JSON`
的表，MySQL、PostgreSQL、SQLite 三家真跑；Oracle / SQL Server 容器可用时
一并跑。容器/后端不可用只打 `[SKIP]`，不影响其他后端。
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

MYSQL = {
    "kind": "mysql", "host": "127.0.0.1", "port": 3306,
    "user": os.environ.get("UVCAT_MYSQL_USER", "dev"),
    "password": os.environ.get("UVCAT_MYSQL_PASSWORD", _vc("UVCAT_MYSQL_PASSWORD")),
    "database": os.environ.get("UVCAT_MYSQL_DB", "uvcat_test"),
}
PG = {
    "kind": "postgres", "host": "127.0.0.1", "port": 5432,
    "user": os.environ.get("UVCAT_PG_USER", "dev"),
    "password": os.environ.get("UVCAT_PG_PASSWORD",
                               _vc("UVCAT_PG_PASSWORD")),
    "database": os.environ.get("UVCAT_PG_DB", "uvcat_pg"),
}
SQLITE_PATH = "/tmp/uvcat_coltypes.db"
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}
MSSQL = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
         "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}

# 与 src/db/column_meta.h 的 generic_type_name() 一一对应
# （docs/API-ALIGNMENT.md C15 附表）。
GENERIC = {
    "integer", "double", "bool", "text", "blob", "date", "time",
    "datetime", "timestamp_tz", "decimal", "json", "array", "unknown",
}

PASS, FAIL, SKIP = [], [], []
SECRETS = [MYSQL["password"], PG["password"], ORACLE["password"],
           MSSQL["password"]]


def mask(text):
    text = str(text)
    for s in SECRETS:
        if s:
            text = text.replace(s, "***")
    return text


def _request(path, payload=None, method=None, timeout=120):
    data = None
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method=method or ("POST" if data is not None else "GET"))
    with urllib.request.urlopen(req, timeout=timeout) as r:
        # 统一 UTF-8；非法字节替换掉比整条判据崩掉好（错误信息里的驱动垃圾）。
        return r.read().decode("utf-8", "replace")


def post(path, payload=None, timeout=120):
    return json.loads(_request(path, payload, "POST", timeout))


def get(path, timeout=60):
    return json.loads(_request(path, None, "GET", timeout))


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                          ("  " + mask(detail)) if detail else ""))
    return bool(cond)


def info(text):
    print("  [INFO] " + mask(text))


def skip(name, reason):
    SKIP.append(name)
    print("  [SKIP] %s  %s" % (name, mask(reason)))


def one_line(text, limit=200):
    text = " ".join(str(text).split())
    return text if len(text) <= limit else text[:limit] + "…"


def container_running(name):
    try:
        r = subprocess.run(
            ["docker", "inspect", "-f", "{{.State.Running}}", name],
            capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return False
    return r.returncode == 0 and r.stdout.strip() == "true"


def backend_available(kind):
    try:
        r = get("/api/backends")
    except (urllib.error.URLError, OSError):
        return True  # 探测失败时交给连接那一步报错
    for b in r.get("backends", []):
        if b.get("kind") == kind:
            return bool(b.get("available"))
    return True


def connect(spec):
    r = post("/api/connect", dict(spec))
    return r.get("connection_id") if r.get("ok") else None


def disconnect(conn):
    try:
        post("/api/disconnect", {"connection_id": conn})
    except Exception:  # noqa: BLE001 —— 清理失败不改变判据
        pass


def q(conn, sql, params=None):
    p = {"connection_id": conn, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


def drop_quietly(conn, sql):
    try:
        q(conn, sql)
    except Exception:  # noqa: BLE001
        pass


def columns_by_name(rs):
    return {(c.get("name") or "").lower(): c for c in (rs.get("columns") or [])}


def assert_columns(prefix, rs, expect):
    """expect: 列名（小写）→ 允许的通用档集合。"""
    if not check(prefix + " 查询成功", rs.get("ok") is True,
                 one_line(rs.get("error", ""))):
        return None
    cols = rs.get("columns") or []
    if not check(prefix + " 列数 = %d" % len(expect), len(cols) == len(expect),
                 "%d 列：%s" % (len(cols), [c.get("name") for c in cols])):
        return None
    ok = True
    seen = set()
    for c in cols:
        name = (c.get("name") or "").lower()
        seen.add(name)
        t = c.get("type")
        ok &= check("%s [%s].type 非空" % (prefix, c.get("name")), bool(t),
                    repr(t))
        ok &= check("%s [%s].type 在通用档集合" % (prefix, c.get("name")),
                    t in GENERIC, repr(t))
        allowed = expect.get(name)
        ok &= check("%s [%s].type 落在期望档" % (prefix, c.get("name")),
                    allowed is not None and t in allowed,
                    "期望 %s，实际 %r"
                    % (sorted(allowed) if allowed else "（无此列）", t))
    ok &= check(prefix + " 覆盖全部期望列", seen == set(expect),
                "缺 %s" % sorted(set(expect) - seen))
    return columns_by_name(rs) if ok else None


def require_type_name(prefix, cols, column, needles):
    """原生名必须存在且含任一 needle（硬判据）。"""
    c = (cols or {}).get(column.lower())
    if not c:
        return check(prefix + " 找到列 " + column, False)
    tn = c.get("type_name")
    if not check(prefix + " [%s].type_name 存在且非空" % column, bool(tn),
                 json.dumps(cols.get(column.lower()), ensure_ascii=False)):
        return False
    low = tn.lower()
    return check(prefix + " [%s].type_name 含 %s" % (column, needles),
                 any(n.lower() in low for n in needles), repr(tn))


def optional_type_name(prefix, cols, column, needles, why_missing):
    """驱动能报就断言，报不了显式 INFO —— 不把「没报」静默当通过。"""
    c = (cols or {}).get(column.lower())
    tn = c.get("type_name") if c else None
    if not tn:
        info("%s [%s].type_name 缺席：%s" % (prefix, column, why_missing))
        return
    low = tn.lower()
    check(prefix + " [%s].type_name 含 %s" % (column, needles),
          any(n.lower() in low for n in needles), repr(tn))


# ---------------------------------------------------------------------------
# 各后端
# ---------------------------------------------------------------------------

def run_mysql():
    print("\n-- MySQL --")
    if not backend_available("mysql"):
        skip("mysql", "构建里 mysql 后端不可用（GET /api/backends）")
        return
    if not container_running("devdb-mysql"):
        skip("mysql", "容器 devdb-mysql 不在跑")
        return
    conn = connect(MYSQL)
    if not conn:
        check("mysql 连接", False)
        return
    try:
        drop_quietly(conn, "DROP TABLE IF EXISTS uv_coltype")
        r = q(conn,
              "CREATE TABLE uv_coltype ("
              "id INT PRIMARY KEY, price DECIMAL(18,2), name VARCHAR(50), "
              "body TEXT, created_at DATETIME, payload JSON, blob_col BLOB)")
        if not check("mysql 建表", r.get("ok") is True, one_line(r.get("error", ""))):
            return
        q(conn, "INSERT INTO uv_coltype VALUES "
                "(1, 1234.56, 'x', 'hello', '2026-01-02 03:04:05', "
                "'{\"k\": 1}', X'414243')")
        rs = q(conn, "SELECT id, price, name, body, created_at, payload, "
                     "blob_col FROM uv_coltype")
        cols = assert_columns("mysql", rs, {
            "id": {"integer"},
            "price": {"decimal"},
            "name": {"text"},
            "body": {"text"},
            "created_at": {"datetime"},
            "payload": {"json", "text"},
            "blob_col": {"blob"},
        })
        if cols:
            require_type_name("mysql", cols, "price", ["decimal"])
            require_type_name("mysql", cols, "name", ["varchar", "char", "text"])
    finally:
        drop_quietly(conn, "DROP TABLE IF EXISTS uv_coltype")
        disconnect(conn)


def run_pg():
    print("\n-- PostgreSQL --")
    if not backend_available("postgres"):
        skip("pg", "构建里 postgres 后端不可用（GET /api/backends）")
        return
    if not container_running("devdb-postgres"):
        skip("pg", "容器 devdb-postgres 不在跑")
        return
    conn = connect(PG)
    if not conn:
        check("pg 连接", False)
        return
    try:
        drop_quietly(conn, "DROP TABLE IF EXISTS uv_coltype")
        r = q(conn,
              "CREATE TABLE uv_coltype ("
              "id INTEGER PRIMARY KEY, price NUMERIC(18,2), name VARCHAR(50), "
              "body TEXT, created_at TIMESTAMP, payload JSONB, "
              "blob_col BYTEA)")
        if not check("pg 建表", r.get("ok") is True, one_line(r.get("error", ""))):
            return
        q(conn, "INSERT INTO uv_coltype VALUES "
                "(1, 1234.56, 'x', 'hello', '2026-01-02 03:04:05', "
                "'{\"k\": 1}', decode('414243', 'hex'))")
        rs = q(conn, "SELECT id, price, name, body, created_at, payload, "
                     "blob_col FROM uv_coltype")
        cols = assert_columns("pg", rs, {
            "id": {"integer"},
            "price": {"decimal"},
            "name": {"text"},
            "body": {"text"},
            "created_at": {"datetime", "timestamp_tz"},
            "payload": {"json"},
            "blob_col": {"blob"},
        })
        if cols:
            # PG 的 typmod 不进 pg_type_name()（只按 OID 报名字），所以断言
            # 含 numeric 即可。
            require_type_name("pg", cols, "price", ["numeric"])
            require_type_name("pg", cols, "payload", ["json"])
            require_type_name("pg", cols, "blob_col", ["bytea"])
    finally:
        drop_quietly(conn, "DROP TABLE IF EXISTS uv_coltype")
        disconnect(conn)


def run_sqlite():
    print("\n-- SQLite --")
    if not backend_available("sqlite"):
        check("sqlite 后端可用", False)
        return
    try:
        if os.path.exists(SQLITE_PATH):
            os.remove(SQLITE_PATH)
    except OSError:
        pass
    conn = connect({"kind": "sqlite", "database": SQLITE_PATH})
    if not check("sqlite 连接", bool(conn)):
        return
    try:
        r = q(conn,
              "CREATE TABLE uv_coltype ("
              "id INTEGER PRIMARY KEY, price DECIMAL(18,2), name VARCHAR(50), "
              "body TEXT, created_at DATETIME, payload JSON, blob_col BLOB)")
        if not check("sqlite 建表", r.get("ok") is True, one_line(r.get("error", ""))):
            return
        q(conn, "INSERT INTO uv_coltype VALUES "
                "(1, 1234.56, 'x', 'hello', '2026-01-02 03:04:05', "
                "'{\"k\": 1}', X'414243')")
        rs = q(conn, "SELECT id, price, name, body, created_at, payload, "
                     "blob_col FROM uv_coltype")
        assert_columns("sqlite", rs, {
            "id": {"integer"},
            "price": {"decimal", "double"},
            "name": {"text"},
            "body": {"text"},
            "created_at": {"datetime", "text"},
            "payload": {"json"},
            "blob_col": {"blob"},
        })
        # SQLite 是动态类型：类型按每一格判，驱动不提供稳定的原生类型名，
        # type_name 缺席属预期，这里只断言 type 非空/在档内。
    finally:
        disconnect(conn)
        try:
            os.remove(SQLITE_PATH)
        except OSError:
            pass


def run_oracle():
    print("\n-- Oracle --")
    if not backend_available("oracle"):
        skip("oracle", "构建里 oracle 后端不可用（GET /api/backends）")
        return
    if not container_running("uvcat-oracle19c"):
        skip("oracle", "容器 uvcat-oracle19c 不在跑")
        return
    conn = connect(ORACLE)
    if not conn:
        skip("oracle", "连不上（容器在跑但登录失败？）")
        return
    try:
        drop_quietly(conn, "DROP TABLE uv_coltype")
        r = q(conn,
              "CREATE TABLE uv_coltype ("
              "id NUMBER(10) PRIMARY KEY, price NUMBER(18,2), "
              "name VARCHAR2(50), body CLOB, created_at TIMESTAMP, "
              "payload VARCHAR2(4000), blob_col BLOB)")
        if not check("oracle 建表", r.get("ok") is True, one_line(r.get("error", ""))):
            return
        q(conn, "INSERT INTO uv_coltype VALUES "
                "(1, 1234.56, 'x', 'hello', "
                "TIMESTAMP '2026-01-02 03:04:05', '{\"k\": 1}', "
                "UTL_RAW.CAST_TO_RAW('ABC'))")
        q(conn, "COMMIT")
        rs = q(conn, "SELECT id, price, name, body, created_at, payload, "
                     "blob_col FROM uv_coltype")
        cols = assert_columns("oracle", rs, {
            "id": {"decimal", "integer"},
            "price": {"decimal"},
            "name": {"text"},
            "body": {"text"},
            "created_at": {"datetime", "timestamp_tz"},
            "payload": {"text"},
            "blob_col": {"blob"},
        })
        if cols:
            require_type_name("oracle", cols, "price", ["NUMBER"])
    finally:
        drop_quietly(conn, "DROP TABLE uv_coltype")
        disconnect(conn)


def run_mssql():
    print("\n-- SQL Server --")
    if not backend_available("sqlserver"):
        skip("sqlserver", "构建里 sqlserver 后端不可用（GET /api/backends）")
        return
    if not container_running("uvcat-mssql"):
        skip("sqlserver", "容器 uvcat-mssql 不在跑")
        return
    conn = connect(MSSQL)
    if not conn:
        skip("sqlserver", "连不上（容器在跑但登录失败？）")
        return
    try:
        drop_quietly(conn, "DROP TABLE uv_coltype")
        r = q(conn,
              "CREATE TABLE uv_coltype ("
              "id INT PRIMARY KEY, price DECIMAL(18,2), name NVARCHAR(50), "
              "body NVARCHAR(MAX), created_at DATETIME2, "
              "payload NVARCHAR(MAX), blob_col VARBINARY(16))")
        if not check("sqlserver 建表", r.get("ok") is True,
                     one_line(r.get("error", ""))):
            return
        q(conn, "INSERT INTO uv_coltype VALUES "
                "(1, 1234.56, N'x', N'hello', '2026-01-02 03:04:05', "
                "N'{\"k\": 1}', 0x414243)")
        rs = q(conn, "SELECT id, price, name, body, created_at, payload, "
                     "blob_col FROM uv_coltype")
        cols = assert_columns("sqlserver", rs, {
            "id": {"integer"},
            "price": {"decimal"},
            "name": {"text"},
            "body": {"text"},
            "created_at": {"datetime"},
            "payload": {"text", "json"},
            "blob_col": {"blob"},
        })
        if cols:
            optional_type_name(
                "sqlserver", cols, "price", ["decimal", "numeric"],
                "当前 libuvcpp 的 ODBC 驱动未上报 native_type_name")
    finally:
        drop_quietly(conn, "DROP TABLE uv_coltype")
        disconnect(conn)


def main():
    print("=" * 70)
    print("结果集列类型验收（/api/query 的 columns[].type / type_name）")
    print("=" * 70)
    try:
        get("/api/backends")
    except (urllib.error.URLError, OSError) as e:
        print("  [FAIL] 服务不可达（%s）：%s" % (API, one_line(e)))
        print("\n" + "=" * 70)
        print("PASS 0  FAIL 1  SKIP 0")
        return 1

    run_mysql()
    run_pg()
    run_sqlite()
    run_oracle()
    run_mssql()

    print("\n" + "=" * 70)
    print("PASS %d  FAIL %d  SKIP %d" % (len(PASS), len(FAIL), len(SKIP)))
    if FAIL:
        print("失败项:")
        for f in FAIL:
            print("  ✗", f)
    if SKIP:
        print("跳过项:")
        for s in SKIP:
            print("  -", s)
    print("=" * 70)
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
