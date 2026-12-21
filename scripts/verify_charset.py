#!/usr/bin/env python3
"""连接字符集验收（/api/connect 的 charset 参数）。

覆盖：
  1. 不传 charset → 连接成功，character_set_client 仍是默认 utf8mb4；
  2. 传 charset=latin1 → 连接成功，SHOW VARIABLES 的
     character_set_client / character_set_connection 都是 latin1；
  3. 传 charset=utf8mb4 → 匹配；
  4. 非法值（"utf8mb4; DROP TABLE x"、"no_such_charset"）→ 400 +
     code:"charset_invalid"，响应里带 allowed 集合，且服务仍可正常连库；
  5. /api/meta/charsets 拿到的清单里包含 latin1（与 400 里的 allowed 同源）。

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
BASE = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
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


def connect(**extra):
    payload = dict(BASE)
    payload.update(extra)
    return post("/api/connect", payload)


def char_vars(cid):
    _, _, b = post("/api/query", {
        "connection_id": cid,
        "sql": "SHOW VARIABLES WHERE Variable_name IN "
               "('character_set_client','character_set_connection')",
    })
    out = {}
    for row in (b.get("rows") or []):
        if len(row) >= 2:
            out[row[0]] = row[1]
    return out


print("=" * 66)
print("连接字符集验收（/api/connect charset）")
print("=" * 66)

if not mysql_container_ok():
    print("SKIP devdb-mysql 容器不可达（127.0.0.1:3306, dev/***）")
    sys.exit(0)

if not health_ok(3):
    if not start_server(10):
        print("无法启动 uvcat，放弃")
        print("PASS 0  FAIL 1")
        sys.exit(1)

# ---------- K1 默认 utf8mb4 ----------
print("\n[K1] 不传 charset 保持 utf8mb4")
status, raw, body = connect()
check("K1 连接成功", body.get("ok") is True, raw[:200])
cid = body.get("connection_id")
if cid:
    v = char_vars(cid)
    check("K1 character_set_client 默认 utf8mb4",
          v.get("character_set_client") == "utf8mb4", str(v))
    post("/api/disconnect", {"connection_id": cid})

# ---------- K2 latin1 ----------
print("\n[K2] charset=latin1")
status, raw, body = connect(charset="latin1")
check("K2 连接成功", status == 200 and body.get("ok") is True, raw[:200])
cid = body.get("connection_id")
if cid:
    v = char_vars(cid)
    check("K2 character_set_client 为 latin1",
          v.get("character_set_client") == "latin1", str(v))
    check("K2 character_set_connection 为 latin1",
          v.get("character_set_connection") == "latin1", str(v))
    # 连接仍可正常查询
    _, raw2, b2 = post("/api/query",
                       {"connection_id": cid, "sql": "SELECT 1"})
    check("K2 latin1 连接可正常查询",
          b2.get("ok") is True and b2.get("rows") == [["1"]], raw2[:160])
    post("/api/disconnect", {"connection_id": cid})

# ---------- K3 utf8mb4 显式 ----------
print("\n[K3] charset=utf8mb4 显式")
status, raw, body = connect(charset="utf8mb4")
check("K3 连接成功", body.get("ok") is True, raw[:200])
cid = body.get("connection_id")
if cid:
    v = char_vars(cid)
    check("K3 character_set_client 为 utf8mb4",
          v.get("character_set_client") == "utf8mb4", str(v))
    post("/api/disconnect", {"connection_id": cid})

# ---------- K4 非法值 ----------
print("\n[K4] 非法 charset 被拒")
for bad in ["utf8mb4; DROP TABLE x", "no_such_charset", "utf8 mb4"]:
    status, raw, body = connect(charset=bad)
    check(f"K4 {bad!r} 回 400", status == 400, f"status={status} {raw[:160]}")
    check(f"K4 {bad!r} code=charset_invalid",
          body.get("code") == "charset_invalid", raw[:200])
    allowed = body.get("allowed")
    check(f"K4 {bad!r} 带 allowed 集合",
          isinstance(allowed, list) and len(allowed) > 0,
          str(allowed)[:160])
    check(f"K4 {bad!r} allowed 里含 utf8mb4",
          isinstance(allowed, list) and "utf8mb4" in allowed,
          str(allowed)[:160])

# 非法值被拒后服务仍能正常连库
status, raw, body = connect()
check("K4 非法值后正常连接不受影响", body.get("ok") is True, raw[:200])
cid = body.get("connection_id")
if cid:
    _, raw2, b2 = post("/api/query",
                       {"connection_id": cid, "sql": "SELECT 1"})
    check("K4 非法值后 SELECT 1 成功", b2.get("ok") is True, raw2[:160])
    post("/api/disconnect", {"connection_id": cid})

# ---------- K5 与 /api/meta/charsets 同源 ----------
print("\n[K5] allowed 与 /api/meta/charsets 同源")
status, raw, body = connect()
cid = body.get("connection_id")
if cid:
    _, raw, b = get(f"/api/meta/charsets?connection_id={cid}")
    names = [c.get("charset") for c in (b.get("charsets") or [])]
    check("K5 /api/meta/charsets 成功", b.get("ok") is True, raw[:160])
    check("K5 清单含 latin1", "latin1" in names, str(names[:20]))
    check("K5 清单含 utf8mb4", "utf8mb4" in names, str(names[:20]))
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
