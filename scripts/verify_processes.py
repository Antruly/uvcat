#!/usr/bin/env python3
"""服务器进程列表 / 结束进程验收（/api/admin/processes、/api/admin/kill_process）

判据：
  1. MySQL / PostgreSQL 上 `GET /api/admin/processes` 返回 ok:true，列表非空，
     且包含 `is_self=true` 的那一条（uvcat 自己的连接）；字段齐全
     （id / user / host / database / command / state / sql / time_sec / is_self）。
  2. 用第二个连接（同一个 MySQL/PG）能看到第一条连接出现在列表里，
     确认不是「只看得见自己」。
  3. 结束进程：
     - 结束自己那条 → `code:"self"`，ok:false，连接仍可用；
     - 在另一个连接上执行 `SLEEP(10)` 造一条长查询，从主连接 kill 掉它 →
       ok:true，被 kill 的查询失败；再 kill 一次 → ok:false（会话已不存在）。
  4. 非法 id（非数字、空）→ 400 / ok:false。
  5. SQLite / Redis / MongoDB → `code:"unsupported"`，不返回空数组冒充成功。
  6. 未知连接 → 400。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import threading
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "postgres"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat-proc-test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_test"}
MSSQL = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433, "user": "sa",
         "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521, "user": "system",
          "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}

PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=90):
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json"},
        method=method or ("POST" if data is not None else "GET"))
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


def post(path, payload, timeout=90):
    return _request(path, payload, "POST", timeout)


def get(path):
    return _request(path, None, "GET")


def connect(spec):
    _, raw, b = post("/api/connect", spec)
    return b.get("connection_id") if b.get("ok") else None


def disconnect(cid):
    if cid:
        post("/api/disconnect", {"connection_id": cid})


def processes(cid, limit=None):
    q = "/api/admin/processes?connection_id=" + cid
    if limit is not None:
        q += "&limit=%s" % limit
    return get(q)[2]


def find_self(body):
    for p in body.get("processes") or []:
        if p.get("is_self"):
            return p
    return None


print("=" * 66)
print("服务器进程列表 / 结束进程验收")
print("=" * 66)

# ---------- P1 MySQL 进程列表 ----------
print("\n[P1] MySQL 进程列表")
cid = connect(MYSQL)
if not check("P1 连接 MySQL", cid is not None):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)

b = processes(cid)
check("P1 ok:true", b.get("ok") is True, str(b)[:200])
check("P1 backend=mysql", b.get("backend") == "mysql", str(b.get("backend")))
plist = b.get("processes") or []
check("P1 列表非空", len(plist) >= 1, str(len(plist)))
me = find_self(b)
check("P1 包含 is_self 那一条", me is not None, str(plist[:2]))
if me:
    check("P1 自己那条 user=dev", me.get("user") == "dev", str(me))
    check("P1 字段齐全",
          all(k in me for k in ("id", "user", "host", "database", "command",
                                "state", "sql", "time_sec", "is_self")),
          str(sorted(me.keys())))
    check("P1 id 是纯数字", str(me.get("id", "")).isdigit(), str(me.get("id")))

# 第二个连接：互相看得见
cid2 = connect(MYSQL)
check("P1 建第二个连接", cid2 is not None)
b2 = processes(cid)
ids = [p.get("id") for p in (b2.get("processes") or [])]
check("P1 第二个连接出现在列表里（看的见别人）", len(ids) >= 2,
      f"ids={ids}")

# ---------- P2 结束自己 ----------
print("\n[P2] 结束自己的会话被拒绝")
me = find_self(processes(cid))
if check("P2 找到自己那条", me is not None):
    status, raw, body = post("/api/admin/kill_process",
                             {"connection_id": cid, "id": me["id"]})
    check("P2 ok:false", body.get("ok") is False, raw[:160])
    check("P2 code=self", body.get("code") == "self", raw[:160])
    _, _, q = post("/api/query", {"connection_id": cid, "sql": "SELECT 1"})
    check("P2 自己连接仍可用", q.get("ok") is True and q.get("rows") == [["1"]],
          str(q)[:160])

# ---------- P3 结束别人的长查询 ----------
print("\n[P3] 结束另一个连接上的长查询")
state = {}


def long_query():
    state["resp"] = post("/api/query",
                         {"connection_id": cid2, "sql": "SELECT SLEEP(10)"},
                         timeout=40)[2]


t = threading.Thread(target=long_query, daemon=True)
t.start()
time.sleep(1.5)

victim = None
for _ in range(40):
    b = processes(cid)
    for p in b.get("processes") or []:
        if not p.get("is_self") and "SLEEP(10)" in (p.get("sql") or ""):
            victim = p
            break
    if victim:
        break
    time.sleep(0.25)
if check("P3 在进程列表里找到那条 SLEEP(10)", victim is not None,
         str([(p.get("id"), p.get("sql")) for p in
              (processes(cid).get("processes") or [])][:5])):
    check("P3 它的 command 不是 Sleep",
          victim.get("command") not in (None, "", "Sleep"), str(victim.get("command")))
    status, raw, body = post("/api/admin/kill_process",
                             {"connection_id": cid, "id": victim["id"]})
    check("P3 kill 返回 ok", body.get("ok") is True, raw[:200])
    check("P3 返回实际 SQL（KILL n）",
          (body.get("sql") or "").upper().startswith("KILL"), str(body.get("sql")))
    t.join(timeout=30)
    resp = state.get("resp") or {}
    check("P3 被 kill 的查询失败", resp.get("ok") is False, str(resp)[:200])

# kill 一个不存在的 id
status, raw, body = post("/api/admin/kill_process",
                         {"connection_id": cid, "id": "9999999"})
check("P3 kill 不存在的 id → ok:false", body.get("ok") is False, raw[:200])

# 非法 id
status, raw, body = post("/api/admin/kill_process",
                         {"connection_id": cid, "id": "1; DROP TABLE x"})
check("P3 非法 id → ok:false 且不放行", body.get("ok") is False and
      "纯数字" in (body.get("error") or ""), raw[:200])
status, raw, body = post("/api/admin/kill_process", {"connection_id": cid})
check("P3 缺 id → 400", status == 400, raw[:120])
status, raw, body = post("/api/admin/kill_process", {"id": "1"})
check("P3 缺 connection_id → 400", status == 400, raw[:120])
status, raw, body = get("/api/admin/processes")
check("P3 缺 connection_id（GET）→ 400", status == 400, raw[:120])
status, raw, body = get("/api/admin/processes?connection_id=cid-nope")
check("P3 未知连接 → 400", status == 400, raw[:120])
status, raw, body = get("/api/admin/processes?connection_id=%s&limit=abc" % cid)
check("P3 limit 非数字 → 400", status == 400, raw[:120])

# limit 截断
b = processes(cid, limit=1)
check("P3 limit=1 只回 1 条", len(b.get("processes") or []) == 1,
      str(len(b.get("processes") or [])))
check("P3 limit=1 且更多时 truncated=true", b.get("truncated") is True,
      str(b.get("truncated")))

disconnect(cid2)
disconnect(cid)

# ---------- P4 PostgreSQL ----------
print("\n[P4] PostgreSQL 进程列表与 kill")
pcid = connect(PG)
if check("P4 连接 PG", pcid is not None):
    b = processes(pcid)
    check("P4 ok:true", b.get("ok") is True, str(b)[:200])
    check("P4 backend=postgres", b.get("backend") == "postgres",
          str(b.get("backend")))
    me = find_self(b)
    check("P4 包含 is_self（PG 也把自己列出来）", me is not None, str(me))
    pcid2 = connect(PG)
    check("P4 建第二个 PG 连接", pcid2 is not None)
    b = processes(pcid2)
    ids = [p.get("id") for p in (b.get("processes") or [])]
    check("P4 两个连接都在列表里", len(ids) >= 2, str(ids))
    me2 = find_self(processes(pcid2))
    if check("P4 找到自己的 pid", me2 is not None):
        status, raw, body = post("/api/admin/kill_process",
                                 {"connection_id": pcid2, "id": me2["id"]})
        check("P4 结束自己 → code=self", body.get("code") == "self", raw[:160])

    # 在第二个连接上跑 pg_sleep，从主连接 kill
    state2 = {}

    def pg_long():
        state2["resp"] = post("/api/query",
                              {"connection_id": pcid2,
                               "sql": "SELECT pg_sleep(10)"}, timeout=40)[2]

    t2 = threading.Thread(target=pg_long, daemon=True)
    t2.start()
    time.sleep(1.5)
    victim = None
    for _ in range(40):
        for p in (processes(pcid).get("processes") or []):
            if not p.get("is_self") and "pg_sleep" in (p.get("sql") or ""):
                victim = p
                break
        if victim:
            break
        time.sleep(0.25)
    if check("P4 找到 pg_sleep 那条", victim is not None, str(victim)):
        status, raw, body = post("/api/admin/kill_process",
                                 {"connection_id": pcid, "id": victim["id"]})
        check("P4 kill 返回 ok", body.get("ok") is True, raw[:200])
        t2.join(timeout=30)
        resp = state2.get("resp") or {}
        check("P4 被 kill 的 pg_sleep 失败", resp.get("ok") is False,
              str(resp)[:200])
    disconnect(pcid2)
    disconnect(pcid)

# ---------- P5 非 SQL 后端 ----------
print("\n[P5] SQLite / Redis / MongoDB → unsupported")
for name, spec in (("sqlite", SQLITE), ("redis", REDIS), ("mongodb", MONGO)):
    c = connect(spec)
    if not (c is not None):
        print(f"  [SKIP] P5 连接 {name}（服务未启动）")
        continue
    check(f"P5 连接 {name}", True)
    b = processes(c)
    check(f"P5 {name} → ok:false + unsupported",
          b.get("ok") is False and b.get("code") == "unsupported", str(b)[:160])
    check(f"P5 {name} 不返回空数组冒充成功", "processes" not in b, str(sorted(b)))
    status, raw, body = post("/api/admin/kill_process",
                             {"connection_id": c, "id": "1"})
    check(f"P5 {name} kill → unsupported", body.get("code") == "unsupported",
          raw[:160])
    disconnect(c)

# ---------- P6 SQL Server / Oracle ----------
# 这两家是 ODBC 后端，查询语法与 MySQL/PG 完全不同；容器不在时按 SKIP。
print("\n[P6] SQL Server / Oracle（ODBC 后端）")
for name, spec in (("sqlserver", MSSQL), ("oracle", ORACLE)):
    c = connect(spec)
    if c is None:
        print(f"  [SKIP] P6 连接 {name}（容器未启动或凭据不对）")
        continue
    b = processes(c)
    if check(f"P6 {name} 进程列表 ok", b.get("ok") is True, str(b)[:200]):
        plist = b.get("processes") or []
        check(f"P6 {name} 列表非空", len(plist) >= 1, str(len(plist)))
        check(f"P6 {name} 有 is_self 那一条", find_self(b) is not None,
              str([(p.get("id"), p.get("is_self")) for p in plist[:4]]))
        me = find_self(b)
        if me:
            check(f"P6 {name} 自己的 id 是纯数字",
                  str(me.get("id", "")).isdigit(), str(me.get("id")))
            status, raw, body = post("/api/admin/kill_process",
                                     {"connection_id": c, "id": me["id"]})
            check(f"P6 {name} 结束自己 → code=self",
                  body.get("code") == "self", raw[:160])
    disconnect(c)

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
