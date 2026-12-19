#!/usr/bin/env python3
"""真实环境模拟验收（MySQL + 生产风格数据/负载/脱敏/RBAC/MCP）

在本地 Docker MySQL 上模拟一套「生产库 → 报表/灾备库」场景，全部走 uvcat HTTP API：
  R1 真实业务库：customers / products / orders / order_items / order_logs，
     含索引、唯一键、JSON 列、中文姓名/手机号/证件/邮箱/地址/车牌、跨表引用与日志文本
  R2 智能同步：dry-run → 结构+数据自动同步 → 完成后二次差异比对 → 幂等 →
     增量（更新/新增/删除）→ 完成后二次比对
  R3 自适应控制（真实 MySQL）：
     - 本机 CPU 高负载（启动真实 CPU 占用进程）触发暂停 + 降批大小
     - 目标库写入变慢（BEFORE INSERT 触发器注入 2ms/行延迟）触发远端延迟降速/暂停
     - 并发写入（initial_concurrency=3）与同步期间源库并发业务查询同时进行，数据仍一致
  R4 整库脱敏（真实 MySQL）：dry-run → 应用；PII 格式保持、时间列不变、
     非敏感列不变、JSON 内嵌与跨表文本同原值同假名（customers ↔ orders.note ↔ order_logs）
  R5 隐私模式 / 本地 RBAC / API Key / MCP / 审批 / 审计回放 / 危险命令拦截：
     在真实库上验证 masked 只读强制脱敏、real 看真实值、MCP 查询、审批执行、
     审计落盘与回放、无 WHERE 删除被拦截

只依赖标准库；服务需已启动（UVCAT_API 可覆盖端口），MySQL 容器 devdb-mysql 可用。
"""
import ast
import csv
import json
import os
import pathlib
import re
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

from verify_creds import cred as _vc

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
_LOCAL_TOKEN = None


def _local_token():
    """本机回环用 /api/auth/local-login 取得 local/admin 令牌（认证始终生效）。"""
    global _LOCAL_TOKEN
    if _LOCAL_TOKEN is not None:
        return _LOCAL_TOKEN
    req = urllib.request.Request(
        API + "/api/auth/local-login", data=b"{}",
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            _LOCAL_TOKEN = (json.loads(r.read().decode("utf-8", "replace")) or {}).get("token") or ""
    except Exception:
        _LOCAL_TOKEN = ""
    return _LOCAL_TOKEN
SRC_DB = "uv_real_src"
DST_DB = "uv_real_dst"
MASK_DB = "uv_real_mask"
TEMPLATE = "uv_real_tmpl"
USERS = ["uvreal_admin", "uvreal_real", "uvreal_masked"]
KEYS = ["uvreal_real_key", "uvreal_masked_key"]
PASS, FAIL = [], []


def request(path, payload=None, token=None, api_key=None, method=None,
            timeout=300, raw=False):
    data = None if payload is None else json.dumps(
        payload, ensure_ascii=False).encode("utf-8")
    if (token is None and not api_key and
            path not in ("/api/auth/local-login", "/api/auth/login")):
        token = _local_token()
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json"},
        method=method or ("POST" if data is not None else "GET"))
    if token:
        req.add_header("Authorization", "Bearer " + token)
    if api_key:
        req.add_header("X-API-Key", api_key)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            body = r.read()
            st = r.status
    except urllib.error.HTTPError as e:
        body = e.read()
        st = e.code
    except Exception as e:
        return 0, str(e).encode(), {"ok": False, "error": str(e)}
    if raw:
        return st, body, None
    try:
        text = body.decode("utf-8", "replace")
        return st, text, json.loads(text)
    except Exception:
        return st, body.decode("utf-8", "replace"), {"ok": False,
                                                     "error": "非 JSON 响应"}


def post(path, payload=None, token=None, api_key=None, timeout=300):
    return request(path, payload, token=token, api_key=api_key,
                   method="POST", timeout=timeout)


def get(path, token=None, api_key=None, timeout=60):
    return request(path, None, token=token, api_key=api_key,
                   method="GET", timeout=timeout)


def ck(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def rows(cid, sql, token=None):
    st, raw, r = post("/api/query", {"connection_id": cid, "sql": sql},
                      token=token)
    if not r.get("ok"):
        return []
    return [[None if v == "\\N" else v for v in row]
            for row in r.get("rows") or []]


ROOT_MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root",
              "password": _vc("UVDB_MYSQL_ROOT_PASS"),
              "database": "mysql"}
ROOT = ROOT_MYSQL
conns = []
admin_tok = None
burners = []
workload_stop = threading.Event()
state = {}


def cleanup():
    workload_stop.set()
    for p in burners:
        try:
            p.terminate()
        except Exception:
            pass
    for p in burners:
        try:
            p.wait(timeout=2)
        except Exception:
            try:
                p.kill()
            except Exception:
                pass
    burners.clear()
    try:
        tok = admin_tok
        post("/api/security/config", {
            "auth_enabled": False, "privacy_mode": False,
            "active_template": "", "guard_enabled": False,
            "guard_block_drop_database": True,
            "guard_block_delete_without_where": True,
            "guard_block_update_without_where": True,
            "guard_block_truncate": True,
            "guard_block_system_settings": True}, token=tok)
        json.dumps({"ok": True})  # noqa
        for k in KEYS:
            post("/api/api-keys/delete", {"name": k})
        for u in USERS:
            post("/api/security/users/delete", {"username": u})
        post("/api/mask/templates/delete", {"name": TEMPLATE})
        root = state.get("root_conn")
        if root:
            for db in (SRC_DB, DST_DB, MASK_DB):
                post("/api/query", {"connection_id": root,
                                    "sql": f"DROP DATABASE IF EXISTS `{db}`"})
        for cid in conns:
            post("/api/disconnect", {"connection_id": cid})
    except Exception as e:
        print("  [WARN] cleanup:", e)


