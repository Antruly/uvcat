#!/usr/bin/env python3
"""多语句查询返回多个结果集（`/api/query`）—— MySQL / PostgreSQL / SQLite / Oracle。

判据（与任务单一致）：

  1. 每个后端：3 条 SELECT → `results` 长度 3、值各自正确；兼容字段
     `columns` / `rows` 等于 `results[0]`；
  2. 第 2 条写坏 → `ok:false` 且 `failed_index==1`（0 起）；
  3. `atomic:true` 时整批包一个事务：第 1 条的写入被回滚（真查一次）；
     `atomic:false` 时第 1 条的写入留下（对照）；
  4. Oracle 边界：`SELECT ';' FROM dual`（引号内分号）、`-- ;` 注释行、
     `BEGIN NULL; END;` 块 —— 切分必须与"分号分隔"一致，不多切也不少切。
  5. PostgreSQL 美元引用 `$$ a;b $$` 不被切开。

依赖（与全量验收一致）：uvcat 在 127.0.0.1:8730；MySQL/PG 容器；
Oracle 容器 uvcat-oracle19c。各后端不可用只打 `[SKIP]`。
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
SQLITE_PATH = "/tmp/uvcat_multi_test.db"
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": os.environ.get("UVCAT_ORACLE_USER", "system"),
          "password": os.environ.get("UVCAT_ORACLE_PASSWORD", _vc("UVCAT_ORACLE_PASSWORD")),
          "database": os.environ.get("UVCAT_ORACLE_DB", "ORCLPDB")}

PASS, FAIL, SKIP = [], [], []
SECRETS = [MYSQL["password"], PG["password"], ORACLE["password"]]


def mask(text):
    text = str(text)
    for s in SECRETS:
        if s:
            text = text.replace(s, "***")
    return text


def _request(path, payload=None, method=None, timeout=180):
    data = None
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method=method or ("POST" if data is not None else "GET"))
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read().decode("utf-8", "replace")


def post(path, payload, timeout=180):
    return json.loads(_request(path, payload, "POST", timeout))


def get(path, timeout=60):
    return json.loads(_request(path, None, "GET", timeout))


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                          ("  " + mask(detail)) if detail else ""))
    return bool(cond)


def skip(name, reason):
    SKIP.append(name)
    print("  [SKIP] %s  %s" % (name, mask(reason)))


def one_line(text, limit=260):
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
        return True
    return next((b["available"] for b in r["backends"] if b["kind"] == kind),
                False)


def connect(spec):
    return post("/api/connect", spec)


def q(conn, sql, extra=None):
    payload = {"connection_id": conn, "sql": sql}
    if extra:
        payload.update(extra)
    return post("/api/query", payload)


def values_of(rs, idx):
    """results[idx] 的第一行第一列（越界返回 None）。"""
    try:
        return rs["results"][idx]["rows"][0][0]
    except (KeyError, IndexError, TypeError):
        return None


# --------------------------------------------------------------------------
# 通用用例：3 条 SELECT / 兼容字段 / 失败下标 / atomic 回滚
# --------------------------------------------------------------------------

def run_selects(label, conn):
    r = q(conn, "SELECT 1 AS a; SELECT 2 AS b; SELECT 3 AS c")
    ok = (r.get("ok") is True and isinstance(r.get("results"), list)
          and len(r["results"]) == 3
          and [values_of(r, i) for i in range(3)] == ["1", "2", "3"])
    check("%s 三条 SELECT → results 长度 3" % label, ok,
          one_line(r.get("error") or str(r.get("results"))))
    check("%s 兼容字段等于 results[0]" % label,
          r.get("columns") == r["results"][0]["columns"]
          and (r.get("rows") or []) == r["results"][0]["rows"],
          "rows=%r results[0].rows=%r" % (
              (r.get("rows") or [])[:1], r["results"][0]["rows"][:1]))
    check("%s total==3" % label, r.get("total") == 3, str(r.get("total")))

    # 第 2 条写坏 → ok:false / failed_index==1；第 1 条的结果保留
    r = q(conn, "SELECT 1 AS a; SELECT * FROM uvcat_no_such_table_zzz; SELECT 3")
    check("%s 第 2 条坏 → ok:false + failed_index==1" % label,
          r.get("ok") is False and r.get("failed_index") == 1,
          one_line(r))
    check("%s 失败前那条的结果保留" % label,
          [values_of(r, 0)] == ["1"] and r.get("executed") == 1,
          one_line(str(r.get("results"))))


def run_atomic(label, conn, create_ddl, insert_sql, count_sql, cleanup_ddl):
    """atomic=true 时失败整体回滚；atomic=false 时前面的写入留下。"""
    for ddl in create_ddl:
        q(conn, ddl)

    # atomic=false：第 1 条写入落库（对照）。
    r = q(conn, insert_sql + "; SELECT * FROM uvcat_no_such_table_zzz",
          {"atomic": False})
    check("%s atomic=false 失败 ok:false/failed_index==1" % label,
          r.get("ok") is False and r.get("failed_index") == 1, one_line(r))
    cnt = q(conn, count_sql)
    left = cnt["rows"][0][0] if cnt.get("ok") and cnt.get("rows") else None
    check("%s atomic=false 前面的写入留下" % label, left == "1",
          "count=%r" % (left,))
    q(conn, "DELETE FROM uvcat_multi_t")

    # atomic=true：整批回滚，表里 0 行。
    r = q(conn, insert_sql + "; SELECT * FROM uvcat_no_such_table_zzz",
          {"atomic": True})
    check("%s atomic=true 失败 ok:false + rolled_back" % label,
          r.get("ok") is False and r.get("rolled_back") is True,
          one_line(r))
    cnt = q(conn, count_sql)
    left = cnt["rows"][0][0] if cnt.get("ok") and cnt.get("rows") else None
    check("%s atomic=true 第 1 条写入被回滚（真查一次）" % label, left == "0",
          "count=%r" % (left,))

    for ddl in cleanup_ddl:
        q(conn, ddl)


# --------------------------------------------------------------------------
# MySQL
# --------------------------------------------------------------------------

def run_mysql():
    print("\n[MySQL]")
    if not backend_available("mysql"):
        skip("mysql", "构建里 mysql 后端不可用（GET /api/backends）"); return
    if not container_running("devdb-mysql"):
        skip("mysql", "容器 devdb-mysql 不在跑"); return
    r = connect(MYSQL)
    if not r.get("ok"):
        skip("mysql", "连不上：" + one_line(r.get("error")))
        return
    conn = r["connection_id"]
    try:
        run_selects("mysql", conn)
        run_atomic(
            "mysql", conn,
            ["DROP TABLE IF EXISTS uvcat_multi_t",
             "CREATE TABLE uvcat_multi_t(id INT PRIMARY KEY, v VARCHAR(20))"],
            "INSERT INTO uvcat_multi_t VALUES(1,'a')",
            "SELECT COUNT(*) FROM uvcat_multi_t",
            ["DROP TABLE IF EXISTS uvcat_multi_t"])
        # 字符串里的分号不切
        r = q(conn, "SELECT ';' AS s; SELECT 2 AS n")
        check("mysql 单引号里的分号不切",
              r.get("ok") is True and len(r.get("results") or []) == 2
              and values_of(r, 0) == ";" and values_of(r, 1) == "2",
              one_line(r))
    finally:
        q(conn, "DROP TABLE IF EXISTS uvcat_multi_t")
        post("/api/disconnect", {"connection_id": conn})


# --------------------------------------------------------------------------
# PostgreSQL
# --------------------------------------------------------------------------

def run_pg():
    print("\n[PostgreSQL]")
    if not backend_available("postgres"):
        skip("pg", "构建里 postgres 后端不可用（GET /api/backends）"); return
    if not container_running("devdb-postgres"):
        skip("pg", "容器 devdb-postgres 不在跑"); return
    r = connect(PG)
    if not r.get("ok"):
        skip("pg", "连不上：" + one_line(r.get("error")))
        return
    conn = r["connection_id"]
    try:
        run_selects("pg", conn)
        run_atomic(
            "pg", conn,
            ["DROP TABLE IF EXISTS uvcat_multi_t",
             "CREATE TABLE uvcat_multi_t(id INT PRIMARY KEY, v VARCHAR(20))"],
            "INSERT INTO uvcat_multi_t VALUES(1,'a')",
            "SELECT COUNT(*) FROM uvcat_multi_t",
            ["DROP TABLE IF EXISTS uvcat_multi_t"])
        # 美元引用里的分号不切
        r = q(conn, "SELECT $$a;b$$ AS s; SELECT 2 AS n")
        check("pg $$ 美元引用里的分号不切",
              r.get("ok") is True and len(r.get("results") or []) == 2
              and values_of(r, 0) == "a;b" and values_of(r, 1) == "2",
              one_line(r))
    finally:
        q(conn, "DROP TABLE IF EXISTS uvcat_multi_t")
        post("/api/disconnect", {"connection_id": conn})


# --------------------------------------------------------------------------
# SQLite
# --------------------------------------------------------------------------

def run_sqlite():
    print("\n[SQLite]")
    if not backend_available("sqlite"):
        skip("sqlite", "构建里 sqlite 后端不可用（GET /api/backends）"); return
    if os.path.exists(SQLITE_PATH):
        os.remove(SQLITE_PATH)
    r = connect({"kind": "sqlite", "database": SQLITE_PATH})
    if not r.get("ok"):
        skip("sqlite", "连不上：" + one_line(r.get("error")))
        return
    conn = r["connection_id"]
    try:
        run_selects("sqlite", conn)
        run_atomic(
            "sqlite", conn,
            ["CREATE TABLE uvcat_multi_t(id INTEGER PRIMARY KEY, v TEXT)"],
            "INSERT INTO uvcat_multi_t VALUES(1,'a')",
            "SELECT COUNT(*) FROM uvcat_multi_t",
            ["DROP TABLE IF EXISTS uvcat_multi_t"])
    finally:
        post("/api/disconnect", {"connection_id": conn})


# --------------------------------------------------------------------------
# Oracle（边界切分）
# --------------------------------------------------------------------------

def run_oracle():
    print("\n[Oracle]")
    if not backend_available("oracle"):
        skip("oracle", "构建里 oracle 后端不可用（GET /api/backends）"); return
    if not container_running("uvcat-oracle19c"):
        skip("oracle", "容器 uvcat-oracle19c 不在跑"); return
    r = connect(ORACLE)
    if not r.get("ok"):
        skip("oracle", "连不上：" + one_line(r.get("error")))
        return
    conn = r["connection_id"]
    try:
        r = q(conn, "SELECT 1 FROM dual; SELECT 2 FROM dual")
        check("oracle SELECT 1; SELECT 2 → 2 个结果集",
              r.get("ok") is True and len(r.get("results") or []) == 2
              and values_of(r, 0) == "1" and values_of(r, 1) == "2",
              one_line(r))

        # 单条语句仍走旧路径（不改单语句行为）：没有 results 字段，值是 ';'
        r = q(conn, "SELECT ';' AS s FROM dual")
        check("oracle 单条 SELECT ';' 走旧路径（无 results、值为 ;）",
              r.get("ok") is True and "results" not in r
              and (r.get("rows") or [["", ""]])[0][0] == ";",
              one_line(r))

        # 引号内的分号：不能切成两条
        r = q(conn, "SELECT ';' AS s FROM dual; SELECT 2 AS n FROM dual")
        check("oracle 单引号里的分号不切（多语句）",
              r.get("ok") is True and len(r.get("results") or []) == 2
              and values_of(r, 0) == ";" and values_of(r, 1) == "2",
              one_line(r))

        # -- 行注释里的分号
        r = q(conn, "-- ;\nSELECT 7 AS v FROM dual; SELECT 8 AS w FROM dual")
        check("oracle -- 注释行里的分号不切",
              r.get("ok") is True and len(r.get("results") or []) == 2
              and values_of(r, 0) == "7" and values_of(r, 1) == "8",
              one_line(r))

        # /* */ 块注释里的分号
        r = q(conn, "/* ; */ SELECT 9 AS v FROM dual; SELECT 10 AS w FROM dual")
        check("oracle /* */ 块注释里的分号不切",
              r.get("ok") is True and len(r.get("results") or []) == 2
              and values_of(r, 0) == "9" and values_of(r, 1) == "10",
              one_line(r))

        # PL/SQL 块里的分号不切；后面还能接一条语句
        r = q(conn, "BEGIN NULL; END; SELECT 42 AS v FROM dual")
        check("oracle BEGIN NULL; END; 块不切（块 + 1 条 SELECT → 2 个结果）",
              r.get("ok") is True and len(r.get("results") or []) == 2
              and values_of(r, 1) == "42",
              one_line(r))

        # 只有 PL/SQL 块：单条语句走旧路径，成功、无 results
        r = q(conn, "BEGIN NULL; END;")
        check("oracle 纯 BEGIN 块走旧路径（成功、无 results）",
              r.get("ok") is True and "results" not in r, one_line(r))
    finally:
        post("/api/disconnect", {"connection_id": conn})


def main():
    print("=" * 70)
    print("多语句查询验收（/api/query results[]）")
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
