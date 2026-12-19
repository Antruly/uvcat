#!/usr/bin/env python3
"""连接 / 查询超时验收。

覆盖：
  1. 查询超时（MySQL 与 PostgreSQL 各一遍）：
     - `SELECT SLEEP(5)` + `timeout_ms=500` → 约 0.5s 返回 `ok:false`、
       `code:"query_timeout"`、文本含「查询超时」；
     - 随后同一条连接上的 `SELECT 1` 成功（连接没被弄坏）；
     - `SELECT SLEEP(2)` + `timeout_ms=0` → 不超时，正常返回。
  2. `--query-timeout 1` 的全局默认值：不带 `timeout_ms` 时 1s 到点；
     显式 `timeout_ms:0` 关闭全局默认。
  3. 连接超时：黑洞地址 `10.255.255.1:3306` + `connect_timeout=1` →
     约 1s 返回 `ok:false`、`code:"connect_timeout"`、文本含「连接超时」；
     认证失败同一路由上返回 `code:"auth_failed"`，与超时区分。
  4. 不支持协作取消的后端（SQLite）：显式 `timeout_ms` → `ok:false` +
     `code:"unsupported"`，且连接仍然可用。
  5. `--connect-timeout` 生效：以 `--connect-timeout 1` 启动后，不带请求参数
     连黑洞地址也会约 1s 返回。
  6. 三种超时互不影响：查询超时后新建连接成功；连接超时后查询超时仍生效。
  7. `/api/query/page` 也接受 `timeout_ms`：超时回 `code:"query_timeout"`，
     随后 `SELECT 1` 成功。

依赖与其它套件相同的容器：
  devdb-mysql     127.0.0.1:3306（dev/***, uvcat_test）
  devdb-postgres  127.0.0.1:5432（dev, uvcat_pg）
只依赖标准库；需要 MySQL 与 PostgreSQL 容器可达。
"""
from verify_creds import cred as _vc
import json
import os
import pathlib
import subprocess
import sys
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")

try:
    from lib.uvcat_test_env import (managed_active, managed_data_dir,
                                    managed_direct_port, managed_server_pid,
                                    start_managed_server)
except Exception:  # 独立运行且 scripts/lib 不可见时保持旧行为
    def managed_active(): return False
    def managed_data_dir(default=None): return default
    def managed_direct_port(): return 0
    def managed_server_pid(): return None
    def start_managed_server(*a, **k): return None

ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
BLACKHOLE = "10.255.255.1"

MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}

PASS, FAIL = [], []


# ---------- HTTP ----------
def _request(path, payload=None, method=None, timeout=120):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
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


def q(cid, sql, timeout_ms=None):
    p = {"connection_id": cid, "sql": sql}
    if timeout_ms is not None:
        p["timeout_ms"] = timeout_ms
    return post("/api/query", p)


def page_ok(cid):
    return post("/api/query/page",
                {"connection_id": cid, "sql": "SELECT 1 AS a", "limit": 10})


def timed(fn):
    t0 = time.monotonic()
    r = fn()
    return r, time.monotonic() - t0


