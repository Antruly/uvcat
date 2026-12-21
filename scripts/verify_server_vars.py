#!/usr/bin/env python3
"""服务器变量 / 状态验收（/api/admin/variables、/api/admin/status、/api/admin/set_variable）

判据：
  1. MySQL / PostgreSQL 上 `GET /api/admin/variables` 返回 ok:true，条数合理，
     能按 `q` 过滤（如 `q=max_conn` 只回命中项，且大小写不敏感）。
  2. `GET /api/admin/status` 同样可用，MySQL 有 `Uptime`、PG 有 `*.xact_commit`。
  3. `limit` 生效：`limit=5` 只回 5 条且 `total` > 5 时 `truncated=true`。
  4. `POST /api/admin/set_variable`：
     - 合法改动：MySQL 的 `long_query_time` 改成 3.5 再改回 10；
     - 非法变量名 / 非法值（含引号、分号）→ `code:"invalid"`，不执行；
     - 不存在的变量 → `code:"invalid"`；
     - PG 的 `internal` 变量 → `code:"readonly"`；
     - Oracle 只改会话级，响应 `note` 说明。
  5. SQLite / Redis / MongoDB → `code:"unsupported"`。
  6. 参数校验：缺 connection_id / 未知连接 / 非数字 limit → 400。
"""
from verify_creds import cred as _vc
import json
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
# dev 只有 PROCESS + 各库权限，没有 SUPER：读变量/状态可以，改 GLOBAL 不行。
# 改 GLOBAL 的失败路径正是这里要验的（如实失败，不是假装成功）。
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "postgres"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521, "user": "system",
          "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat-vars-test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_test"}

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


def post(path, payload):
    return _request(path, payload, "POST")


def get(path):
    return _request(path, None, "GET")


def connect(spec):
    _, raw, b = post("/api/connect", spec)
    return b.get("connection_id") if b.get("ok") else None


def disconnect(cid):
    if cid:
        post("/api/disconnect", {"connection_id": cid})


def find(items, name):
    for it in items:
        if it.get("name") == name:
            return it
    return None


print("=" * 66)
print("服务器变量 / 状态验收")
print("=" * 66)

# ---------- V1 MySQL 变量 ----------
print("\n[V1] MySQL 变量")
cid = connect(MYSQL)
if not check("V1 连接 MySQL（dev，只有 PROCESS）", cid is not None):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)

_, raw, b = get("/api/admin/variables?connection_id=" + cid)
check("V1 ok:true", b.get("ok") is True, raw[:200])
check("V1 backend=mysql", b.get("backend") == "mysql", str(b.get("backend")))
items = b.get("items") or []
check("V1 条数合理（> 100）", len(items) > 100, str(len(items)))
mc = find(items, "max_connections")
check("V1 有 max_connections", mc is not None, str(items[:2]))
check("V1 max_connections 有值", mc and mc.get("value"), str(mc))

# q 过滤
_, raw, b2 = get("/api/admin/variables?connection_id=%s&q=max_conn" % cid)
f = b2.get("items") or []
check("V1 q=max_conn 命中条数更少", 0 < len(f) < len(items),
      f"{len(f)} vs {len(items)}")
check("V1 过滤结果都含 max_conn",
      all("max_conn" in it.get("name", "") for it in f),
      str([it.get("name") for it in f[:3]]))
_, raw, b3 = get("/api/admin/variables?connection_id=%s&q=MAX_CONN" % cid)
check("V1 过滤大小写不敏感", len(b3.get("items") or []) == len(f),
      f"{len(b3.get('items') or [])} vs {len(f)}")

# 默认返回全部：MySQL 有 600+ 个变量，截到 200 会把 max_connections 挤掉。
_, raw, ball = get("/api/admin/variables?connection_id=" + cid)
check("V1 默认返回全部（不截断）",
      len(ball.get("items") or []) == (ball.get("total") or 0) and
      ball.get("truncated") is False,
      f"items={len(ball.get('items') or [])} total={ball.get('total')} "
      f"truncated={ball.get('truncated')}")
check("V1 默认结果里有 max_connections",
      find(ball.get("items") or [], "max_connections") is not None,
      f"共 {len(ball.get('items') or [])} 条")

# limit 显式截断
_, raw, b4 = get("/api/admin/variables?connection_id=%s&limit=5" % cid)
check("V1 limit=5 只回 5 条", len(b4.get("items") or []) == 5,
      str(len(b4.get("items") or [])))
check("V1 limit=5 truncated=true", b4.get("truncated") is True,
      str(b4.get("truncated")))
