#!/usr/bin/env python3
"""管理类路由验收：用户 / 事件 / 权限 / 传输 / 取消 / 健康检查。

覆盖 8 条「实现存在、此前无套件」的路由，一条路由至少一个用例：

  1. GET  /api/health               —— ok:true 且带 service 字段
  2. GET  /api/meta/users           —— 至少 1 个用户，含 user/host，不含口令字段
  3. GET  /api/meta/user_details    —— 用 users 的第一个用户查详情，字段齐全
  4. GET  /api/meta/server_privileges —— 返回数组（可为空，类型必须对）
  5. POST /api/user/alter           —— 建临时用户 → 改口令 → 新口令真能连上 →
                                       删用户 → 再连必须失败
  6. GET  /api/meta/events          —— 建一次性 EVENT → 列表可见 → 删掉 → 列表消失
  7. POST /api/transfer             —— 两个 MySQL 库搬一张小表；dry_run 不落库，
                                       apply 后目标行数一致
  8. POST /api/cancel               —— 异步起长查询 → 取消 → 原请求返回错误 →
                                       连接仍可用（后续 SELECT 1 成功）。
                                       MySQL / PostgreSQL 验证取消本身；其余后端
                                       不支持取消，按能力位 SKIP（不算 PASS）。

依赖与其它套件相同的容器（MySQL 用 root，因为 mysql.user 需要权限）：
  devdb-mysql     127.0.0.1:3306（root / ***）
  devdb-postgres  127.0.0.1:5432（dev / ***）
Redis / MongoDB / SQLite 只用来确认「取消需要的能力位」缺失时如实 SKIP。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
口令一律打印成 ***。
"""
from verify_creds import cred as _vc
import json
import random
import string
import sys
import threading
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")

# 与其它套件一致的容器凭据
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "root", "password": _vc("UVDB_MYSQL_ROOT_PASS")}
MYSQL_DB = "uvcat_test"
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432,
      "user": "dev", "password": _vc("UVCAT_PG_PASSWORD"),
      "database": "uvcat_pg"}

TMP_USER = "uv_test_user"
TMP_DB_SRC = "uv_admin_src"
TMP_DB_DST = "uv_admin_dst"
TMP_TABLE = "uv_admin_t"
TMP_EVENT = "uv_admin_event"

PASS, FAIL, SKIP = [], [], []
TEMP_PASSWORDS = []   # 脚本运行中生成的口令，只用于日志掩码


def mask(text):
    for secret in [MYSQL["password"], PG["password"]] + TEMP_PASSWORDS:
        text = str(text).replace(secret, "***")
    return text


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def skip(name, reason):
    """按能力位跳过：明确登记，不进 PASS 计数。"""
    SKIP.append(name)
    print(f"  [SKIP] {name}  {reason}")


_LOCAL_TOKEN = None


