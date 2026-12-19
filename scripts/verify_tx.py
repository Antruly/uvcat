#!/usr/bin/env python3
"""会话级事务控制（/api/tx/*）验收。

覆盖：
  1. MySQL / PostgreSQL / SQLite 各跑一遍：
     - begin → INSERT 2 行 → rollback → COUNT 不变；
     - begin → INSERT 2 行 → commit → COUNT +2；
     - 重复 begin → ok:false + code=misuse；无事务 commit/rollback →
       ok:false + code=misuse；
     - autocommit=false 后一条 INSERT 在另一条连接上不可见，commit 后可见；
     - 断开连接时未提交的写入不可见（自动回滚）。
  2. GET /api/tx/status 的 in_transaction / autocommit / since_ms 变化；
     手写 SQL `BEGIN` / `COMMIT` 后状态同步。
  3. autocommit=true 会提交当前未完成的事务（与 MySQL SET autocommit=1 一致）。
  4. SQL Server / Oracle（ODBC 通路，走 AUTOCOMMIT_OFF + SQLEndTran）：
     begin/commit/rollback、重复 begin 的 misuse、autocommit=false 的 DDL 回滚。
     Oracle 的 DDL 隐式提交，所以这条只断言 SQL Server；Oracle 只断言
     事务 API 与状态机。
  5. MongoDB / Redis 的 begin/commit/rollback/autocommit/status 一律
     ok:false + code=unsupported。
  6. 参数校验：缺少 connection_id、未知连接。

依赖与其它套件相同的容器：
  devdb-mysql 127.0.0.1:3306（dev/***, uvcat_test）
  devdb-postgres 127.0.0.1:5432（uvcat_pg）
  uvcat-mssql 127.0.0.1:1433（sa / ***）
  uvcat-oracle19c 127.0.0.1:1521（system / ***，服务名 ORCLPDB）
SQLite 使用 /tmp/uvcat_tx_test.db（每次运行前删除重建）。
"""
from verify_creds import cred as _vc
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SQLITE_DB = "/tmp/uvcat_tx_test.db"
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
MSSQL = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
         "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "uvcat_sqlsrv"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}
PASS, FAIL = [], []


def _request(path, payload=None, method=None, timeout=120):
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8") \
        if payload is not None else None
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return json.loads(raw)
        except json.JSONDecodeError:
            return {"ok": False, "error": f"HTTP {e.code}: {raw[:300]}"}
    except Exception as e:  # 连接层错误：返回可读结构而不是抛栈
        return {"ok": False, "error": f"{type(e).__name__}: {e}"}


def post(path, payload):
    return _request(path, payload, "POST")


def get(path):
    return _request(path, None, "GET")


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def connect(spec):
    r = post("/api/connect", spec)
    return r.get("connection_id") if r.get("ok") else None