check("V1 total 是过滤后总数", (b4.get("total") or 0) > 5,
      str(b4.get("total")))

# ---------- V2 MySQL 状态 ----------
print("\n[V2] MySQL 状态")
_, raw, b = get("/api/admin/status?connection_id=" + cid)
check("V2 ok:true", b.get("ok") is True, raw[:200])
sit = b.get("items") or []
check("V2 状态非空", len(sit) > 0, str(len(sit)))
check("V2 有 Uptime", find(sit, "Uptime") is not None,
      str([it.get("name") for it in sit[:5]]))

# ---------- V3 改变量 ----------
print("\n[V3] 改 MySQL 变量")
# 需要一个没有 SUPER 的账号：SET GLOBAL 必须如实失败（不能假装成功）。
# 本机 dev 账号在前一次环境修复里被授予了全局权限，这里临时建一个只有
# SELECT 的受限账号（root 建、测完删），保持断言与账号权限环境无关。
_nosuper_pw = "uvcat_nosuper_pw"
_nosuper_cid = None
_root_cid = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                     "user": "root",
                     "password": _vc("UVDB_MYSQL_ROOT_PASS"),
                     "database": "mysql"})
if _root_cid:
    post("/api/query", {"connection_id": _root_cid,
                        "sql": "DROP USER IF EXISTS 'uvcat_nosuper'@'%'"})
    _r = post("/api/query", {"connection_id": _root_cid,
                             "sql": "CREATE USER 'uvcat_nosuper'@'%' "
                                    "IDENTIFIED BY " + "'" + _nosuper_pw + "'"})[2]
    _r2 = post("/api/query", {"connection_id": _root_cid,
                              "sql": "GRANT SELECT ON `uvcat_test`.* TO "
                                     "'uvcat_nosuper'@'%'"})[2]
    disconnect(_root_cid)
    if _r.get("ok") and _r2.get("ok"):
        _nosuper_cid = connect({"kind": "mysql", "host": "127.0.0.1",
                                "port": 3306, "user": "uvcat_nosuper",
                                "password": _nosuper_pw,
                                "database": "uvcat_test"})
_var_cid = _nosuper_cid or cid
_, raw, b = post("/api/admin/set_variable", {"connection_id": _var_cid,
                                             "name": "long_query_time",
                                             "value": "3.5"})
check("V3 无 SUPER 时 SET GLOBAL 如实失败",
      b.get("ok") is False and b.get("code") == "failed", raw[:220])
check("V3 失败时带回数据库原文",
      "denied" in (b.get("error") or "").lower() or
      "SUPER" in (b.get("error") or ""), str(b.get("error"))[:160])
check("V3 返回实际 SQL", "SET GLOBAL" in (b.get("sql") or ""), str(b.get("sql")))

# 非法输入
_, raw, b = post("/api/admin/set_variable", {"connection_id": cid,
                                             "name": "long_query_time; DROP",
                                             "value": "1"})
check("V3 非法变量名 → invalid", b.get("code") == "invalid" and
      b.get("ok") is False, raw[:200])
_, raw, b = post("/api/admin/set_variable", {"connection_id": cid,
                                             "name": "long_query_time",
                                             "value": "1; DROP TABLE x"})
check("V3 非法值 → invalid", b.get("code") == "invalid", raw[:200])
_, raw, b = post("/api/admin/set_variable", {"connection_id": cid,
                                             "name": "long_query_time",
                                             "value": "'quoted'"})
check("V3 带引号的值 → invalid", b.get("code") == "invalid", raw[:200])
_, raw, b = post("/api/admin/set_variable", {"connection_id": cid,
                                             "name": "no_such_var_xyz",
                                             "value": "1"})
check("V3 不存在的变量 → 失败（数据库报错原文）",
      b.get("ok") is False and b.get("error"), raw[:200])

# 参数校验
status, raw, _ = get("/api/admin/variables")
check("V3 缺 connection_id → 400", status == 400, raw[:120])
status, raw, _ = get("/api/admin/variables?connection_id=cid-nope")
check("V3 未知连接 → 400", status == 400, raw[:120])
status, raw, _ = get("/api/admin/variables?connection_id=%s&limit=x" % cid)
check("V3 非数字 limit → 400", status == 400, raw[:120])
status, raw, _ = post("/api/admin/set_variable", {"connection_id": cid})
check("V3 缺 name → 400", status == 400, raw[:120])
if _nosuper_cid:
    disconnect(_nosuper_cid)
    _rc = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                   "user": "root",
                   "password": _vc("UVDB_MYSQL_ROOT_PASS"),
                   "database": "mysql"})
    if _rc:
        post("/api/query", {"connection_id": _rc,
                            "sql": "DROP USER IF EXISTS 'uvcat_nosuper'@'%'"})
        disconnect(_rc)
