#!/usr/bin/env python3
"""连接配置导入导出验收（/api/connections/export、/api/connections/import）

判据：
  1. 导出默认**不含口令**：响应体里没有任何 `password` 键，只有 `has_password`；
     结构带 `format:"uvcat-connections"` 与 `version`。
  2. `include_passwords=true` 才带口令；POST 写盘时文件 0600，内容可再导入。
  3. 导入 merge / skip / replace 三种模式的 added/overwritten/skipped 计数正确。
  4. 导入是**整批原子**的：文件里有一条非法记录（缺 name / kind 不认识）时
     整个请求 400，本地配置一条都不变。
  5. `data` 传对象或字符串、`path` 传文件路径都能导入。
  6. 导入口令的连接能直接 `/api/connections/open` 连上并查询；没导入口令的
     连接 open 会失败（不会静默用错口令）。
  7. 导入后落盘：重启服务仍在。

只依赖标准库；会重启本机 uvcat（与 verify_connections.py 同一套启动方式）。
测试连接名统一用 `ioc-` 前缀，跑完清掉，不污染别的套件。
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
STORE = DATA_DIR / "connections.json"
EXPORT_FILE = "/tmp/uvcat-conn-export.json"
GOOD_PASSWORD = _vc("UVCAT_MYSQL_PASSWORD")

A = "ioc-mysql"
B = "ioc-nopw"
C = "ioc-pg"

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


def start_server(wait=10):
    if managed_active():
        return bool(start_managed_server([], wait=wait)) and health_ok(wait)
    subprocess.run(["pkill", "-x", "uvcat"], check=False)
    time.sleep(0.8)
    subprocess.Popen(
        [str(BUILD / "uvcat"), "--data-dir", str(DATA_DIR)], cwd=str(BUILD),
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, env=_server_env())
    end = time.time() + wait
    while time.time() < end:
        try:
            _, _, b = get("/api/health")
            if b.get("ok") is True:
                return True
        except Exception:
            pass
        time.sleep(0.2)
    return False


def health_ok(timeout=4):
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


def all_names():
    _, _, b = get("/api/connections")
    return [c.get("name") for c in (b.get("connections") or [])]


def entry(name):
    _, _, b = get("/api/connections")
    for c in (b.get("connections") or []):
        if c.get("name") == name:
            return c
    return None


def cleanup_all_test_conns():
    for n in all_names():
        if n.startswith("ioc-"):
            post("/api/connections/delete", {"name": n})


def collect_keys(node, out):
    if isinstance(node, dict):
        for k, v in node.items():
            out.add(k)
            collect_keys(v, out)
    elif isinstance(node, list):
        for v in node:
            collect_keys(v, out)
    return out


print("=" * 66)
print("连接配置导入导出验收")
print("=" * 66)

if not health_ok(4):
    print("服务未在运行，先启动")
    if not start_server(10):
        print("无法启动 uvcat，放弃")
        print("PASS 0  FAIL 1")
        sys.exit(1)

cleanup_all_test_conns()

# ---------- E1 准备三条连接 ----------
print("\n[E1] 准备连接（一条存口令、一条不存、一条 PG）")
status, raw, body = post("/api/connections", {
    "name": A, "group": "导出组", "color": "#336699", "kind": "mysql",
    "host": "127.0.0.1", "port": 3306, "user": "dev",
    "password": GOOD_PASSWORD, "database": "uvcat_test",
    "save_password": True})
check("E1 建 A（存口令）", status == 200 and body.get("ok") is True, raw[:160])
status, raw, body = post("/api/connections", {
    "name": B, "group": "导出组", "kind": "mysql", "host": "127.0.0.1",
    "port": 3306, "user": "dev", "database": "uvcat_test"})
check("E1 建 B（不存口令）", status == 200 and body.get("ok") is True, raw[:160])
check("E1 B 的 has_password=false",
      (entry(B) or {}).get("has_password") is False, str(entry(B)))
status, raw, body = post("/api/connections", {
    "name": C, "kind": "postgres", "host": "127.0.0.1", "port": 5432,
    "user": "dev", "database": "uvcat_test"})
check("E1 建 C（PG）", status == 200 and body.get("ok") is True, raw[:160])

# ---------- E2 默认导出不含口令 ----------
print("\n[E2] 默认导出")
status, raw, body = get("/api/connections/export")
check("E2 GET 导出 200 且是 JSON 对象", status == 200 and isinstance(body, dict),
      raw[:120])
check("E2 format=uvcat-connections",
      body.get("format") == "uvcat-connections", str(body.get("format")))
check("E2 version=1", body.get("version") == 1, str(body.get("version")))
exported = {c.get("name"): c for c in (body.get("connections") or [])}
check("E2 三条都在", all(n in exported for n in (A, B, C)), str(list(exported)))
keys = collect_keys(body, set())
check("E2 默认导出**不含任何 password 键**", "password" not in keys,
      str(sorted(k for k in keys if "pass" in k)))
check("E2 A 的 has_password=true",
      (exported.get(A) or {}).get("has_password") is True, str(exported.get(A)))
check("E2 B 的 has_password=false",
      (exported.get(B) or {}).get("has_password") is False, str(exported.get(B)))
check("E2 分组与类型被带出",
      (exported.get(A) or {}).get("group") == "导出组" and
      (exported.get(C) or {}).get("kind") == "postgres", str(exported.get(C)))

# ---------- E3 include_passwords ----------
print("\n[E3] include_passwords=true")
status, raw, body = get("/api/connections/export?include_passwords=true")
exported_pw = {c.get("name"): c for c in (body.get("connections") or [])}
check("E3 A 带出口令",
      (exported_pw.get(A) or {}).get("password") == GOOD_PASSWORD,
      str((exported_pw.get(A) or {}).get("password")))
check("E3 B 仍然没有口令",
      "password" not in (exported_pw.get(B) or {}), str(exported_pw.get(B)))

# ---------- E4 POST 写盘 ----------
print("\n[E4] POST 导出到文件")
if os.path.exists(EXPORT_FILE):
    os.unlink(EXPORT_FILE)
status, raw, body = post("/api/connections/export", {
    "output_path": EXPORT_FILE, "include_passwords": True})
check("E4 写盘返回 ok", status == 200 and body.get("ok") is True, raw[:160])
check("E4 响应带 output_path 与 bytes",
      body.get("output_path") == EXPORT_FILE and body.get("bytes", 0) > 0,
      str(body))
check("E4 文件存在", os.path.exists(EXPORT_FILE))
mode = oct(os.stat(EXPORT_FILE).st_mode & 0o777) if os.path.exists(EXPORT_FILE) \
    else "n/a"
check("E4 文件权限 600", mode == "0o600", mode)
try:
    filedoc = json.load(open(EXPORT_FILE))
except Exception as e:
    filedoc = {}
    print(f"  读取失败: {e}")
check("E4 文件内容可解析且含三条",
      len(filedoc.get("connections") or []) >= 3, str(len(filedoc.get("connections") or [])))
check("E4 文件里 A 带口令",
      any(c.get("name") == A and c.get("password") == GOOD_PASSWORD
          for c in filedoc.get("connections") or []))

# 不带 include_passwords 写盘时不写口令
if os.path.exists(EXPORT_FILE):
    os.unlink(EXPORT_FILE)
post("/api/connections/export", {"output_path": EXPORT_FILE})
pw_in_file = (GOOD_PASSWORD in Path(EXPORT_FILE).read_text()
              if os.path.exists(EXPORT_FILE) else True)
check("E4 默认写盘的文件里没有明文口令", not pw_in_file)

# ---------- E5 清空后 merge 导入（data 传对象） ----------
print("\n[E5] merge 导入（data 对象）")
# 先取一份不带口令的导出（此时本地确实有 A/B/C），再清空后导入。
_, raw, body = get("/api/connections/export")
plain_export = body
check("E5 导出里确实有三条",
      len(plain_export.get("connections") or []) == 3,
      str([c.get("name") for c in plain_export.get("connections") or []]))
cleanup_all_test_conns()
check("E5 清空后没有 ioc- 连接",
      not [n for n in all_names() if n.startswith("ioc-")], str(all_names()))
status, raw, body = post("/api/connections/import", {
    "data": plain_export, "mode": "merge"})
check("E5 merge 导入 ok", status == 200 and body.get("ok") is True, raw[:200])
check("E5 added=3", body.get("added") == 3, str(body))
check("E5 overwritten=0 / skipped=0",
      body.get("overwritten") == 0 and body.get("skipped") == 0, str(body))
check("E5 三条都进了本地列表",
      all(entry(n) for n in (A, B, C)), str(all_names()))
# 导出文件里 `has_password` 只是**源侧**提示位；没带 password 字段时导入后
# 本地没有口令，has_password 必须是 false —— 不能拿提示位冒充「已存口令」。
check("E5 导入无口令的导出后 A 的 has_password=false",
      (entry(A) or {}).get("has_password") is False, str(entry(A)))
check("E5 B 的 has_password 为 false",
      (entry(B) or {}).get("has_password") is False, str(entry(B)))

# ---------- E6 skip 模式 ----------
print("\n[E6] skip 模式不覆盖本地")
# 先改本地 A 的分组，skip 导入后应保持
post("/api/connections/update", {
    "name": A, "group": "本地改过", "kind": "mysql", "host": "127.0.0.1",
    "port": 3306, "user": "dev", "database": "uvcat_test"})
status, raw, body = post("/api/connections/import", {
    "data": plain_export, "mode": "skip"})
check("E6 skip 导入 ok", status == 200 and body.get("ok") is True, raw[:200])
check("E6 skipped=3", body.get("skipped") == 3, str(body))
check("E6 本地 A 的分组没被覆盖",
      (entry(A) or {}).get("group") == "本地改过", str(entry(A)))

# ---------- E7 replace 模式 ----------
print("\n[E7] replace 模式清空后导入")
# 先造一个导出里没有的连接
post("/api/connections", {"name": "ioc-local-only", "kind": "mysql",
                          "host": "10.0.0.9", "user": "x"})
check("E7 本地多了一条不在导出里的连接", entry("ioc-local-only") is not None)
status, raw, body = post("/api/connections/import", {
    "data": plain_export, "mode": "replace"})
check("E7 replace 导入 ok", status == 200 and body.get("ok") is True, raw[:200])
check("E7 replace 后新导入的都记为 added",
      body.get("added") == 3 and body.get("overwritten") == 0, str(body))
check("E7 导出里没有的本地连接被清掉", entry("ioc-local-only") is None,
      str(all_names()))
check("E7 导出里的三条都在", all(entry(n) for n in (A, B, C)), str(all_names()))

# ---------- E8 原子性：一条坏记录 → 整体失败 ----------
print("\n[E8] 整批原子（坏记录不落半份）")
before_names = sorted(all_names())
bad = json.loads(json.dumps(plain_export))
bad["connections"] = list(bad["connections"]) + [
    {"host": "127.0.0.1", "kind": "mysql"}]  # 缺 name
status, raw, body = post("/api/connections/import", {"data": bad, "mode": "merge"})
check("E8 缺 name → 400", status == 400 and body.get("ok") is False, raw[:200])
check("E8 错误信息指出第几条", "条" in (body.get("error") or ""), raw[:160])
check("E8 本地配置一条都没变", sorted(all_names()) == before_names,
      f"{before_names} vs {sorted(all_names())}")

bad2 = json.loads(json.dumps(plain_export))
bad2["connections"][0]["kind"] = "cassandra"
status, raw, body = post("/api/connections/import", {"data": bad2, "mode": "merge"})
check("E8 未知 kind → 400", status == 400 and body.get("ok") is False, raw[:200])
check("E8 未知 kind 不改本地配置", sorted(all_names()) == before_names,
      f"{before_names} vs {sorted(all_names())}")

status, raw, body = post("/api/connections/import", {"data": {"oops": 1}})
check("E8 缺 connections 数组 → 400", status == 400, raw[:160])
status, raw, body = post("/api/connections/import", {"mode": "merge"})
check("E8 缺 data/path → 400 且提示", status == 400 and
      "data" in (body.get("error") or ""), raw[:160])
status, raw, body = post("/api/connections/import",
                         {"data": plain_export, "mode": "nonsense"})
check("E8 非法 mode → 400", status == 400, raw[:160])

# ---------- E9 从 path 导入 + 带口令能直接连 ----------
print("\n[E9] path 导入 + 导入口令的连接能直接打开")
# 重新造出 A（存口令），再写一份带口令的导出 —— 顺序不能反：先清理再导出
# 只会得到空文件（这正是第一次跑时踩到的坑）。
cleanup_all_test_conns()
post("/api/connections", {
    "name": A, "group": "导出组", "kind": "mysql", "host": "127.0.0.1",
    "port": 3306, "user": "dev", "password": GOOD_PASSWORD,
    "database": "uvcat_test", "save_password": True})
post("/api/connections", {
    "name": B, "group": "导出组", "kind": "mysql", "host": "127.0.0.1",
    "port": 3306, "user": "dev", "database": "uvcat_test"})
post("/api/connections", {
    "name": C, "kind": "postgres", "host": "127.0.0.1", "port": 5432,
    "user": "dev", "database": "uvcat_test"})
status, raw, body = post("/api/connections/export", {
    "output_path": EXPORT_FILE, "include_passwords": True})
check("E9 重新写出带口令的导出文件（3 条）",
      body.get("ok") is True and body.get("connections") == 3, raw[:160])
cleanup_all_test_conns()
check("E9 清理后本地为空", not all_names(), str(all_names()))
status, raw, body = post("/api/connections/import", {
    "path": EXPORT_FILE, "mode": "merge"})
check("E9 path 导入 ok", status == 200 and body.get("ok") is True, raw[:200])
check("E9 passwords_imported ≥ 1", body.get("passwords_imported", 0) >= 1,
      str(body))
status, raw, body = post("/api/connections/open", {"name": A})
check("E9 导入口令的连接 open 成功",
      status == 200 and body.get("ok") is True and body.get("connection_id"),
      raw[:200])
cid = body.get("connection_id")
if cid:
    status, raw, qb = post("/api/query", {"connection_id": cid,
                                          "sql": "SELECT 1"})
    check("E9 导入的连接能查询", qb.get("ok") is True and qb.get("rows") == [["1"]],
          raw[:160])
    post("/api/disconnect", {"connection_id": cid})

# B 没有口令 → open 应该失败（而不是拿空口令去连成功）
status, raw, body = post("/api/connections/open", {"name": B})
check("E9 未导入口令的 B open 失败", body.get("ok") is False, raw[:200])

# ---------- E10 重启后仍在 ----------
print("\n[E10] 导入结果落盘")
check("E10 重启成功", start_server(10))
check("E10 重启后三条仍在", all(entry(n) for n in (A, B, C)), str(all_names()))
check("E10 重启后 A 仍存有口令",
      (entry(A) or {}).get("has_password") is True, str(entry(A)))

# ---------- 清理 ----------
cleanup_all_test_conns()
try:
    os.unlink(EXPORT_FILE)
except OSError:
    pass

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
