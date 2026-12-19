#!/usr/bin/env python3
"""断线重连验收（POST /api/reconnect + auto_reconnect）

覆盖：
  M1 MySQL 手动：KILL 会话后查询失败 → /api/reconnect 恢复 → 新 CONNECTION_ID 且可查；
  M2 MySQL 自动：connect auto_reconnect=true → KILL 后下一次 /api/query 自动重连成功；
  M3 PostgreSQL：reconnect 后 pg_backend_pid 变化且查询正常；
  M4 Redis：reconnect 后数据仍在（新连接）；
  M5 SQLite：reconnect 后持久化文件里的数据可查；
  M6 连接配置持久化：/api/connections 保存 auto_reconnect，列表返回该字段；
  M7 校验：缺 connection_id / 未知连接 / 坏 JSON → 400。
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
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
SQLITE_PATH = "/tmp/uvcat_reconnect_test.db"
SQLITE = {"kind": "sqlite", "database": SQLITE_PATH}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], PG["password"]]
SAVED_NAME = "uv_recon_saved"


def mask(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def post(path, payload, timeout=60):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return st, raw, body


def get(path):
    try:
        with urllib.request.urlopen(API + path, timeout=30) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        return st, raw, json.loads(raw)
    except Exception:
        return st, raw, {"ok": False}


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def mysql_kill(sid):
    try:
        r = subprocess.run(
            ["docker", "exec", "devdb-mysql", "mysql", "-udev", "-p" + _vc("UVCAT_MYSQL_PASSWORD"),
             "-N", "-B", "-e", f"KILL {sid}"],
            capture_output=True, text=True, timeout=15)
        return r.returncode == 0
    except Exception:
        return False


print("=" * 66)
print("断线重连验收")
print("=" * 66)

# M1 手动重连
print("\n[M1] MySQL 手动重连")
st, raw, c = post("/api/connect", MYSQL)
if not check("M1 连接 MySQL", c.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = c["connection_id"]
sid1 = q(cid, "SELECT CONNECTION_ID()").get("rows", [[None]])[0][0]
killed = mysql_kill(sid1)
check("M1 KILL 会话成功", killed, f"sid={sid1}")
time.sleep(0.4)
r = post("/api/reconnect", {"connection_id": cid})[2]
check("M1 /api/reconnect 返回 ok 与新会话",
      r.get("ok") is True and r.get("connection_id") == cid and
      isinstance(r.get("elapsed_ms"), int) and r.get("elapsed_ms") >= 0,
      str(r)[:220])
sid2 = q(cid, "SELECT CONNECTION_ID()").get("rows", [[None]])[0][0]
check("M1 重连后 CONNECTION_ID 变化且可查询",
      sid2 is not None and str(sid2) != str(sid1) and
      q(cid, "SELECT 1").get("rows") == [["1"]], f"{sid1} -> {sid2}")
post("/api/disconnect", {"connection_id": cid})

# M2 自动重连
print("\n[M2] MySQL auto_reconnect")
spec = dict(MYSQL)
spec["auto_reconnect"] = True
st, raw, c = post("/api/connect", spec)
check("M2 连接响应 auto_reconnect=true",
      c.get("ok") is True and c.get("auto_reconnect") is True, raw[:200])
cid = c["connection_id"]
sid1 = q(cid, "SELECT CONNECTION_ID()").get("rows", [[None]])[0][0]
mysql_kill(sid1)
time.sleep(0.4)
r = q(cid, "SELECT 7 AS v")
sid2 = q(cid, "SELECT CONNECTION_ID()").get("rows", [[None]])[0][0]
check("M2 KILL 后下一次查询自动重连并成功",
      r.get("ok") is True and r.get("rows") == [["7"]],
      str(r)[:220])
check("M2 自动重连后 CONNECTION_ID 变化",
      sid2 is not None and str(sid2) != str(sid1), f"{sid1} -> {sid2}")
post("/api/disconnect", {"connection_id": cid})

# M3 PG 手动重连
print("\n[M3] PostgreSQL 手动重连")
st, raw, pc = post("/api/connect", PG)
if check("M3 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    p1 = q(pcid, "SELECT pg_backend_pid()").get("rows", [[None]])[0][0]
    r = post("/api/reconnect", {"connection_id": pcid})[2]
    p2 = q(pcid, "SELECT pg_backend_pid()").get("rows", [[None]])[0][0]
    check("M3 PG 重连后 pid 变化且可查询",
          r.get("ok") is True and p1 is not None and p2 is not None and
          str(p1) != str(p2) and q(pcid, "SELECT 1").get("rows") == [["1"]],
          str(r)[:180] + f" {p1}->{p2}")
    post("/api/disconnect", {"connection_id": pcid})

# M4 Redis
print("\n[M4] Redis 重连")
st, raw, rc = post("/api/connect", REDIS)
if not rc.get("ok"):
    print("  [SKIP] M4 Redis 不可用（服务未启动）")
elif check("M4 连接 Redis", True, raw[:160]):
    rcid = rc["connection_id"]
    q(rcid, "SET uv_recon_val hello")
    r = post("/api/reconnect", {"connection_id": rcid})[2]
    val = q(rcid, "GET uv_recon_val")
    check("M4 Redis 重连后数据仍在",
          r.get("ok") is True and val.get("rows") == [["hello"]],
          str(r)[:180] + " " + str(val)[:140])
    q(rcid, "DEL uv_recon_val")
    post("/api/disconnect", {"connection_id": rcid})

# M5 SQLite
print("\n[M5] SQLite 重连")
for p in (SQLITE_PATH,):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass
st, raw, sc = post("/api/connect", SQLITE)
if check("M5 连接 SQLite", sc.get("ok") is True, raw[:160]):
    scid = sc["connection_id"]
    q(scid, "CREATE TABLE uv_recon(v INTEGER)")
    q(scid, "INSERT INTO uv_recon VALUES (42)")
    r = post("/api/reconnect", {"connection_id": scid})[2]
    got = q(scid, "SELECT v FROM uv_recon")
    check("M5 SQLite 重连后可读持久化数据",
          r.get("ok") is True and got.get("rows") == [["42"]],
          str(r)[:180] + " " + str(got)[:140])
    post("/api/disconnect", {"connection_id": scid})
try:
    os.unlink(SQLITE_PATH)
except FileNotFoundError:
    pass

# M6 保存连接持久化 auto_reconnect
print("\n[M6] 保存连接的 auto_reconnect 持久化")
saved = {"name": SAVED_NAME, "kind": "mysql", "host": "127.0.0.1",
         "port": 3306, "user": "dev", "password": MYSQL["password"],
         "database": "uvcat_test", "auto_reconnect": True,
         "save_password": False}
st, raw, r = post("/api/connections", saved)
check("M6 保存连接成功", r.get("ok") is True, raw[:180])
lst = get("/api/connections")[2]
hit = [x for x in lst.get("connections", []) if x.get("name") == SAVED_NAME]
check("M6 /api/connections 列表回 auto_reconnect:true",
      hit and hit[0].get("auto_reconnect") is True, str(hit)[:240])
st, raw, r = post("/api/connections/delete", {"name": SAVED_NAME})
lst = get("/api/connections")[2]
check("M6 删除后列表不再包含",
      not any(x.get("name") == SAVED_NAME for x in lst.get("connections", [])),
      str(lst.get("count")))

# M7 校验
print("\n[M7] 校验")
st, raw, _ = post("/api/reconnect", {})
check("M7 缺 connection_id → 400", st == 400, raw[:140])
st, raw, _ = post("/api/reconnect", {"connection_id": "c-nope"})
check("M7 未知连接 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/reconnect", "{bad json")
check("M7 坏 JSON → 400", st == 400, raw[:140])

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
