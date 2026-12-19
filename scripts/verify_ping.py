#!/usr/bin/env python3
"""连通性探测验收（GET /api/ping）。

覆盖：
  1. 缺少 connection_id → 400，不抛 500；
  2. 未知 connection_id → 400 + code:"unknown_connection"；
  3. 连上 MySQL 后 ping → ok:true, alive:true, elapsed_ms 非负；
  4. 在容器里 KILL 掉这条连接 → ping 仍回 HTTP 200，
     ok:false, alive:false, code:"disconnected"（不是 500）；
  5. KILL 之后 /api/disconnect 仍能正常收尾（不挂死）。

依赖 devdb-mysql 容器（dev/***, uvcat_test）；容器不在时套件级 SKIP。
只依赖标准库。
"""
from verify_creds import cred as _vc
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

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

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
DATA_DIR = managed_data_dir(BUILD / "data")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=30):
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json"},
        method=method or ("POST" if data else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode()
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        status = e.code
    except Exception as e:
        return 0, str(e), {"ok": False, "error": str(e)}
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return status, raw, body


def post(path, payload):
    return _request(path, payload, "POST")


def get(path):
    return _request(path, None, "GET")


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
    parts = list(libs)
    for p in env.get("LD_LIBRARY_PATH", "").split(":"):
        if p and p not in parts:
            parts.append(p)
    env["LD_LIBRARY_PATH"] = ":".join(parts)
    env.setdefault("MARIADB_PLUGIN_DIR",
                   str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin"))
    return env


def health_ok(timeout=5):
    end = time.time() + timeout
    while time.time() < end:
        try:
            _, _, b = get("/api/health")
            if b.get("ok") is True:
                return True
        except Exception:
            pass
        time.sleep(0.2)
    return False


def start_server(wait=8):
    if managed_active():
        return bool(start_managed_server([], wait=wait)) and health_ok(wait)
    subprocess.run(["pkill", "-x", "uvcat"], check=False)
    time.sleep(0.8)
    subprocess.Popen(
        [str(BUILD / "uvcat"), "--data-dir", str(DATA_DIR)], cwd=str(BUILD),
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, env=_server_env())
    return health_ok(wait)


def mysql_container_ok():
    try:
        r = subprocess.run(
            ["docker", "exec", "devdb-mysql", "mysql", "-udev", "-p" + _vc("UVCAT_MYSQL_PASSWORD"),
             "-N", "-B", "-e", "SELECT 1"],
            capture_output=True, text=True, timeout=15)
    except Exception:
        return False
    return r.returncode == 0 and r.stdout.strip() == "1"


print("=" * 66)
print("连通性探测验收（/api/ping）")
print("=" * 66)

if not mysql_container_ok():
    print("SKIP devdb-mysql 容器不可达（127.0.0.1:3306, dev/***）")
    sys.exit(0)

if not health_ok(3):
    if not start_server(10):
        print("无法启动 uvcat，放弃")
        print("PASS 0  FAIL 1")
        sys.exit(1)

# ---------- P1 参数校验 ----------
print("\n[P1] 参数校验")
status, raw, body = get("/api/ping")
check("P1 缺少 connection_id 回 400", status == 400, f"status={status}")
check("P1 缺少参数不抛 500", status != 500, f"status={status}")

status, raw, body = get("/api/ping?connection_id=no-such")
check("P1 未知连接回 400", status == 400, f"status={status}")
check("P1 未知连接 code=unknown_connection",
      body.get("code") == "unknown_connection", raw[:200])

# ---------- P2 活连接 ----------
print("\n[P2] 活连接 ping")
_, raw, body = post("/api/connect", MYSQL)
check("P2 建立连接", body.get("ok") is True, raw[:200])
cid = body.get("connection_id")
if cid:
    status, raw, body = get(f"/api/ping?connection_id={cid}")
    check("P2 ping HTTP 200", status == 200, f"status={status}")
    check("P2 alive=true", body.get("alive") is True, raw[:200])
    check("P2 ok=true", body.get("ok") is True, raw[:200])
    check("P2 elapsed_ms 是非负整数",
          isinstance(body.get("elapsed_ms"), int) and body["elapsed_ms"] >= 0,
          raw[:200])

# ---------- P3 KILL 后 ----------
print("\n[P3] 在容器里 KILL 连接后 ping")
killed = False
if cid:
    _, raw, body = post("/api/query",
                        {"connection_id": cid, "sql": "SELECT CONNECTION_ID()"})
    server_id = body.get("rows", [[None]])[0][0] if body.get("ok") else None
    if server_id:
        r = subprocess.run(
            ["docker", "exec", "devdb-mysql", "mysql", "-udev", "-p" + _vc("UVCAT_MYSQL_PASSWORD"),
             "-N", "-B", "-e", f"KILL {server_id}"],
            capture_output=True, text=True, timeout=15)
        killed = r.returncode == 0
        check("P3 容器里 KILL 成功", killed,
              (r.stderr or "").strip()[:160] or f"id={server_id}")
        time.sleep(0.5)
        status, raw, body = get(f"/api/ping?connection_id={cid}")
        check("P3 KILL 后 ping 仍回 HTTP 200（不是 500）",
              status == 200, f"status={status}")
        check("P3 alive=false", body.get("alive") is False, raw[:200])
        check("P3 ok=false", body.get("ok") is False, raw[:200])
        check("P3 code=disconnected", body.get("code") == "disconnected",
              raw[:200])

    # ---------- P4 收尾 ----------
    print("\n[P4] 断连后 /api/disconnect 仍可用")
    if killed:
        status, raw, body = post("/api/disconnect", {"connection_id": cid})
        check("P4 disconnect 回 ok（不挂死）", body.get("ok") is True, raw[:200])
        status, raw, body = get(f"/api/ping?connection_id={cid}")
        check("P4 断开后 ping 回 unknown_connection", status == 400, raw[:200])
    else:
        post("/api/disconnect", {"connection_id": cid})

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