# ---------- 服务管理 ----------
def _server_env():
    env = os.environ.copy()
    libs = [
        "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
        str(ROOT / "third_party/mysql-client/lib"),
        "/home/zwy/.local/opt/pg-client/lib",
        "/home/zwy/.local/opt/sqlite-client/lib",
        "/home/zwy/.local/opt/odbc-client/lib",
        "/home/zwy/.local/opt/mongo-client/lib",
        "/home/zwy/.local/opt/oracle-client/lib",
    ]
    old = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = ":".join(libs + ([old] if old else []))
    env.setdefault("MARIADB_PLUGIN_DIR",
                   str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin"))
    return env


def health_ok(timeout=8):
    end = time.time() + timeout
    while time.time() < end:
        try:
            if get("/api/health").get("ok") is True:
                return True
        except Exception:
            pass
        time.sleep(0.2)
    return False


def start_server(extra=None, wait=10):
    if managed_active():
        return bool(start_managed_server(extra or [], wait=wait)) and health_ok(wait)
    # 显式 --data-dir：默认目录是 ~/.local/share/uvcat，别把验收数据写进主目录。
    subprocess.run(["pkill", "-x", "uvcat"], check=False)
    time.sleep(0.8)
    cmd = [str(BUILD / "uvcat"), "--data-dir",
           str(managed_data_dir(BUILD / "data"))] + (extra or [])
    subprocess.Popen(cmd, cwd=str(BUILD),
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     start_new_session=True, env=_server_env())
    return health_ok(wait)


# ---------- 用例 ----------
def run_query_timeout(label, spec, sleep_sql):
    """查询超时的核心语义：到点被中断、连接仍可用、0 = 不限。"""
    print(f"\n[query_timeout/{label}]")
    cid = connect(spec)
    if not check(f"{label}-1 连接", cid is not None):
        return cid
    r, elapsed = timed(lambda: q(cid, sleep_sql, timeout_ms=500))
    check(f"{label}-1 约 0.5s 返回（非跑满 5s）", 0.35 <= elapsed < 3.0,
          f"elapsed={elapsed:.2f}s")
    check(f"{label}-1 ok:false", r.get("ok") is False, str(r)[:220])
    check(f"{label}-1 code=query_timeout", r.get("code") == "query_timeout",
          str(r.get("code")))
    check(f"{label}-1 文本含「查询超时」",
          "查询超时" in (r.get("error") or ""), (r.get("error") or "")[:200])
    check(f"{label}-1 文本含 500 ms", "500 ms" in (r.get("error") or ""),
          (r.get("error") or "")[:200])
    check(f"{label}-1 不返回行", not r.get("rows"), str(r.get("rows"))[:120])
    r2 = q(cid, "SELECT 1")
    check(f"{label}-1 超时后连接仍可用",
          r2.get("ok") is True and r2.get("rows") == [["1"]], str(r2)[:200])
    # timeout_ms=0 → 不超时
    r3, elapsed3 = timed(lambda: q(cid, sleep_sql.replace("5", "2"),
                                   timeout_ms=0))
    check(f"{label}-2 timeout_ms=0 不超时", r3.get("ok") is True,
          str(r3)[:200])
    check(f"{label}-2 实际跑满 2s 左右", elapsed3 >= 1.8,
          f"elapsed={elapsed3:.2f}s")
    return cid


def run_connect_timeout():
    print("\n[connect_timeout]")
    r, elapsed = timed(lambda: post("/api/connect", {
        "kind": "mysql", "host": BLACKHOLE, "port": 3306,
        "user": "dev", "password": "x", "database": "x",
        "connect_timeout": 1}))
    check("C1 约 1s 返回（不是驱动默认的 10s）", 0.7 <= elapsed < 5.0,
          f"elapsed={elapsed:.2f}s")
    check("C1 ok:false", r.get("ok") is False, str(r)[:220])
    check("C1 code=connect_timeout", r.get("code") == "connect_timeout",
          str(r.get("code")))
    check("C1 文本含「连接超时」", "连接超时" in (r.get("error") or ""),
          (r.get("error") or "")[:200])
    check("C1 文本不含认证失败字样",
          "认证失败" not in (r.get("error") or ""), (r.get("error") or "")[:200])

    # 认证失败必须与超时区分开
    bad = post("/api/connect", dict(MYSQL, password="definitely-wrong"))
    check("C2 错误口令 → auth_failed", bad.get("code") == "auth_failed",
          str(bad)[:220])
    check("C2 错误口令文本含「认证失败」",
          "认证失败" in (bad.get("error") or ""), (bad.get("error") or "")[:200])
    check("C2 错误口令不是超时", bad.get("code") != "connect_timeout",
          str(bad.get("code")))


def run_unsupported():
    print("\n[unsupported]")
    cid = connect({"kind": "sqlite", "database": "/tmp/uvcat_timeout.db"})
    if not check("U1 SQLite 连接", cid is not None):
        return
    r = q(cid, "SELECT 1", timeout_ms=500)
    check("U1 显式 timeout_ms → ok:false", r.get("ok") is False, str(r)[:200])
    check("U1 code=unsupported", r.get("code") == "unsupported",
          str(r.get("code")))
    check("U1 文本说明不支持查询超时",
          "不支持查询超时" in (r.get("error") or ""), (r.get("error") or "")[:200])
    # 连接仍然可用、查询仍可执行（只是不带超时）
    r2 = q(cid, "SELECT 1")
    check("U1 连接仍可用", r2.get("ok") is True and r2.get("rows") == [["1"]],
          str(r2)[:200])
    r3 = q(cid, "SELECT 1", timeout_ms=0)
    check("U1 timeout_ms=0 正常执行", r3.get("ok") is True, str(r3)[:200])
    post("/api/disconnect", {"connection_id": cid})


def main():
    if not start_server():
        print("无法启动 uvcat，放弃")
        print("PASS 0  FAIL 1")
        return 1

    run_query_timeout("mysql", MYSQL, "SELECT SLEEP(5)")
    run_query_timeout("postgres", PG, "SELECT pg_sleep(5)")
    run_connect_timeout()
    run_unsupported()

    # ---------- 全局 --query-timeout ----------
    print("\n[global/--query-timeout]")
    if not check("G0 以 --query-timeout 1 重启", start_server(["--query-timeout", "1"])):
        pass
    else:
        cid = connect(MYSQL)
        if cid is None:
            check("G0 连接", False)
        else:
            r, elapsed = timed(lambda: q(cid, "SELECT SLEEP(3)"))
            check("G1 不带 timeout_ms 时按 1s 到点", 0.85 <= elapsed < 2.5,
                  f"elapsed={elapsed:.2f}s")
            check("G1 code=query_timeout", r.get("code") == "query_timeout",
                  str(r)[:200])
            r2, elapsed2 = timed(lambda: q(cid, "SELECT SLEEP(2)", timeout_ms=0))
            check("G2 显式 timeout_ms=0 关闭全局默认", r2.get("ok") is True,
                  str(r2)[:200])
            check("G2 实际跑满 2s", elapsed2 >= 1.8, f"elapsed={elapsed2:.2f}s")

    # ---------- 全局 --connect-timeout ----------
    print("\n[global/--connect-timeout]")
    if not check("G3 以 --connect-timeout 1 重启",
                 start_server(["--connect-timeout", "1"])):
        pass
    else:
        r, elapsed = timed(lambda: post("/api/connect", {
            "kind": "mysql", "host": BLACKHOLE, "port": 3306,
            "user": "dev", "password": "x", "database": "x"}))
        check("G3 不带请求参数也按 1s 到点", 0.7 <= elapsed < 5.0,
              f"elapsed={elapsed:.2f}s")
        check("G3 code=connect_timeout", r.get("code") == "connect_timeout",
              str(r)[:200])

    # ---------- 互不影响 ----------
    print("\n[isolation]")
    cid = connect(MYSQL)
    if cid:
        r = q(cid, "SELECT SLEEP(5)", timeout_ms=500)
        check("I1 查询超时返回 ok:false", r.get("ok") is False, str(r)[:160])
        cid2 = connect(PG)
        check("I2 查询超时后仍能新建连接", cid2 is not None)
        if cid2:
            r2 = q(cid2, "SELECT pg_sleep(5)", timeout_ms=500)
            check("I3 另一后端查询超时仍生效",
                  r2.get("code") == "query_timeout", str(r2)[:160])
            r3 = q(cid2, "SELECT 1")
            check("I4 另一后端连接仍可用", r3.get("ok") is True, str(r3)[:160])
        r4 = q(cid, "SELECT 1")
        check("I5 原连接仍可用", r4.get("ok") is True and r4.get("rows") == [["1"]],
              str(r4)[:160])

    # ---------- /api/query/page ----------
    print("\n[query/page]")
    cid = connect(MYSQL)
    if cid:
        r, elapsed = timed(lambda: post("/api/query/page", {
            "connection_id": cid, "sql": "SELECT SLEEP(5)", "limit": 10,
            "timeout_ms": 500}))
        check("PG1 分页查询约 0.5s 返回", 0.35 <= elapsed < 3.0,
              f"elapsed={elapsed:.2f}s")
        check("PG1 code=query_timeout", r.get("code") == "query_timeout",
              str(r)[:200])
        check("PG1 文本含「查询超时」", "查询超时" in (r.get("error") or ""),
              (r.get("error") or "")[:160])
        r2 = q(cid, "SELECT 1")
        check("PG2 分页超时后连接仍可用",
              r2.get("ok") is True and r2.get("rows") == [["1"]], str(r2)[:160])
        r3 = page_ok(cid)
        check("PG3 不带超时的分页正常", r3.get("ok") is True, str(r3)[:160])

    # 恢复默认（其它套件按默认启动）
    print("\n[restore]")
    check("R1 恢复默认启动", start_server())

    print()
    total = len(PASS) + len(FAIL)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  (共 {total} 项)")
    if FAIL:
        print("失败项：")
        for name in FAIL:
            print("  - " + name)
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