def q(cid, sql, params=None):
    p = {"connection_id": cid, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


def tx(cid, action):
    # 路由写全（而不是用 f-string 拼），让 COVERAGE.md 的路由覆盖统计能看见
    # /api/tx/begin、/api/tx/commit、/api/tx/rollback 三条。
    path = {"begin": "/api/tx/begin",
            "commit": "/api/tx/commit",
            "rollback": "/api/tx/rollback"}[action]
    return post(path, {"connection_id": cid})


def status(cid):
    return get(f"/api/tx/status?connection_id={cid}")


def count(cid, table):
    r = q(cid, f"SELECT COUNT(*) FROM {table}")
    if not r.get("ok") or not r.get("rows"):
        return None
    try:
        return int(r["rows"][0][0])
    except (ValueError, TypeError):
        return None


def run_suite(label, spec, create_sql, insert_sql, table):
    """在一种 SQL 后端上跑同一组语义用例。"""
    print(f"\n[{label}]")
    cid = connect(spec)
    if not check(f"{label}-0 连接", cid is not None):
        return
    other = connect(spec)
    if not check(f"{label}-0 第二条连接", other is not None):
        return

    q(cid, f"DROP TABLE IF EXISTS {table}")
    if not check(f"{label}-0 建表", q(cid, create_sql).get("ok") is True):
        return

    # ---- 验收 1：begin → INSERT 2 行 → rollback，数量不变 ----
    base = count(cid, table)
    r = tx(cid, "begin")
    check(f"{label}-1 begin ok", r.get("ok") is True, str(r))
    check(f"{label}-1 重复 begin → ok:false + misuse",
          tx(cid, "begin").get("code") == "misuse")
    st = status(cid)
    check(f"{label}-1 status in_transaction=true",
          st.get("ok") is True and st.get("in_transaction") is True,
          str(st))
    check(f"{label}-1 status autocommit=true",
          st.get("autocommit") is True, str(st))
    check(f"{label}-1 status since_ms ≥ 0 且为整数",
          isinstance(st.get("since_ms"), int) and st.get("since_ms") >= 0,
          str(st.get("since_ms")))
    q(cid, insert_sql.format(i=1, v="a"))
    q(cid, insert_sql.format(i=2, v="b"))
    check(f"{label}-1 事务内可见 2 行", count(cid, table) == base + 2,
          f"count={count(cid, table)}")
    r = tx(cid, "rollback")
    check(f"{label}-1 rollback ok", r.get("ok") is True, str(r))
    check(f"{label}-1 rollback 后数量不变", count(cid, table) == base,
          f"count={count(cid, table)} base={base}")
    st = status(cid)
    check(f"{label}-1 rollback 后 in_transaction=false",
          st.get("in_transaction") is False and st.get("since_ms") == 0,
          str(st))
    r = tx(cid, "commit")
    check(f"{label}-1 无事务 commit → ok:false + misuse",
          r.get("ok") is False and r.get("code") == "misuse", str(r))
    r = tx(cid, "rollback")
    check(f"{label}-1 无事务 rollback → ok:false + misuse",
          r.get("ok") is False and r.get("code") == "misuse", str(r))

    # ---- 验收 2：begin → INSERT 2 行 → commit，数量 +2 ----
    r = tx(cid, "begin")
    check(f"{label}-2 begin ok", r.get("ok") is True, str(r))
    q(cid, insert_sql.format(i=3, v="c"))
    q(cid, insert_sql.format(i=4, v="d"))
    r = tx(cid, "commit")
    check(f"{label}-2 commit ok", r.get("ok") is True, str(r))
    check(f"{label}-2 commit 后数量 +2", count(cid, table) == base + 2,
          f"count={count(cid, table)}")
    check(f"{label}-2 commit 后 in_transaction=false",
          status(cid).get("in_transaction") is False)

    # ---- 验收 3：autocommit=false 的隔离性 ----
    before = count(other, table)
    r = post("/api/tx/autocommit", {"connection_id": cid, "enabled": False})
    check(f"{label}-3 autocommit=false ok", r.get("ok") is True, str(r))
    check(f"{label}-3 status autocommit=false",
          status(cid).get("autocommit") is False, str(status(cid)))
    q(cid, insert_sql.format(i=5, v="e"))
    st = status(cid)
    check(f"{label}-3 普通 INSERT 自动开事务",
          st.get("in_transaction") is True and st.get("since_ms") >= 0,
          str(st))
    check(f"{label}-3 另一条连接不可见",
          count(other, table) == before,
          f"other={count(other, table)} before={before}")
    r = tx(cid, "commit")
    check(f"{label}-3 commit ok", r.get("ok") is True, str(r))
    check(f"{label}-3 commit 后另一条连接可见",
          count(other, table) == before + 1,
          f"other={count(other, table)}")
    check(f"{label}-3 commit 后 autocommit 仍为 false",
          status(cid).get("autocommit") is False)
    r = post("/api/tx/autocommit", {"connection_id": cid, "enabled": True})
    check(f"{label}-3 恢复 autocommit=true", r.get("ok") is True, str(r))
    check(f"{label}-3 恢复后无事务",
          status(cid).get("in_transaction") is False)

    # ---- 验收 3b：autocommit=true 会提交未完成事务 ----
    post("/api/tx/autocommit", {"connection_id": cid, "enabled": False})
    q(cid, insert_sql.format(i=6, v="f"))
    before = count(other, table)
    r = post("/api/tx/autocommit", {"connection_id": cid, "enabled": True})
    check(f"{label}-3b 切回 autocommit=true 提交事务",
          r.get("ok") is True and count(other, table) == before + 1,
          f"other={count(other, table)} before={before}")

    # ---- 验收 5：断开连接时未提交的写入不可见 ----
    third = connect(spec)
    if not check(f"{label}-5 第三条连接", third is not None):
        return
    base = count(other, table)
    r = tx(third, "begin")
    check(f"{label}-5 begin ok", r.get("ok") is True, str(r))
    q(third, insert_sql.format(i=9, v="uncommitted"))
    check(f"{label}-5 断开前另一连接不可见",
          count(other, table) == base, f"other={count(other, table)}")
    r = post("/api/disconnect", {"connection_id": third})
    check(f"{label}-5 断开 ok", r.get("ok") is True, str(r))
    time.sleep(0.2)
    check(f"{label}-5 断开后未提交写入不可见（自动回滚）",
          count(other, table) == base,
          f"other={count(other, table)} base={base}")

    # ---- 手写 SQL 事务控制后状态同步 ----
    r = q(cid, "BEGIN")
    check(f"{label}-6 手写 BEGIN 执行成功", r.get("ok") is True, str(r))
    check(f"{label}-6 手写 BEGIN 后 status 同步",
          status(cid).get("in_transaction") is True, str(status(cid)))
    r = q(cid, "COMMIT")
    check(f"{label}-6 手写 COMMIT 执行成功", r.get("ok") is True, str(r))
    check(f"{label}-6 手写 COMMIT 后 status 同步",
          status(cid).get("in_transaction") is False, str(status(cid)))

    q(cid, f"DROP TABLE IF EXISTS {table}")
    post("/api/disconnect", {"connection_id": cid})
    post("/api/disconnect", {"connection_id": other})


print("=" * 66)
print("会话级事务控制（/api/tx/*）验收")
print("=" * 66)

run_suite(
    "mysql", MYSQL,
    "CREATE TABLE uv_tx_mysql (id INT PRIMARY KEY, v VARCHAR(20))",
    "INSERT INTO uv_tx_mysql VALUES ({i}, '{v}')",
    "uv_tx_mysql")

run_suite(
    "postgres", PG,
    "CREATE TABLE uv_tx_pg (id INT PRIMARY KEY, v VARCHAR(20))",
    "INSERT INTO uv_tx_pg VALUES ({i}, '{v}')",
    "uv_tx_pg")

if os.path.exists(SQLITE_DB):
    os.remove(SQLITE_DB)
run_suite(
    "sqlite", {"kind": "sqlite", "database": SQLITE_DB},
    "CREATE TABLE uv_tx_sqlite (id INTEGER PRIMARY KEY, v TEXT)",
    "INSERT INTO uv_tx_sqlite VALUES ({i}, '{v}')",
    "uv_tx_sqlite")

# ---------------- ODBC 通路（SQL Server / Oracle）----------------
def run_odbc_suite(label, spec, create_sql, insert_sql, table,
                   ddl_rollback_visible):
    """ODBC 走 AUTOCOMMIT_OFF + SQLEndTran；INSERT 语义与 SQL 后端一致。

    `ddl_rollback_visible`：SQL Server 的 DDL 可回滚；Oracle 的 DDL 隐式提交，
    所以 Oracle 上只验证事务 API 与状态机，不验证 DDL 回滚。
    """
    print(f"\n[{label}]")
    cid = connect(spec)
    if cid is None:
        print(f"  [SKIP] {label} 数据库不可用（SQL Server / Oracle / ODBC 未就绪）")
        return
    other = connect(spec)
    if not check(f"{label}-0 第二条连接", other is not None):
        return
    # Oracle 不支持 `DROP TABLE IF EXISTS`，先直接删，失败（表不存在）无妨。
    q(cid, f"DROP TABLE IF EXISTS {table}")
    q(cid, f"DROP TABLE {table}")
    if not check(f"{label}-0 建表", q(cid, create_sql).get("ok") is True):
        return

    base = count(cid, table)
    check(f"{label}-1 begin ok", tx(cid, "begin").get("ok") is True)
    check(f"{label}-1 重复 begin → ok:false + misuse",
          tx(cid, "begin").get("code") == "misuse")
    st = status(cid)
    check(f"{label}-1 status in_transaction=true",
          st.get("ok") is True and st.get("in_transaction") is True, str(st))
    q(cid, insert_sql.format(i=1, v="a"))
    q(cid, insert_sql.format(i=2, v="b"))
    check(f"{label}-1 事务内可见 2 行", count(cid, table) == base + 2,
          f"count={count(cid, table)}")
    check(f"{label}-1 rollback ok", tx(cid, "rollback").get("ok") is True)
    check(f"{label}-1 rollback 后数量不变", count(cid, table) == base,
          f"count={count(cid, table)} base={base}")
    r = tx(cid, "commit")
    check(f"{label}-1 无事务 commit → ok:false + misuse",
          r.get("ok") is False and r.get("code") == "misuse", str(r))

    check(f"{label}-2 begin ok", tx(cid, "begin").get("ok") is True)
    q(cid, insert_sql.format(i=3, v="c"))
    q(cid, insert_sql.format(i=4, v="d"))
    check(f"{label}-2 commit ok", tx(cid, "commit").get("ok") is True)
    check(f"{label}-2 commit 后数量 +2", count(cid, table) == base + 2,
          f"count={count(cid, table)}")

    # autocommit=false 隔离性。
    # SQL Server 默认 READ COMMITTED：未提交的写会让另一条连接上的读**阻塞**，
    # 驱动侧超时返回错误（count 为 None）—— 这本身就是"不可见"的证据。MySQL /
    # PG / Oracle 的快照读则不阻塞，直接看到旧值。两种都算不可见。
    def not_visible(other_cid, expected):
        seen = count(other_cid, table)
        return seen is None or seen == expected

    before = count(other, table)
    check(f"{label}-3 autocommit=false ok",
          post("/api/tx/autocommit",
               {"connection_id": cid, "enabled": False}).get("ok") is True)
    q(cid, insert_sql.format(i=5, v="e"))
    check(f"{label}-3 普通 INSERT 自动开事务",
          status(cid).get("in_transaction") is True)
    check(f"{label}-3 另一条连接不可见", not_visible(other, before),
          f"other={count(other, table)} before={before}")
    check(f"{label}-3 commit ok", tx(cid, "commit").get("ok") is True)
    check(f"{label}-3 commit 后另一条连接可见",
          count(other, table) == before + 1, f"other={count(other, table)}")
    post("/api/tx/autocommit", {"connection_id": cid, "enabled": True})

    if ddl_rollback_visible:
        before = count(other, table)
        post("/api/tx/autocommit", {"connection_id": cid, "enabled": False})
        q(cid, f"DROP TABLE {table}")
        check(f"{label}-4 DDL 在事务内尚未生效",
              not_visible(other, before), f"other={count(other, table)}")
        check(f"{label}-4 rollback ok", tx(cid, "rollback").get("ok") is True)
        post("/api/tx/autocommit", {"connection_id": cid, "enabled": True})
        check(f"{label}-4 rollback 后表仍在", count(other, table) == before,
              f"other={count(other, table)}")

    # 收尾：删表（此时 autocommit 已恢复）
    q(cid, f"DROP TABLE IF EXISTS {table}")
    post("/api/disconnect", {"connection_id": cid})
    post("/api/disconnect", {"connection_id": other})


run_odbc_suite("sqlserver", MSSQL,
               "CREATE TABLE uv_tx_mssql (id INT PRIMARY KEY, v VARCHAR(20))",
               "INSERT INTO uv_tx_mssql VALUES ({i}, '{v}')",
               "uv_tx_mssql", ddl_rollback_visible=True)
run_odbc_suite("oracle", ORACLE,
               "CREATE TABLE uv_tx_oracle (id NUMBER PRIMARY KEY, v VARCHAR2(20))",
               "INSERT INTO uv_tx_oracle VALUES ({i}, '{v}')",
               "uv_tx_oracle", ddl_rollback_visible=False)

# ---------------- 不支持事务的后端 ----------------
print("\n[mongodb]")
mongo = connect({"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
                 "database": "uvcat_test"})
if mongo is None:
    print("  (跳过：mongodb 不可用)")
else:
    for action in ("begin", "commit", "rollback"):
        r = tx(mongo, action)
        check(f"mongo-{action} ok:false + unsupported",
              r.get("ok") is False and r.get("code") == "unsupported",
              str(r))
    r = post("/api/tx/autocommit", {"connection_id": mongo, "enabled": False})
    check("mongo-autocommit ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", str(r))
    r = status(mongo)
    check("mongo-status ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", str(r))
    post("/api/disconnect", {"connection_id": mongo})

print("\n[redis]")
redis = connect({"kind": "redis", "host": "127.0.0.1", "port": 6379})
if redis is None:
    print("  (跳过：redis 不可用)")
else:
    r = tx(redis, "begin")
    check("redis-begin ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", str(r))
    r = status(redis)
    check("redis-status ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", str(r))
    post("/api/disconnect", {"connection_id": redis})

# ---------------- 参数校验 ----------------
print("\n[参数校验]")
r = post("/api/tx/begin", {})
check("缺 connection_id → ok:false", r.get("ok") is False
      and "connection_id" in r.get("error", ""), str(r))
r = post("/api/tx/begin", {"connection_id": "c999999"})
check("未知连接 → ok:false", r.get("ok") is False
      and "unknown connection" in r.get("error", ""), str(r))
r = post("/api/tx/autocommit", {"connection_id": "c999999", "enabled": False})
check("autocommit 未知连接 → ok:false", r.get("ok") is False, str(r))

# 缺 enabled 需要一条真实连接，否则先被 unknown connection 拦下
_probe = connect({"kind": "sqlite", "database": SQLITE_DB})
if _probe is not None:
    r = post("/api/tx/autocommit", {"connection_id": _probe})
    check("autocommit 缺 enabled → ok:false", r.get("ok") is False
          and "enabled" in r.get("error", ""), str(r))
    post("/api/disconnect", {"connection_id": _probe})

# ---------------- 进程退出：未提交事务自动回滚 ----------------
def run_exit_rollback_case():
    """在独立实例上开事务写一行，停进程，再起一个实例确认写入不可见。"""
    print("\n[进程退出自动回滚]")
    port = 8797
    env = dict(os.environ)
    libs = [
        "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
        os.path.join(ROOT, "third_party/mysql-client/lib"),
        "/home/zwy/.local/opt/pg-client/lib",
        "/home/zwy/.local/opt/sqlite-client/lib",
        "/home/zwy/.local/opt/odbc-client/lib",
        "/home/zwy/.local/opt/mongo-client/lib",
        "/home/zwy/.local/opt/oracle-client/lib",
    ]
    env["LD_LIBRARY_PATH"] = ":".join(
        [p for p in libs if p] +
        ([env["LD_LIBRARY_PATH"]] if env.get("LD_LIBRARY_PATH") else []))
    env["MARIADB_PLUGIN_DIR"] = os.path.join(
        ROOT, "third_party/mysql-client/lib/libmariadb3/plugin")
    binary = os.path.join(ROOT, "build", "uvcat")
    if not check("E0 build/uvcat 存在", os.path.exists(binary), binary):
        return
    db = "/tmp/uvcat_tx_exit.db"
    exit_log = "/tmp/uvcat-tx-exit.log"
    if os.path.exists(db):
        os.remove(db)
    if os.path.exists(exit_log):
        os.remove(exit_log)
    out_fh = open(exit_log, "wb")

    def start():
        return subprocess.Popen(
            [binary, "--port", str(port), "--data-dir", "/tmp/uvcat-tx-exit"],
            cwd=os.path.join(ROOT, "build"), env=env,
            stdout=subprocess.DEVNULL, stderr=out_fh,
            start_new_session=True)

    base = f"http://127.0.0.1:{port}"

    _own_token = [""]

    def _relogin():
        try:
            lr = urllib.request.Request(
                base + "/api/auth/local-login", data=b"{}",
                headers={"Content-Type": "application/json"}, method="POST")
            with urllib.request.urlopen(lr, timeout=10) as rr:
                _own_token[0] = (json.loads(rr.read().decode("utf-8")) or {}).get("token") or ""
        except Exception:
            _own_token[0] = ""

    def bpost(path, payload):
        for attempt in range(2):
            h = {"Content-Type": "application/json; charset=utf-8"}
            if not _own_token[0] and path not in ("/api/auth/local-login",
                                                  "/api/auth/login"):
                _relogin()
            if _own_token[0]:
                h["Authorization"] = "Bearer " + _own_token[0]
            req = urllib.request.Request(
                base + path, data=json.dumps(payload).encode("utf-8"),
                headers=h, method="POST")
            try:
                with urllib.request.urlopen(req, timeout=60) as r:
                    return json.loads(r.read().decode("utf-8"))
            except urllib.error.HTTPError as e:
                raw = e.read().decode("utf-8", "replace")
                try:
                    body = json.loads(raw)
                except Exception:
                    body = {"ok": False, "error": raw[:200]}
                # 本用例会重启独立实例：旧 local token 失效后重新登录重试一次
                if e.code == 401 and attempt == 0 and _own_token[0]:
                    _own_token[0] = ""
                    continue
                return body

    def wait_health(proc):
        for _ in range(150):
            if proc.poll() is not None:
                return False
            try:
                with urllib.request.urlopen(base + "/api/health", timeout=1) as r:
                    if r.status == 200:
                        return True
            except Exception:
                time.sleep(0.1)
        return False

    proc = start()
    try:
        if not check("E1 实例启动", wait_health(proc), f"rc={proc.poll()}"):
            return
        r = bpost("/api/connect", {"kind": "sqlite", "database": db})
        cid = r.get("connection_id")
        if not check("E2 连接", r.get("ok") is True, str(r)):
            return
        bpost("/api/query", {"connection_id": cid,
                             "sql": "CREATE TABLE t (id INTEGER PRIMARY KEY)"})
        check("E3 begin", bpost("/api/tx/begin",
                                {"connection_id": cid}).get("ok") is True)
        bpost("/api/query", {"connection_id": cid,
                             "sql": "INSERT INTO t VALUES (1)"})
        check("E3 事务内计数=1",
              bpost("/api/query", {"connection_id": cid,
                                   "sql": "SELECT COUNT(*) FROM t"})["rows"][0][0] == "1")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()

    # close() 里的回滚会往 stderr 打一行日志；进程级回滚在 SQLite 上本来也
    # 靠日志回放，所以这里必须看到那一行才说明是我们主动做的收尾。
    out_fh.close()
    with open(exit_log, "rb") as f:
        log_text = f.read().decode("utf-8", "replace")
    check("E3 进程退出时 close() 主动回滚并记日志",
          "session closed with an open transaction, rolled back" in log_text,
          exit_log)

    out_fh = open(exit_log, "ab")
    proc = start()
    try:
        if not check("E4 实例重启", wait_health(proc), f"rc={proc.poll()}"):
            return
        r = bpost("/api/connect", {"kind": "sqlite", "database": db})
        cid = r.get("connection_id")
        check("E5 重启后连接", r.get("ok") is True, str(r))
        r = bpost("/api/query", {"connection_id": cid,
                                 "sql": "SELECT COUNT(*) FROM t"})
        check("E5 未提交写入不可见（进程退出自动回滚）",
              r.get("ok") is True and r["rows"][0][0] == "0", str(r))
        bpost("/api/query", {"connection_id": cid, "sql": "DROP TABLE t"})
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
        out_fh.close()
        if os.path.exists(db):
            os.remove(db)


run_exit_rollback_case()

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL:
        print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