# ==================== 准备真实业务数据 ====================
print("=" * 70)
print("真实环境模拟验收：MySQL 业务库 + 智能同步 + 性能 + 脱敏 + 治理")
print("=" * 70)

print("\n[R0] 创建模拟生产库（索引/唯一键/JSON/中文 PII/跨表日志）")
st, raw, r = post("/api/connect", ROOT)
if not ck("R0 连接 MySQL root", r.get("ok") is True, str(r)[:160]):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)
root = r["connection_id"]
conns.append(root)
state["root_conn"] = root

# 幂等清理上次中断残留
post("/api/security/config", {"auth_enabled": False, "privacy_mode": False,
                              "active_template": "", "guard_enabled": False})
for k in KEYS:
    post("/api/api-keys/delete", {"name": k})
for u in USERS:
    post("/api/security/users/delete", {"username": u})
post("/api/mask/templates/delete", {"name": TEMPLATE})
for db in (SRC_DB, DST_DB, MASK_DB):
    rows(root, f"DROP DATABASE IF EXISTS `{db}`")
    rows(root, f"CREATE DATABASE `{db}` CHARACTER SET utf8mb4")

DDLS = [
    f"""CREATE TABLE `{SRC_DB}`.customers (
      id INT PRIMARY KEY,
      name VARCHAR(64) NOT NULL,
      phone VARCHAR(20) NOT NULL,
      email VARCHAR(128) NOT NULL,
      id_card VARCHAR(32) NOT NULL,
      plate VARCHAR(16),
      address VARCHAR(255),
      profile JSON,
      created_at DATETIME NOT NULL,
      UNIQUE KEY uk_customers_email (email),
      KEY idx_customers_phone (phone)
    ) ENGINE=InnoDB""",
    f"""CREATE TABLE `{SRC_DB}`.products (
      id INT PRIMARY KEY,
      sku VARCHAR(32) NOT NULL,
      title VARCHAR(128) NOT NULL,
      price DECIMAL(10,2) NOT NULL,
      UNIQUE KEY uk_products_sku (sku)
    ) ENGINE=InnoDB""",
    f"""CREATE TABLE `{SRC_DB}`.orders (
      id INT PRIMARY KEY,
      customer_id INT NOT NULL,
      product_id INT NOT NULL,
      qty INT NOT NULL,
      total DECIMAL(12,2) NOT NULL,
      status VARCHAR(16) NOT NULL,
      note VARCHAR(512),
      created_at DATETIME NOT NULL,
      KEY idx_orders_customer (customer_id),
      KEY idx_orders_created (created_at)
    ) ENGINE=InnoDB""",
    f"""CREATE TABLE `{SRC_DB}`.order_items (
      id INT PRIMARY KEY,
      order_id INT NOT NULL,
      product_id INT NOT NULL,
      qty INT NOT NULL,
      price DECIMAL(10,2) NOT NULL,
      KEY idx_items_order (order_id)
    ) ENGINE=InnoDB""",
    f"""CREATE TABLE `{SRC_DB}`.order_logs (
      id INT PRIMARY KEY,
      order_id INT NOT NULL,
      message VARCHAR(512),
      payload JSON,
      created_at DATETIME,
      KEY idx_logs_order (order_id)
    ) ENGINE=InnoDB""",
    f"""CREATE TABLE `{SRC_DB}`.app_session (
      id INT PRIMARY KEY,
      counter INT NOT NULL,
      note VARCHAR(128)
    ) ENGINE=InnoDB""",
]
ok_ddl = True
for ddl in DDLS:
    st, raw, rr = post("/api/query", {"connection_id": root, "sql": ddl})
    if not rr.get("ok"):
        ok_ddl = False
        print("  DDL error:", rr.get("error"))
ck("R0 建表（5 张业务表 + 1 张并发业务表，索引/唯一键/JSON）", ok_ddl)

NC = 1000       # customers
NP = 300        # products
NO = 3000       # orders
NI = 6000       # order_items
NL = 1000       # order_logs
TOTAL = NC + NP + NO + NI + NL + 1  # + app_session 初始 1 行