def _local_token():
    """本机回环用 /api/auth/local-login 获取 local/admin 令牌（登录页始终生效）。"""
    global _LOCAL_TOKEN
    if _LOCAL_TOKEN is not None:
        return _LOCAL_TOKEN
    data = b"{}"
    req = urllib.request.Request(
        API + "/api/auth/local-login", data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            _LOCAL_TOKEN = (json.loads(r.read().decode("utf-8", "replace")) or {}).get("token") or ""
    except Exception:
        _LOCAL_TOKEN = ""
    return _LOCAL_TOKEN


def _request(path, payload=None, method=None, timeout=120):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
    headers = {"Content-Type": "application/json; charset=utf-8"}
    if path not in ("/api/health", "/api/auth/local-login", "/api/auth/login"):
        tok = _local_token()
        if tok:
            headers["Authorization"] = "Bearer " + tok
    req = urllib.request.Request(
        API + path, data=data, headers=headers,
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        status = e.code
    except Exception as e:  # 连接层错误也返回可读结构
        return 0, str(e), {"ok": False, "error": f"{type(e).__name__}: {e}"}
    try:
        body = json.loads(raw)
    except json.JSONDecodeError:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return status, raw, body


def post(path, payload):
    return _request(path, payload, "POST")


def get(path):
    return _request(path, None, "GET")


def connect(spec, timeout=30):
    _, _, b = post("/api/connect", spec)
    return b.get("connection_id") if b.get("ok") else None


def q(cid, sql):
    _, raw, b = post("/api/query", {"connection_id": cid, "sql": sql})
    return b, raw

def scalar(cid, sql):
    b, _ = q(cid, sql)
    if not b.get("ok") or not b.get("rows") or not b["rows"][0]:
        return None
    return b["rows"][0][0]


def rand_password(tag):
    alphabet = string.ascii_letters + string.digits
    tail = "".join(random.choice(alphabet) for _ in range(20))
    pw = f"Uv{tag}_{tail}9"
    TEMP_PASSWORDS.append(pw)
    return pw


# ======================================================================
# 1. /api/health
# ======================================================================
def test_health():
    print("\n[health] GET /api/health")
    status, raw, b = get("/api/health")
    check("health.ok", status == 200 and b.get("ok") is True,
          f"HTTP {status} {raw[:200]}")
    check("health.service", isinstance(b.get("service"), str) and
          bool(b.get("service")), f"service={b.get('service')!r}")


# ======================================================================
# 2. /api/meta/users
# ======================================================================
def test_meta_users(cid):
    print("\n[meta/users] GET /api/meta/users")
    status, raw, b = get(f"/api/meta/users?connection_id={cid}")
    users = b.get("users")
    if not check("users.ok", status == 200 and b.get("ok") is True
                 and isinstance(users, list), f"HTTP {status} {raw[:200]}"):
        return None
    check("users.至少 1 个用户", len(users) >= 1, f"{len(users)} 个")
    first = users[0] if users else {}
    check("users.项含 user/host",
          all(isinstance(first.get(k), str) and first.get(k) != ""
              for k in ("user", "host")),
          json.dumps(first, ensure_ascii=False)[:200])
    # 口令字段：字段名里出现 pass / pwd / auth_string 一律视为泄露
    leak_keys = set()
    for item in users:
        for k in item:
            lk = k.lower()
            if "pass" in lk or "pwd" in lk or "auth_string" in lk:
                leak_keys.add(k)
    check("users.不含口令字段", not leak_keys, f"泄露字段={sorted(leak_keys)}")
    check("users.响应原文不含口令值",
          MYSQL["password"] not in raw and PG["password"] not in raw)
    return users[0] if users else None


# ======================================================================
# 3. /api/meta/user_details
# ======================================================================
def test_user_details(cid, first_user):
    print("\n[meta/user_details] GET /api/meta/user_details")
    status, raw, b = get(f"/api/meta/user_details?connection_id={cid}")
    details = b.get("users")
    if not check("details.ok", status == 200 and b.get("ok") is True
                 and isinstance(details, list), f"HTTP {status} {raw[:200]}"):
        return
    if first_user is None:
        check("details.有可用于比对的用户", False, "users 为空")
        return
    name = first_user.get("user") or first_user.get("name")
    row = next((d for d in details if d.get("name") == name), None)
    check("details.含 users 里的第一个用户",
          row is not None, f"查找 name={name!r}")
    if row is None:
        return
    check("details.字段齐全（name/host/attributes/created）",
          all(k in row for k in ("name", "host", "attributes", "created")),
          json.dumps(row, ensure_ascii=False)[:200])
    check("details.attributes 非空",
          isinstance(row.get("attributes"), str) and
          row.get("attributes") != "", row.get("attributes"))
    check("details.响应原文不含口令值",
          MYSQL["password"] not in raw and PG["password"] not in raw)


# ======================================================================
# 4. /api/meta/server_privileges
# ======================================================================
def test_server_privileges(cid):
    print("\n[meta/server_privileges] GET /api/meta/server_privileges")
    status, raw, b = get(f"/api/meta/server_privileges?connection_id={cid}")
    privs = b.get("privileges")
    check("server_privs.ok", status == 200 and b.get("ok") is True,
          f"HTTP {status} {raw[:200]}")
    check("server_privs.返回数组", isinstance(privs, list),
          f"type={type(privs).__name__} {raw[:200]}")
    if isinstance(privs, list) and privs:
        check("server_privs.项含 grantee/privilege/object",
              all(all(k in p for k in ("grantee", "privilege", "object"))
                  for p in privs[:5]),
              json.dumps(privs[0], ensure_ascii=False)[:200])
    else:
        # 允许为空，但类型必须对；空数组按已覆盖处理
        check("server_privs.空数组也合法（类型已断言）", privs == [], raw[:200])


# ======================================================================
# 5. /api/user/alter
# ======================================================================
def test_user_alter(cid):
    print("\n[user/alter] POST /api/user/alter（建 → 改口令 → 真连 → 删 → 连失败）")
    first_pw = rand_password("First")
    new_pw = rand_password("New")
    user_spec = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                 "user": TMP_USER, "password": first_pw}

    # 清理上一轮可能残留的同名用户，保证从干净状态开始
    q(cid, f"DROP USER IF EXISTS '{TMP_USER}'@'%'")

    _, raw, b = post("/api/create/user",
                     {"connection_id": cid, "name": TMP_USER, "host": "%",
                      "password": first_pw})
    if not check("alter.建临时用户", b.get("ok") is True,
                 f"{raw[:250]}"):
        return

    # 用初始口令真的能连上（建立用户本身正确）
    cid0 = connect(user_spec)
    check("alter.初始口令可连接", cid0 is not None, str(user_spec["user"]))
    if cid0:
        post("/api/disconnect", {"connection_id": cid0})

    # alter_password：走 /api/user/alter 的 password 分支
    _, raw, b = post("/api/user/alter",
                     {"connection_id": cid, "user": TMP_USER, "host": "%",
                      "password": new_pw})
    check("alter.改口令 ok", b.get("ok") is True, raw[:250])
    check("alter.改口令 SQL 为 ALTER USER",
          "ALTER USER" in (b.get("sql") or ""), (b.get("sql") or "")[:150])

    # 旧口令必须失效（只断言 ok:true 不够）
    old_cid = connect(dict(user_spec, password=first_pw))
    check("alter.旧口令已失效", old_cid is None,
          "" if old_cid is None else "旧口令仍能连接")
    if old_cid:
        post("/api/disconnect", {"connection_id": old_cid})

    # 新口令真的能连上，而且能执行查询
    new_cid = connect(dict(user_spec, password=new_pw))
    if not check("alter.新口令可建立新会话", new_cid is not None,
                 str(user_spec["user"])):
        q(cid, f"DROP USER IF EXISTS '{TMP_USER}'@'%'")
        return
    one, one_raw = q(new_cid, "SELECT 1")
    check("alter.新会话可查询", one.get("ok") is True and
          one.get("rows") == [["1"]], one_raw[:200])
    post("/api/disconnect", {"connection_id": new_cid})

    # drop_user
    _, raw, b = post("/api/user/alter",
                     {"connection_id": cid, "user": TMP_USER, "host": "%",
                      "drop": True})
    check("alter.删用户 ok", b.get("ok") is True, raw[:250])
    check("alter.删用户 SQL 为 DROP USER",
          "DROP USER" in (b.get("sql") or ""), (b.get("sql") or "")[:150])

    # 删除后必须连不上
    gone = connect(dict(user_spec, password=new_pw))
    check("alter.删除后连接失败", gone is None,
          "" if gone is None else "删除后仍能连接")
    if gone:
        post("/api/disconnect", {"connection_id": gone})

    # alter_user：改属性（默认密码过期策略，再改回来），验证 attributes 分支
    _, raw, b = post("/api/create/user",
                     {"connection_id": cid, "name": TMP_USER, "host": "%",
                      "password": new_pw})
    if b.get("ok") is True:
        _, raw, b = post("/api/user/alter",
                         {"connection_id": cid, "user": TMP_USER,
                          "host": "%",
                          "attributes": "PASSWORD EXPIRE INTERVAL 90 DAY"})
        check("alter.attributes 分支 ok", b.get("ok") is True, raw[:250])
        check("alter.attributes SQL 为 ALTER USER",
              "ALTER USER" in (b.get("sql") or ""), (b.get("sql") or "")[:150])
        q(cid, f"DROP USER IF EXISTS '{TMP_USER}'@'%'")
    else:
        check("alter.attributes 分支准备用户", False, raw[:200])


# ======================================================================
# 6. /api/meta/events
# ======================================================================
def test_events(cid):
    print("\n[meta/events] GET /api/meta/events")
    q(cid, f"DROP EVENT IF EXISTS `{MYSQL_DB}`.`{TMP_EVENT}`")

    _, raw, b = post("/api/create/event",
                     {"connection_id": cid, "schema": MYSQL_DB,
                      "name": TMP_EVENT, "schedule": "EVERY 1 DAY",
                      "body": "SELECT 1"})
    if not check("events.建一次性 EVENT", b.get("ok") is True, raw[:250]):
        return
    check("events.建 EVENT 的 SQL 正确",
          "ON SCHEDULE EVERY 1 DAY" in (b.get("sql") or "") and
          "DO SELECT 1" in (b.get("sql") or ""), (b.get("sql") or "")[:200])

    _, raw, b = get(f"/api/meta/events?connection_id={cid}&schema={MYSQL_DB}")
    names = [e.get("name") for e in (b.get("events") or [])]
    check("events.列表能看到", b.get("ok") is True and TMP_EVENT in names,
          f"events={names} {raw[:200]}")
    ev = next((e for e in (b.get("events") or [])
               if e.get("name") == TMP_EVENT), None)
    if ev is not None:
        check("events.项含 status/ddl",
              bool(ev.get("status")) and "CREATE" in (ev.get("ddl") or ""),
              json.dumps(ev, ensure_ascii=False)[:200])

    b, raw = q(cid, f"DROP EVENT `{MYSQL_DB}`.`{TMP_EVENT}`")
    check("events.删除 EVENT", b.get("ok") is True, raw[:200])

    _, raw, b = get(f"/api/meta/events?connection_id={cid}&schema={MYSQL_DB}")
    names = [e.get("name") for e in (b.get("events") or [])]
    check("events.列表里消失", b.get("ok") is True and TMP_EVENT not in names,
          f"events={names}")


# ======================================================================
# 7. /api/transfer
# ======================================================================
def test_transfer(cid):
    print("\n[transfer] POST /api/transfer（dry_run 不落库 / apply 行数一致）")
    # 两个库：源库建表 + 3 行；目标库清空
    for db in (TMP_DB_SRC, TMP_DB_DST):
        q(cid, f"DROP DATABASE IF EXISTS `{db}`")
        b, raw = q(cid, f"CREATE DATABASE `{db}`")
        if not check(f"transfer.建库 {db}", b.get("ok") is True, raw[:200]):
            return
    b, raw = q(cid, f"CREATE TABLE `{TMP_DB_SRC}`.`{TMP_TABLE}` "
                       "(id INT PRIMARY KEY, v VARCHAR(32))")
    if not check("transfer.建源表", b.get("ok") is True, raw[:200]):
        return
    b, raw = q(cid, f"INSERT INTO `{TMP_DB_SRC}`.`{TMP_TABLE}` VALUES "
                       "(1,'a'),(2,'b'),(3,'c')")
    check("transfer.源表 3 行", b.get("ok") is True and
          b.get("affected_rows") == 3, raw[:200])

    src = connect(dict(MYSQL, database=TMP_DB_SRC))
    dst = connect(dict(MYSQL, database=TMP_DB_DST))
    if not check("transfer.两条连接", src is not None and dst is not None):
        return

    req = {"src_connection_id": src, "dst_connection_id": dst,
           "src_schema": TMP_DB_SRC, "dst_schema": TMP_DB_DST,
           "tables": [TMP_TABLE]}

    # dry_run=true：只出脚本，目标库不能有表
    _, raw, b = post("/api/transfer", dict(req, dry_run=True))
    check("transfer.dry_run ok", b.get("ok") is True and
          b.get("applied") is False, raw[:300])
    check("transfer.dry_run 生成结构脚本",
          "CREATE TABLE" in (b.get("structure_script") or ""),
          (b.get("structure_script") or "")[:150])
    check("transfer.dry_run 生成 3 条 INSERT",
          b.get("data_inserts") == 3, f"data_inserts={b.get('data_inserts')}")
    n = scalar(cid, f"SELECT COUNT(*) FROM information_schema.TABLES "
                    f"WHERE TABLE_SCHEMA='{TMP_DB_DST}' "
                    f"AND TABLE_NAME='{TMP_TABLE}'")
    check("transfer.dry_run 不落库（目标表不存在）", n == "0", f"count={n}")

    # apply（dry_run=false）：结构与数据都过去，目标行数一致
    _, raw, b = post("/api/transfer", dict(req, dry_run=False))
    check("transfer.apply ok", b.get("ok") is True and
          b.get("applied") is True and b.get("failures") == [], raw[:300])
    dst_rows = scalar(cid, f"SELECT COUNT(*) FROM `{TMP_DB_DST}`.`{TMP_TABLE}`")
    src_rows = scalar(cid, f"SELECT COUNT(*) FROM `{TMP_DB_SRC}`.`{TMP_TABLE}`")
    check("transfer.apply 目标库行数与源一致",
          dst_rows == src_rows == "3", f"src={src_rows} dst={dst_rows}")
    vals = scalar(cid, f"SELECT GROUP_CONCAT(v ORDER BY id) "
                       f"FROM `{TMP_DB_DST}`.`{TMP_TABLE}`")
    check("transfer.apply 数据内容一致", vals == "a,b,c", f"v={vals}")

    # 两个库都清掉，避免影响后续套件
    for db in (TMP_DB_SRC, TMP_DB_DST):
        q(cid, f"DROP DATABASE IF EXISTS `{db}`")


# ======================================================================
# 8. /api/cancel
# ======================================================================
def run_async_query(cid, sql):
    """在后台线程发 /api/query，返回 (thread, result_box)。"""
    box = {}

    def worker():
        t0 = time.time()
        _, raw, body = _request("/api/query",
                                {"connection_id": cid, "sql": sql}, "POST",
                                timeout=120)
        box["elapsed"] = time.time() - t0
        box["body"] = body
        box["raw"] = raw

    th = threading.Thread(target=worker, daemon=True)
    th.start()
    return th, box


def test_cancel_mysql():
    print("\n[cancel] POST /api/cancel（MySQL）")
    cid = connect(dict(MYSQL, database=MYSQL_DB))
    if not check("cancel.mysql 连接", cid is not None):
        return
    # 必须让语句真的处于「执行中」，KILL QUERY 才能打断。
    # `SELECT SLEEP(30)` 单行时 MySQL 把中断当正常返回（SLEEP 返回 1，
    # 驱动看到的是成功）；套一层派生表/多行后，中断会作为错误抛出。
    sql = ("SELECT SLEEP(30) FROM "
           "(SELECT 1 UNION ALL SELECT 2 UNION ALL SELECT 3) t")
    th, box = run_async_query(cid, sql)
    time.sleep(0.2)
    status, raw, b = post("/api/cancel", dict(MYSQL, connection_id=cid))
    check("cancel.mysql 取消请求 ok", status == 200 and b.get("ok") is True,
          raw[:250])
    check("cancel.mysql 返回 KILL QUERY",
          "KILL QUERY" in (b.get("sql") or ""), (b.get("sql") or "")[:150])
    th.join(timeout=60)
    if not check("cancel.mysql 原请求已结束", not th.is_alive(),
                 f"elapsed={box.get('elapsed')}"):
        return
    body = box.get("body") or {}
    elapsed = box.get("elapsed") or 0
    # 重点：原请求必须返回错误（被取消），而不是 30 秒后成功
    check("cancel.mysql 原请求返回错误（被取消）",
          body.get("ok") is False, mask(box.get("raw", ""))[:300])
    check("cancel.mysql 错误文本说明被中断",
          "interrupted" in (body.get("error") or "").lower() or
          "canceling" in (body.get("error") or "").lower(),
          (body.get("error") or "")[:200])
    check("cancel.mysql 取消及时（<5s，非跑满 30s）", elapsed < 5,
          f"elapsed={elapsed:.2f}s")
    # 连接仍可用
    b2, raw2 = q(cid, "SELECT 1")
    check("cancel.mysql 取消后连接仍可用",
          b2.get("ok") is True and b2.get("rows") == [["1"]], raw2[:200])
    post("/api/disconnect", {"connection_id": cid})


def test_cancel_pg():
    print("\n[cancel] POST /api/cancel（PostgreSQL）")
    cid = connect(PG)
    if cid is None:
        skip("cancel.postgres", "PostgreSQL 容器不可用")
        return
    th, box = run_async_query(cid, "SELECT pg_sleep(30)")
    time.sleep(0.25)
    status, raw, b = post("/api/cancel", dict(PG, connection_id=cid))
    check("cancel.pg 取消请求 ok", status == 200 and b.get("ok") is True,
          raw[:250])
    check("cancel.pg 返回 pg_cancel_backend",
          "pg_cancel_backend" in (b.get("sql") or ""),
          (b.get("sql") or "")[:150])
    th.join(timeout=60)
    if not check("cancel.pg 原请求已结束", not th.is_alive()):
        return
    body = box.get("body") or {}
    check("cancel.pg 原请求返回错误（被取消）", body.get("ok") is False,
          mask(box.get("raw", ""))[:300])
    check("cancel.pg 错误文本说明被取消",
          "cancel" in (body.get("error") or "").lower(),
          (body.get("error") or "")[:200])
    b2, raw2 = q(cid, "SELECT 1")
    check("cancel.pg 取消后连接仍可用",
          b2.get("ok") is True and b2.get("rows") == [["1"]], raw2[:200])
    post("/api/disconnect", {"connection_id": cid})


def test_cancel_capability():
    """其余后端：不暴露 server session id，应如实拒绝，按能力位 SKIP。"""
    print("\n[cancel] 能力位（非 MySQL/PG 后端）")
    probes = [
        ("sqlite", {"kind": "sqlite", "database": "/tmp/uvcat_admin.db"}),
        ("redis", {"kind": "redis", "host": "127.0.0.1", "port": 6379}),
        ("mongodb", {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
                     "database": "uvcat_admin"}),
    ]
    for label, spec in probes:
        cid = connect(spec)
        if cid is None:
            skip(f"cancel.{label} 能力位", "后端容器/库不可用")
            continue
        status, raw, b = post("/api/cancel", {"connection_id": cid})
        refused = (status == 400 and b.get("ok") is False and
                   "session id" in (b.get("error") or ""))
        check(f"cancel.{label} 如实拒绝（无取消能力）", refused, raw[:200])
        post("/api/disconnect", {"connection_id": cid})
    skip("cancel.非 MySQL/PG 取消", "这些后端不暴露 server session id，"
         "按能力位 SKIP（未计入 PASS）")


# ======================================================================
# 清理
# ======================================================================
def cleanup(cid):
    if cid is None:
        return
    q(cid, f"DROP USER IF EXISTS '{TMP_USER}'@'%'")
    q(cid, f"DROP EVENT IF EXISTS `{MYSQL_DB}`.`{TMP_EVENT}`")
    for db in (TMP_DB_SRC, TMP_DB_DST):
        q(cid, f"DROP DATABASE IF EXISTS `{db}`")


def main():
    print("=" * 70)
    print("管理类路由验收（用户 / 事件 / 权限 / 传输 / 取消 / 健康检查）")
    print("=" * 70)

    test_health()

    cid = connect(dict(MYSQL, database=MYSQL_DB))
    if not check("admin.mysql 连接（root）", cid is not None):
        print("\n无法连接 MySQL，后续用例跳过")
    else:
        try:
            first = test_meta_users(cid)
            test_user_details(cid, first)
            test_server_privileges(cid)
            test_user_alter(cid)
            test_events(cid)
            test_transfer(cid)
        finally:
            cleanup(cid)

    test_cancel_mysql()
    test_cancel_pg()
    test_cancel_capability()

    print("\n" + "=" * 70)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
    if FAIL:
        print("\n失败项:")
        for f in FAIL:
            print("  ✗", f)
    if SKIP:
        print("\n跳过项:")
        for s in SKIP:
            print("  -", s)
    print("=" * 70)
    sys.exit(1 if FAIL else 0)


if __name__ == "__main__":
    main()