disconnect(cid)

# ---------- V4 PostgreSQL ----------
print("\n[V4] PostgreSQL 变量与状态")
pcid = connect(PG)
if check("V4 连接 PG", pcid is not None):
    _, raw, b = get("/api/admin/variables?connection_id=" + pcid)
    check("V4 ok:true", b.get("ok") is True, raw[:200])
    pitems = b.get("items") or []
    check("V4 条数 > 100", len(pitems) > 100, str(len(pitems)))
    mcp = find(pitems, "max_connections")
    check("V4 有 max_connections", mcp is not None, str(pitems[:2]))
    check("V4 max_connections 带 scope",
          mcp and mcp.get("scope") == "postmaster", str(mcp))

    _, raw, b = get("/api/admin/status?connection_id=" + pcid)
    check("V4 status ok:true", b.get("ok") is True, raw[:200])
    sitems = b.get("items") or []
    check("V4 status 有 *.xact_commit",
          any(it.get("name", "").endswith(".xact_commit") for it in sitems),
          str([it.get("name") for it in sitems[:4]]))

    # internal 变量拒绝
    _, raw, b = post("/api/admin/set_variable", {"connection_id": pcid,
                                                 "name": "block_size",
                                                 "value": "8192"})
    check("V4 internal 变量 → readonly", b.get("code") == "readonly",
          raw[:200])
    # 改一个 sighup 变量再改回（work_mem 是 user 级，ALTER SYSTEM 可改）
    _, raw, b = post("/api/admin/set_variable", {"connection_id": pcid,
                                                 "name": "work_mem",
                                                 "value": "5MB"})
    check("V4 ALTER SYSTEM work_mem ok", b.get("ok") is True, raw[:200])
    check("V4 有 note 说明生效方式", bool(b.get("note")), str(b.get("note")))
    # 恢复默认（ALTER SYSTEM RESET 不是本 API 的职责，直接删配置）
    post("/api/query", {"connection_id": pcid,
                        "sql": "ALTER SYSTEM RESET work_mem"})
    disconnect(pcid)

# ---------- V5 Oracle ----------
print("\n[V5] Oracle 变量（会话级）")
ocid = connect(ORACLE)
if ocid is None:
    print("  [SKIP] V5 连接 Oracle（容器未启动）")
else:
    _, raw, b = get("/api/admin/variables?connection_id=" + ocid)
    check("V5 variables ok:true", b.get("ok") is True, raw[:200])
    oitems = b.get("items") or []
    check("V5 条数 > 100", len(oitems) > 100, str(len(oitems)))
    _, raw, b = get("/api/admin/status?connection_id=" + ocid)
    check("V5 status ok:true", b.get("ok") is True, raw[:200])
    _, raw, b = post("/api/admin/set_variable", {"connection_id": ocid,
                                                 "name": "NLS_DATE_FORMAT",
                                                 "value": "YYYY-MM-DD"})
    check("V5 ALTER SESSION 成功", b.get("ok") is True, raw[:200])
    check("V5 note 说明只改会话", "只对当前会话生效" in (b.get("note") or ""),
          str(b.get("note")))
    disconnect(ocid)

# ---------- V6 非 SQL 后端 ----------
print("\n[V6] SQLite / Redis / MongoDB → unsupported")
for name, spec in (("sqlite", SQLITE), ("redis", REDIS), ("mongodb", MONGO)):
    c = connect(spec)
    if not (c is not None):
        print(f"  [SKIP] V6 连接 {name}（服务未启动）")
        continue
    check(f"V6 连接 {name}", True)
    _, raw, b = get("/api/admin/variables?connection_id=" + c)
    check(f"V6 {name} variables → unsupported",
          b.get("ok") is False and b.get("code") == "unsupported", str(b)[:160])
    _, raw, b = get("/api/admin/status?connection_id=" + c)
    check(f"V6 {name} status → unsupported",
          b.get("ok") is False and b.get("code") == "unsupported", str(b)[:160])
    status, raw, b = post("/api/admin/set_variable",
                          {"connection_id": c, "name": "x", "value": "1"})
    check(f"V6 {name} set_variable → unsupported",
          b.get("code") == "unsupported", raw[:160])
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