statuses = ["paid", "shipped", "done", "refund"]
first_names = ["张", "李", "王", "刘", "陈", "杨", "赵", "黄"]
given_names = ["伟", "芳", "娜", "敏", "静", "强", "磊", "洋"]
customers = []
for i in range(1, NC + 1):
    name = first_names[i % len(first_names)] + given_names[(i // 7) % len(given_names)]
    phone = f"138{i:08d}"
    email = f"user{i}@example.com"
    idc = f"33010219900101{i:04d}"
    plate = f"浙A{i % 100000:05d}"
    addr = f"浙江省杭州市西湖区文三路{i}号"
    prof = json.dumps({"phone": phone, "email": email,
                       "note": f"客户 {name}"}, ensure_ascii=False)
    ts = f"2025-{(i % 12) + 1:02d}-{(i % 28) + 1:02d} 10:{i % 60:02d}:00"
    customers.append((i, name, phone, email, idc, plate, addr, prof, ts))

products = [(i, f"SKU-{i:05d}", f"商品-{i}", f"{i % 500 + 1}.50")
            for i in range(1, NP + 1)]
orders = []
for i in range(1, NO + 1):
    c = customers[(i - 1) % NC]
    pid = (i - 1) % NP + 1
    qty = i % 5 + 1
    total = round(qty * ((pid % 500) + 1.5), 2)
    note = f"客户 {c[1]} 电话 {c[2]} 邮箱 {c[3]} 地址 {c[6]}"
    ts = f"2025-{(i % 12) + 1:02d}-{(i % 28) + 1:02d} 11:{i % 60:02d}:30"
    orders.append((i, c[0], pid, qty, f"{total:.2f}",
                   statuses[i % len(statuses)], note, ts))
items = []
for i in range(1, NI + 1):
    oid = (i - 1) % NO + 1
    pid = (i * 3) % NP + 1
    qty = i % 3 + 1
    items.append((i, oid, pid, qty, f"{(pid % 500) + 1}.50"))
logs = []
for i in range(1, NL + 1):
    c = customers[(i * 7 - 1) % NC]
    oid = (i - 1) % NO + 1
    ip = f"10.0.{i % 255}.{(i * 3) % 250 + 1}"
    msg = (f"用户 {c[1]} 登录 IP {ip} 电话 {c[2]} 邮箱 {c[3]} "
           f"车牌 {c[5]}")
    payload = json.dumps({"phone": c[2], "email": c[3], "ip": ip,
                          "plate": c[5], "result": "ok"},
                         ensure_ascii=False)
    ts = f"2025-{(i % 12) + 1:02d}-{(i % 28) + 1:02d} 12:{i % 60:02d}:00"
    logs.append((i, oid, msg, payload, ts))

TMP_FILES = []
try:
    def import_csv(table, header, data):
        path = f"/tmp/uvreal_{table}.csv"
        with open(path, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(header)
            w.writerows(data)
        TMP_FILES.append(path)
        st, raw, r = post("/api/import/csv", {
            "connection_id": root, "schema": SRC_DB, "table": table,
            "file": path, "batch_rows": 1000})
        return r

    checks = [
        ("customers", ["id", "name", "phone", "email", "id_card", "plate",
                       "address", "profile", "created_at"], customers),
        ("products", ["id", "sku", "title", "price"], products),
        ("orders", ["id", "customer_id", "product_id", "qty", "total",
                    "status", "note", "created_at"], orders),
        ("order_items", ["id", "order_id", "product_id", "qty", "price"], items),
        ("order_logs", ["id", "order_id", "message", "payload", "created_at"], logs),
    ]
    for tbl, hdr, data in checks:
        rr = import_csv(tbl, hdr, data)
        ck(f"R0 导入 {tbl} {len(data)} 行",
           rr.get("ok") is True and rr.get("rows") == len(data) and
           rr.get("skipped", 0) == 0,
           f"rows={rr.get('rows')} skipped={rr.get('skipped')} "
           f"err={str(rr.get('errors'))[:80]}")
    rows(root, f"INSERT INTO `{SRC_DB}`.app_session VALUES (1, 0, 'init')")

    st, raw, r = post("/api/connect", dict(ROOT, database=SRC_DB))
    c_src = r["connection_id"]
    conns.append(c_src)
    st, raw, r = post("/api/connect", dict(ROOT, database=DST_DB))
    c_dst = r["connection_id"]
    conns.append(c_dst)
    st, raw, r = post("/api/connect", dict(ROOT, database=SRC_DB))
    c_load = r["connection_id"]
    conns.append(c_load)

    def smart(**kw):
        payload = {"src_connection_id": c_src, "dst_connection_id": c_dst,
                   "src_schema": SRC_DB, "dst_schema": DST_DB}
        payload.update(kw)
        return post("/api/sync/smart", payload)

    # ==================== R2 智能同步 ====================
    print("\n[R2] 智能同步：dry-run → 结构+数据自动同步 → 二次比对 → 幂等 → 增量")
    st, raw, r = smart(apply=False)
    ck("R2.1 dry-run：识别结构变更与全量数据，目标库未改动",
       r.get("ok") is True and r.get("dry_run") is True and
       r.get("verify_skipped") is True and
       r.get("structure_changes", 0) >= 6 and
       r.get("inserts") == TOTAL and r.get("rows_written") == 0 and
       rows(root, f"SELECT COUNT(*) FROM information_schema.tables "
                  f"WHERE table_schema='{DST_DB}'") == [["0"]],
       f"changes={r.get('structure_changes')} inserts={r.get('inserts')} "
       f"t={r.get('elapsed_ms')}ms")

    t0 = time.perf_counter()
    st, raw, r = smart(apply=True, initial_batch_size=500,
                       max_batch_size=2000, min_batch_size=50,
                       initial_concurrency=3, max_concurrency=4,
                       min_concurrency=1, verify_after=True)
    t_sync = time.perf_counter() - t0
    ad = r.get("adaptive") or {}
    ck("R2.2 真实 MySQL 全量同步：结构+数据一次完成，二次比对 0 差异",
       r.get("ok") is True and r.get("applied") is True and
       r.get("structure_applied") is True and
       r.get("rows_written") == TOTAL and r.get("rows_failed") == 0 and
       r.get("verify_ok") is True and r.get("verify_mismatches") == 0 and
       r.get("verify_structure_changes") == 0 and
       r.get("verify_rows_compared") == TOTAL and
       r.get("tables_total") == 6 and r.get("tables_synced") == 6,
       f"written={r.get('rows_written')} verify={r.get('verify_ok')} "
       f"verify_rows={r.get('verify_rows_compared')} t={t_sync:.2f}s "
       f"server={r.get('elapsed_ms')}ms")
    ck("R2.3 自适应统计：本机指标采样有效、并发配置生效",
       ad.get("enabled") is True and ad.get("source_local") is True and
       ad.get("target_local") is True and ad.get("metrics_valid") is True and
       ad.get("last_cpu_percent", -1) >= 0 and
       ad.get("last_mem_available_mb", -1) > 0 and
       ad.get("last_io_util_percent", -1) >= 0 and
       ad.get("last_load1", -1) >= 0 and
       ad.get("initial_concurrency") == 3 and
       1 <= ad.get("final_concurrency", 0) <= 4 and
       ad.get("final_batch_size", 0) >= 50,
       f"cpu={ad.get('last_cpu_percent')} mem={ad.get('last_mem_available_mb')} "
       f"io={ad.get('last_io_util_percent')} conc={ad.get('initial_concurrency')}"
       f"->{ad.get('final_concurrency')} batch={ad.get('initial_batch_size')}"
       f"->{ad.get('final_batch_size')}")

    # 数据/结构一致性
    agg_ok = True
    agg_detail = []
    for tbl in ("customers", "products", "orders", "order_items", "order_logs"):
        q = f"SELECT COUNT(*) FROM `{tbl}`"
        a = rows(c_src, f"SELECT COUNT(*) FROM `{SRC_DB}`.{tbl}")
        b = rows(c_dst, f"SELECT COUNT(*) FROM `{DST_DB}`.{tbl}")
        if a != b or not a:
            agg_ok = False
        agg_detail.append(f"{tbl}={b}")
    s_orders = rows(c_src, f"SELECT COUNT(*), SUM(total) FROM `{SRC_DB}`.orders")
    d_orders = rows(c_dst, f"SELECT COUNT(*), SUM(total) FROM `{DST_DB}`.orders")
    s_cust = rows(c_src, f"SELECT name,phone,email,id_card,plate,address,"
                         f"CONVERT(profile, CHAR) FROM `{SRC_DB}`.customers WHERE id=321")
    d_cust = rows(c_dst, f"SELECT name,phone,email,id_card,plate,address,"
                         f"CONVERT(profile, CHAR) FROM `{DST_DB}`.customers WHERE id=321")
    idx_cnt = rows(c_dst, f"SELECT COUNT(*) FROM information_schema.statistics "
                          f"WHERE table_schema='{DST_DB}'")
    ck("R2.4 目标库数据与结构一致（计数/金额校验和/抽样行/索引）",
       agg_ok and s_orders == d_orders and s_cust == d_cust and
       int(idx_cnt[0][0]) >= 13,
       f"{','.join(agg_detail)} orders_sum={d_orders} idx={idx_cnt[0][0]}")

    st, raw, r = smart(apply=True, verify_after=True)
    ck("R2.5 幂等再次同步：0 写入、结构 0 差异、二次比对通过",
       r.get("ok") is True and r.get("structure_changes") == 0 and
       r.get("rows_written") == 0 and r.get("inserts") == 0 and
       r.get("updates") == 0 and r.get("deletes") == 0 and
       r.get("verify_ok") is True and r.get("verify_mismatches") == 0,
       f"t={r.get('elapsed_ms')}ms")

    # 增量：500 更新 / 100 新增 / 100 删除
    rows(c_src, f"UPDATE `{SRC_DB}`.customers SET address = CONCAT(address, '#B') WHERE id <= 500")
    rows(c_src, f"UPDATE `{SRC_DB}`.orders SET total = total + 1 WHERE id <= 500")
    rows(c_src, f"INSERT INTO `{SRC_DB}`.orders (id,customer_id,product_id,qty,total,status,note,created_at) VALUES "
                + ",".join(f"({NO + k},{(k % NC) + 1},{(k % NP) + 1},1,9.90,'paid','新增订单 {k}','2025-12-01 00:00:00')"
                           for k in range(1, 51)))
    rows(c_src, f"DELETE FROM `{SRC_DB}`.order_items WHERE id > {NI - 100}")
    st, raw, r = smart(apply=True, include_deletes=True, initial_batch_size=200,
                       max_batch_size=600, initial_concurrency=3)
    ck("R2.6 真实 MySQL 增量同步（500 更新/50 新增/100 删除）并二次比对 0 差异",
       r.get("ok") is True and r.get("updates") == 1000 and
       r.get("inserts") == 50 and r.get("deletes") == 100 and
       r.get("verify_ok") is True and r.get("verify_mismatches") == 0,
       f"i/u/d={r.get('inserts')}/{r.get('updates')}/{r.get('deletes')} "
       f"written={r.get('rows_written')} verify={r.get('verify_ok')} "
       f"t={r.get('elapsed_ms')}ms")

    # ==================== R3 自适应（负载/慢库/并发业务） ====================
    print("\n[R3] 自适应控制 + 并发业务负载")
    # R3.1 本地 CPU 高负载：真实 CPU 占用进程 + 阈值触发
    nproc = os.cpu_count() or 4
    nburn = max(4, min(nproc // 2, 12))
    for _ in range(nburn):
        burners.append(subprocess.Popen(
            [sys.executable, "-c", "while True: pass"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    time.sleep(0.6)
    rows(c_src, f"UPDATE `{SRC_DB}`.orders SET status = CONCAT(status, '#CPU') WHERE id <= {NO}")
    try:
        # 用 3000 行 orders 且批大小从 50 起步，保证有足够批次跨越自适应 CPU
        # 采样窗口（服务端按 >=50ms 的 /proc/stat 差值计算负载；表太小/同步
        # 太快时采样不到 CPU 指标）。
        st, raw, r = smart(apply=True, tables=["orders"], verify_after=True,
                           max_cpu_percent=5, min_free_mem_mb=0,
                           max_io_util_percent=1000, initial_batch_size=50,
                           max_batch_size=100, min_batch_size=20,
                           pause_ms=20, max_pause_ms_total=200,
                           latency_slow_factor=1000000.0,
                           slow_threshold_ms_per_row=0,
                           initial_concurrency=2, max_concurrency=2)
    finally:
        for p in burners:
            try:
                p.terminate()
            except Exception:
                pass
        for p in burners:
            try:
                p.wait(timeout=2)
            except Exception:
                pass
        burners.clear()
    ad = r.get("adaptive") or {}
    ck("R3.1 源/目标本机 CPU 高负载：触发暂停 + 降批大小，数据仍同步成功",
       r.get("ok") is True and r.get("rows_written") == NO and
       r.get("verify_ok") is True and ad.get("throttles", 0) >= 1 and
       ad.get("pauses", 0) >= 1 and ad.get("total_pause_ms", 0) > 0 and
       ad.get("total_pause_ms", 0) <= 200 and
       "cpu" in (ad.get("throttle_reason") or "") and
       ad.get("last_cpu_percent", -1) >= 0 and
       ad.get("final_batch_size", 999) < ad.get("initial_batch_size", 0),
       f"ok={r.get('ok')} written={r.get('rows_written')} "
       f"verify={r.get('verify_ok')} thr={r.get('verify_mismatches')} "
       f"throttles={ad.get('throttles')} pauses={ad.get('pauses')} "
       f"pause_ms={ad.get('total_pause_ms')} cpu={ad.get('last_cpu_percent')} "
       f"batch={ad.get('initial_batch_size')}->{ad.get('final_batch_size')} "
       f"reason={ad.get('throttle_reason')} t={r.get('elapsed_ms')}ms")

    # R3.2 目标库写入变慢（真实触发器注入 2ms/行延迟）
    st, raw, tr = post("/api/query", {
        "connection_id": c_dst,
        "sql": f"CREATE TRIGGER uvreal_slow_ins BEFORE INSERT ON `{DST_DB}`.order_logs "
               f"FOR EACH ROW SET @uvreal_sleep = SLEEP(0.002)"})
    trigger_ok = tr.get("ok") is True
    if trigger_ok:
        new_logs = []
        for k in range(1, 201):
            lid = NL + k
            c = customers[(lid * 7 - 1) % NC]
            ip = f"10.1.{k % 255}.{(k * 3) % 250 + 1}"
            msg = f"追加上报 用户 {c[1]} 登录 IP {ip} 电话 {c[2]} 邮箱 {c[3]} 车牌 {c[5]}"
            payload = json.dumps({"phone": c[2], "email": c[3], "ip": ip,
                                  "plate": c[5], "result": "ok"},
                                 ensure_ascii=False)
            new_logs.append((lid, (k % NO) + 1, msg, payload,
                             "2025-12-02 08:00:00"))
        vals = ",".join(
            "(" + ",".join("'" + str(x).replace("'", "''") + "'"
                           if not isinstance(x, int) else str(x)
                           for x in row) + ")" for row in new_logs)
        rows(c_src, f"INSERT INTO `{SRC_DB}`.order_logs "
                    f"(id,order_id,message,payload,created_at) VALUES {vals}")
        st, raw, r = smart(apply=True, tables=["order_logs"], verify_after=True,
                           source_local=False, target_local=False,
                           slow_threshold_ms_per_row=0.5,
                           initial_batch_size=100, max_batch_size=100,
                           min_batch_size=20, pause_ms=10,
                           max_pause_ms_total=100, adaptive=True)
        ad = r.get("adaptive") or {}
        ck("R3.2 远端慢目标库（2ms/行触发器）：按单行延迟阈值降批+暂停，数据一致",
           r.get("ok") is True and r.get("rows_written") == 200 and
           r.get("verify_ok") is True and ad.get("enabled") is True and
           ad.get("source_local") is False and ad.get("target_local") is False and
           ad.get("throttles", 0) >= 1 and ad.get("pauses", 0) >= 1 and
           ad.get("throttle_reason") == "latency" and
           ad.get("final_batch_size", 100) < 100 and
           ad.get("last_per_row_ms", 0) >= 0.5,
           f"throttles={ad.get('throttles')} pauses={ad.get('pauses')} "
           f"batch={ad.get('initial_batch_size')}->{ad.get('final_batch_size')} "
           f"per_row={ad.get('last_per_row_ms'):.3f}ms "
           f"reason={ad.get('throttle_reason')} t={r.get('elapsed_ms')}ms")
        rows(c_dst, f"DROP TRIGGER IF EXISTS `{DST_DB}`.uvreal_slow_ins")
    else:
        ck("R3.2 创建慢库模拟触发器", False, str(tr.get('error')))

    # R3.3 同步期间源库有并发业务查询/写入（独立业务表）
    rows(c_src, f"UPDATE `{SRC_DB}`.customers SET address = CONCAT(address, '#WL') WHERE id <= 800")
    wl_stats = {"count": 0, "errors": 0}

    def workload():
        while not workload_stop.is_set():
            st, raw, rr = post("/api/query", {
                "connection_id": c_load,
                "sql": f"UPDATE `{SRC_DB}`.app_session SET counter = counter + 1 WHERE id = 1",
                "timeout_ms": 5000}, timeout=10)
            if rr.get("ok"):
                wl_stats["count"] += 1
            else:
                wl_stats["errors"] += 1
            time.sleep(0.005)

    th = threading.Thread(target=workload)
    th.start()
    try:
        st, raw, r = smart(apply=True, tables=["customers"], verify_after=True,
                           initial_batch_size=100, max_batch_size=300,
                           initial_concurrency=3, max_concurrency=4)
    finally:
        workload_stop.set()
        th.join(timeout=5)
    ck("R3.3 同步期间并发业务写入：业务请求持续成功、同步二次比对 0 差异",
       r.get("ok") is True and r.get("rows_written") == 800 and
       r.get("verify_ok") is True and wl_stats["count"] >= 5 and
       wl_stats["errors"] == 0,
       f"workload_ok={wl_stats['count']} err={wl_stats['errors']} "
       f"written={r.get('rows_written')} t={r.get('elapsed_ms')}ms")

    # R4 真实库性能：对比基准
    print("\n[R4] 真实 MySQL 性能观测")
    t0 = time.perf_counter()
    for i in range(1, 21):
        rows(c_src, f"SELECT id,name,phone FROM `{SRC_DB}`.customers WHERE id = {i * 37}")
    t_pt = time.perf_counter() - t0
    t0 = time.perf_counter()
    ex_path = "/tmp/uvreal_export.csv"
    st, raw, r = post("/api/export", {
        "connection_id": c_src,
        "sql": f"SELECT id,customer_id,total,status,created_at FROM `{SRC_DB}`.orders ORDER BY id",
        "format": "csv", "bom": False, "output_path": ex_path})
    t_exp = time.perf_counter() - t0
    ex_lines = sum(1 for _ in open(ex_path, encoding="utf-8")) if os.path.exists(ex_path) else 0
    if os.path.exists(ex_path):
        os.unlink(ex_path)
    ck("R4.1 真实库点查询 20 次 < 1s、导出 3050 行订单 CSV 落盘正确",
       t_pt < 1.0 and st == 200 and r.get("ok") is True and
       r.get("rows") == NO + 50 and ex_lines == NO + 51,
       f"query20={t_pt * 1000:.1f}ms export={t_exp * 1000:.1f}ms "
       f"rows={r.get('rows')} lines={ex_lines}")

    # ==================== R5 整库脱敏（真实 MySQL） ====================
    print("\n[R5] 整库脱敏：真实 PII 表 / JSON / 跨表一致")
    # 先复制一份未脱敏数据到独立库（用同步服务复制）
    st, raw, r = post("/api/connect", dict(ROOT, database=MASK_DB))
    c_mask_conn = r["connection_id"]
    conns.append(c_mask_conn)
    st, raw, r = post("/api/sync/smart", {
        "src_connection_id": c_src,
        "dst_connection_id": c_mask_conn,
        "src_schema": SRC_DB, "dst_schema": MASK_DB,
        "apply": True, "continue_on_error": True,
        "initial_batch_size": 500, "max_batch_size": 2000})
    ck("R5.1 复制生产数据到脱敏测试库", r.get("ok") is True,
       f"written={r.get('rows_written')} t={r.get('elapsed_ms')}ms")

    orig_cust = rows(c_mask_conn,
                     f"SELECT name,phone,email,id_card,plate,address,"
                     f"CONVERT(profile, CHAR),created_at FROM `{MASK_DB}`.customers WHERE id=7")[0]
    orig_ord_note = rows(c_mask_conn,
                         f"SELECT note, total FROM `{MASK_DB}`.orders WHERE id=7")[0]
    orig_log = rows(c_mask_conn,
                    f"SELECT message, CONVERT(payload, CHAR) FROM `{MASK_DB}`.order_logs WHERE id=1")[0]
    orig_price = rows(c_mask_conn, f"SELECT price FROM `{MASK_DB}`.products WHERE id=7")[0][0]

    st, raw, r = post("/api/mask/database", {
        "connection_id": c_mask_conn, "schema": MASK_DB,
        "salt": "uvreal-env-salt-2026", "dry_run": True})
    tdata = {t.get("table"): t for t in (r.get("tables") or [])}
    sample_n = sum(len(t.get("sample") or []) for t in tdata.values())
    ck("R5.2 整库脱敏 dry-run：识别敏感列并给样本，不改库",
       r.get("ok") is True and r.get("dry_run") is True and
       r.get("tables_masked", 0) >= 4 and r.get("rows_scanned", 0) > 0 and
       r.get("rows_updated", 0) == 0 and sample_n > 0 and
       rows(c_mask_conn, f"SELECT phone FROM `{MASK_DB}`.customers WHERE id=7")[0][0] == orig_cust[1],
       f"sample={sample_n} tables_masked={r.get('tables_masked')} "
       f"rows_scanned={r.get('rows_scanned')} "
       f"masked={sorted(k for k,v in tdata.items() if v.get('columns'))}")

    t0 = time.perf_counter()
    st, raw, r = post("/api/mask/database", {
        "connection_id": c_mask_conn, "schema": MASK_DB,
        "salt": "uvreal-env-salt-2026", "dry_run": False})
    t_mask = time.perf_counter() - t0
    terrs = []
    for t in (r.get("tables") or []):
        terrs.extend(t.get("errors") or [])
        if t.get("ok") is False:
            terrs.append(f"{t.get('table')}: {t.get('error')}")
    ck("R5.3 整库脱敏应用成功且无错误",
       r.get("ok") is True and r.get("dry_run") is False and
       len(terrs) == 0 and r.get("rows_updated", 0) > 0 and
       r.get("tables_masked", 0) >= 4,
       f"updated={r.get('rows_updated')} masked_tables={r.get('tables_masked')} "
       f"t={t_mask:.2f}s errors={terrs[:1]}")

    new_cust = rows(c_mask_conn,
                    f"SELECT name,phone,email,id_card,plate,address,"
                    f"CONVERT(profile, CHAR),created_at FROM `{MASK_DB}`.customers WHERE id=7")[0]
    new_ord_note = rows(c_mask_conn,
                        f"SELECT note, total FROM `{MASK_DB}`.orders WHERE id=7")[0]
    new_log = rows(c_mask_conn,
                   f"SELECT message, CONVERT(payload, CHAR) FROM `{MASK_DB}`.order_logs WHERE id=1")[0]
    new_price = rows(c_mask_conn, f"SELECT price FROM `{MASK_DB}`.products WHERE id=7")[0][0]
    try:
        prof = json.loads(new_cust[6])
        log_payload = json.loads(new_log[1])
    except Exception:
        prof, log_payload = {}, {}
    ck("R5.4 PII 字段全部变化且格式保持（姓名/手机 11 位/邮箱/证件 18 位/车牌/地址）",
       new_cust[0] != orig_cust[0] and new_cust[1] != orig_cust[1] and
       len(new_cust[1]) == 11 and new_cust[1].isdigit() and
       new_cust[2] != orig_cust[2] and "@" in new_cust[2] and
       new_cust[3] != orig_cust[3] and len(new_cust[3]) == 18 and
       new_cust[4] != orig_cust[4] and len(new_cust[4]) == 7 and
       new_cust[5] != orig_cust[5] and new_cust[5],
       f"phone {orig_cust[1]}->{new_cust[1]} email->{new_cust[2]} "
       f"idcard={new_cust[3]} plate={new_cust[4]}")
    ck("R5.5 非敏感列与时间列保持不变（created_at / total / price）",
       new_cust[7] == orig_cust[7] and
       new_ord_note[1] == orig_ord_note[1] and new_price == orig_price,
       f"created={new_cust[7]} total={new_ord_note[1]} price={new_price}")
    ck("R5.6 JSON profile 内嵌 PII 同步脱敏且与列值一致、仍可解析",
       prof.get("phone") == new_cust[1] and prof.get("email") == new_cust[2] and
       prof.get("phone") != orig_cust[1],
       f"profile={prof}")
    # order_logs id=1 对应 customers id=(1*7-1)%1000+1=7
    ck("R5.7 跨表日志文本/JSON 同原值得到同假名（customers ↔ order_logs）",
       new_cust[1] in new_log[0] and new_cust[2] in new_log[0] and
       new_cust[4] in new_log[0] and
       log_payload.get("phone") == new_cust[1] and
       log_payload.get("email") == new_cust[2] and
       log_payload.get("plate") == new_cust[4] and
       orig_cust[1] not in new_log[0],
       f"log={new_log[0][:120]}")
    ck("R5.8 订单备注文本同原值假名一致（customers ↔ orders.note）",
       new_cust[1] in new_ord_note[0] and new_cust[2] in new_ord_note[0] and
       orig_cust[1] not in new_ord_note[0] and
       orig_cust[3] not in new_ord_note[0],
       f"note={new_ord_note[0][:120]}")

    # ==================== R6 隐私模式 / RBAC / MCP / 审批 / 审计 / 拦截 ====================
    print("\n[R6] 治理能力：RBAC 强制脱敏 / MCP / 审批 / 审计 / 危险拦截")
    # 用真实库生成模板并启用隐私模式
    st, raw, r = post("/api/mask/templates/scan", {
        "connection_id": c_src, "schema": SRC_DB,
        "tables": ["customers", "orders", "order_logs"],
        "name": TEMPLATE, "save": True})
    ck("R6.1 扫描真实库 PII 生成模板", r.get("ok") is True,
       f"matched={r.get('columns_matched')}")
    st, raw, r = post("/api/mask/templates/activate", {"name": TEMPLATE})
    ck("R6.2 激活脱敏模板", r.get("ok") is True and
       r.get("active_template") == TEMPLATE, str(r)[:120])
    st, raw, r = post("/api/privacy", {"enabled": True})
    ck("R6.3 开启全局隐私模式", r.get("ok") is True and r.get("enabled") is True)
    priv_row = rows(c_src, f"SELECT name,phone,email FROM `{SRC_DB}`.customers WHERE id=7")[0]
    ck("R6.4 隐私模式下即使本地管理员查询也实时脱敏",
       priv_row[0] != orig_cust[0] and priv_row[1] != orig_cust[1] and
       priv_row[2] != orig_cust[2], f"row={priv_row}")
    post("/api/privacy", {"enabled": False})

    # 创建 RBAC 用户与 API Key（auth 关闭时用本地管理员）
    st, raw, r = post("/api/security/users", {"username": "uvreal_admin", "role": "admin"})
    t_admin = r.get("token")
    st, raw, r = post("/api/security/users", {"username": "uvreal_real", "role": "real"})
    t_real = r.get("token")
    st, raw, r = post("/api/security/users", {"username": "uvreal_masked", "role": "masked"})
    t_masked = r.get("token")
    admin_tok = t_admin
    st, raw, r = post("/api/security/config", {"auth_enabled": True}, token=t_admin)
    ck("R6.5 启用认证并创建 admin/real/masked 三个用户",
       bool(t_admin and t_real and t_masked) and r.get("ok") is True,
       str(r)[:120])
    st, raw, r = post("/api/query", {"connection_id": c_src,
                                     "sql": f"SELECT COUNT(*) FROM `{SRC_DB}`.customers"},
                      token="")
    ck("R6.6 开启认证后无令牌查询 → 401", st == 401, f"status={st}")
    real_val = rows(c_src, f"SELECT phone FROM `{SRC_DB}`.customers WHERE id=7",
                    token=t_real)[0][0]
    masked_val = rows(c_src, f"SELECT phone FROM `{SRC_DB}`.customers WHERE id=7",
                      token=t_masked)[0][0]
    ck("R6.7 real 用户看真实手机号；masked 用户强制脱敏只读",
       real_val == orig_cust[1] and masked_val != orig_cust[1] and
       len(masked_val) == 11,
       f"real={real_val} masked={masked_val}")
    st, raw, r = post("/api/query", {
        "connection_id": c_src,
        "sql": f"UPDATE `{SRC_DB}`.customers SET name='hack' WHERE id=7"},
        token=t_masked)
    ck("R6.8 masked 用户写操作 → 403 只读拒绝",
       st == 403 and r.get("code") in ("read_only", "forbidden"),
       f"status={st} code={r.get('code')}")

    st, raw, r = post("/api/api-keys", {
        "name": KEYS[0], "permissions": ["data:real", "approval:request"],
        "allowed_connections": [c_src]}, token=t_admin)
    key_real = r.get("key")
    st, raw, r = post("/api/api-keys", {
        "name": KEYS[1], "permissions": [], "allowed_connections": [c_src]},
        token=t_admin)
    key_masked = r.get("key")
    ck("R6.9 创建真实/脱敏两个 API Key", bool(key_real and key_masked))

    def mcp(key, method, params=None, req_id=1):
        payload = {"jsonrpc": "2.0", "method": method, "id": req_id}
        if params is not None:
            payload["params"] = params
        return post("/mcp", payload, api_key=key)

    def tool(key, name, args, rid):
        st, raw, b = mcp(key, "tools/call", {"name": name, "arguments": args}, rid)
        parsed = None
        try:
            parsed = json.loads((b.get("result", {}).get("content") or [{}])[0]
                                .get("text", ""))
        except Exception:
            pass
        return parsed or {}

    st, raw, b = mcp(key_real, "tools/list", {}, 2)
    tools = [t.get("name") for t in (b.get("result") or {}).get("tools", [])]
    ck("R6.10 MCP tools/list 暴露 uvcat_query 等工具",
       st == 200 and "uvcat_query" in tools and "uvcat_request_approval" in tools)
    q1 = tool(key_real, "uvcat_query", {
        "connection_id": c_src,
        "sql": f"SELECT phone FROM `{SRC_DB}`.customers WHERE id=7"}, 3)
    q2 = tool(key_masked, "uvcat_query", {
        "connection_id": c_src,
        "sql": f"SELECT phone FROM `{SRC_DB}`.customers WHERE id=7"}, 4)
    ck("R6.11 MCP 查询：真实 Key 返回真实值、脱敏 Key 返回脱敏值",
       q1.get("ok") is True and q1.get("rows") == [[orig_cust[1]]] and
       q2.get("ok") is True and q2.get("masked") is True and
       q2.get("rows")[0][0] != orig_cust[1],
       f"real={q1.get('rows')} masked={q2.get('rows')}")
    ap = tool(key_real, "uvcat_request_approval", {
        "connection_id": c_src,
        "sql": f"UPDATE `{SRC_DB}`.app_session SET counter = counter + 10 WHERE id = 1",
        "reason": "真实环境模拟：审批更新会话计数"}, 5)
    ap_id = ap.get("id")
    ck("R6.12 MCP 提交审批申请（pending）",
       ap.get("ok") is True and ap.get("status") == "pending" and ap_id,
       str(ap)[:120])
    st, raw, r = post("/api/approvals/approve",
                      {"id": ap_id, "execute": True, "note": "模拟管理员批准"},
                      token=t_admin)
    ck("R6.13 管理员批准并执行审批 SQL", r.get("ok") is True and
       r.get("executed") is True)
    # 危险命令拦截
    st, raw, r = post("/api/security/config", {"guard_enabled": True}, token=t_admin)
    st, raw, r = post("/api/query", {
        "connection_id": c_src,
        "sql": f"DELETE FROM `{SRC_DB}`.customers"}, token=t_admin)
    ck("R6.14 无 WHERE 的 DELETE 被危险命令拦截（403 dangerous_sql）",
       st == 403 and r.get("code") == "dangerous_sql" and
       r.get("rule") == "delete_without_where" or
       "delete_without_where" in str(r), f"status={st} resp={str(r)[:120]}")
    post("/api/security/config", {"guard_enabled": False}, token=t_admin)
    # 审计与回放
    st, raw, r = get("/api/audit?limit=100", token=t_admin)
    entries = r.get("entries") or []
    actions = {e.get("action") for e in entries}
    ck("R6.15 审计记录包含查询/MCP/拦截/审批动作",
       r.get("ok") is True and
       {"mcp_query", "approval_request", "approval_approve",
        "guard_blocked"}.issubset(actions),
       f"actions={sorted(actions)}")
    st, raw, r = get("/api/audit?action=query&limit=100", token=t_admin)
    qes = [e for e in (r.get("entries") or [])
           if "customers" in e.get("sql", "") and "SELECT" in e.get("sql", "")]
    qid = qes[0]["id"] if qes else 0
    st, raw, r = post("/api/audit/replay",
                      {"id": qid, "connection_id": c_src}, token=t_admin)
    ck("R6.16 审计历史回放成功", r.get("ok") is True and
       r.get("executed") is True and (r.get("result") or {}).get("rows") is not None,
       str(r)[:120])

finally:
    cleanup()

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 70)
sys.exit(1 if FAIL else 0)
