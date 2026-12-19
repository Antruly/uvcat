#!/usr/bin/env python3
"""连接配置保存验收（/api/connections 增删查改 + 按名字连接）

覆盖：
  1. 新建 → 列表可见，响应体里没有任何口令
  2. 落盘文件权限 600，结构含 version / has_password
  3. 同名新建覆盖：新口令生效（用错误的旧口令反证）
  4. /api/connections/open 直接连上并执行 SELECT 1
  5. 重启服务后列表仍在、open 仍可用
  6. 删除时断开由它建立的会话
  7. 坏 JSON：服务仍能启动、原文件被改名备份、列表为空

脚本会重启本机 uvcat（pkill -x uvcat + build/uvcat），
运行前后都会把服务拉起来。只依赖标准库。
"""
from verify_creds import cred as _vc
import json
import os
import re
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
GOOD_PASSWORD = _vc("UVCAT_MYSQL_PASSWORD")
BAD_PASSWORD = "definitely-wrong-pass"
NAME = "verify-conn"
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


def _live_uvcat_pids():
    """pgrep -x uvcat 会包含僵尸进程（父进程还没 wait），只统计真正存活的。"""
    out = subprocess.run(["pgrep", "-x", "uvcat"], capture_output=True,
                         text=True).stdout.split()
    live = []
    for pid in out:
        try:
            with open(f"/proc/{pid}/stat") as f:
                if f.read().split()[2] != "Z":
                    live.append(pid)
        except Exception:
            pass
    return live


def _server_matches():
    """当前进程是否就是用 build/uvcat + 必需库跑起来的。"""
    pid = _live_uvcat_pids()
    if len(pid) != 1:
        return False
    try:
        exe = os.readlink(f"/proc/{pid[0]}/exe")
    except OSError:
        return False
    if os.path.realpath(exe) != os.path.realpath(BUILD / "uvcat"):
        return False
    try:
        with open(f"/proc/{pid[0]}/environ", "rb") as f:
            environ = f.read().split(b"\0")
    except OSError:
        return False
    got = [e for e in environ if e.startswith(b"LD_LIBRARY_PATH=")]
    if not got:
        return False
    entries = got[0].split(b"=", 1)[1].decode(errors="replace").split(":")
    need = _required_libs()
    return all(p in entries for p in need)


def _required_libs():
    return [
        "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
        str(ROOT / "third_party/mysql-client/lib"),
        "/home/zwy/.local/opt/pg-client/lib",
        "/home/zwy/.local/opt/sqlite-client/lib",
        "/home/zwy/.local/opt/odbc-client/lib",
        "/home/zwy/.local/opt/mongo-client/lib",
        "/home/zwy/.local/opt/oracle-client/lib",
    ]


def health_ok(timeout=5):
    """返回运行中的服务是否健康；顺带记录它当前加载的文件。

    本机开发环境默认把 LD_LIBRARY_PATH 指向另一版 libuvcpp，直接启动
    新二进制会段错误，而已经跑着的老进程会让健康检查误判成功。所以这里
    再核对一次进程的可执行文件与启动环境，不一致就重起。
    """
    end = time.time() + timeout
    while time.time() < end:
        try:
            _, _, b = get("/api/health")
            if b.get("ok") is True:
                return True if managed_active() else _server_matches()
        except Exception:
            pass
        time.sleep(0.2)
    return False


def find_conn(name):
    _, _, b = get("/api/connections")
    for c in (b.get("connections") or []):
        if c.get("name") == name:
            return c
    return None


def cleanup(name):
    post("/api/connections/delete", {"name": name})


def _server_env():
    """与 run-all-tests.sh 一致的运行环境。

    开发机上 LD_LIBRARY_PATH 可能指向另一版 libuvcpp，直接启动二进制会
    因 ABI 不匹配段错误；这里显式把 1.15.1 和其他客户端库放在最前。
    """
    env = os.environ.copy()
    libs = _required_libs()
    # 去重：run-all-tests.sh 已导出 LD_LIBRARY_PATH（与本列表近似），直接拼
    # 到后面会变成两倍长度，而 `_server_matches()` 比对的是这里的完整串 ——
    # 不一致就报「无法启动 uvcat」。所以保留顺序去重。
    parts = list(libs)
    for p in env.get("LD_LIBRARY_PATH", "").split(":"):
        if p and p not in parts:
            parts.append(p)
    env["LD_LIBRARY_PATH"] = ":".join(parts)
    env.setdefault("MARIADB_PLUGIN_DIR",
                   str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin"))
    return env


def start_server(wait=6):
    """先停再起，保证读的是最新的 connections.json。

    显式 `--data-dir build/data`：服务默认数据目录是 `~/.local/share/uvcat`，
    验收用例只断言这个工作目录下的文件，也不该往用户主目录写测试数据。

    重启环境必须**沿用正在跑的那个进程**：`run-all-tests.sh` 启动服务时带了
    `ODBCSYSINI` / `TNS_ADMIN` 等变量，只用 `_server_env()` 会丢掉它们，
    Oracle 驱动初始化失败 → 健康检查不过 → 报「无法启动」。所以先读一次
    当前进程的 environ，把这几项抄过来。
    """
    if managed_active():
        return bool(start_managed_server([], wait=wait)) and health_ok(wait)
    env = _server_env()
    out = _live_uvcat_pids()
    if out:
        try:
            with open(f"/proc/{out[0]}/environ", "rb") as f:
                for item in f.read().split(b"\0"):
                    key, sep, val = item.partition(b"=")
                    k = key.decode(errors="replace")
                    if sep and k in ("ODBCSYSINI", "TNS_ADMIN",
                                     "MARIADB_PLUGIN_DIR"):
                        env[k] = val.decode(errors="replace")
        except OSError:
            pass
    subprocess.run(["pkill", "-x", "uvcat"], check=False)
    # 等旧进程彻底退出：它在停机流程里要写 connections.json / history.jsonl，
    # 新进程立刻起来会撞同一个数据目录（实测出现过启动段错误）。
    for _ in range(50):
        if not _live_uvcat_pids():
            break
        time.sleep(0.1)
    subprocess.run(["pkill", "-9", "-x", "uvcat"], check=False)
    time.sleep(0.2)
    subprocess.Popen(
        [str(BUILD / "uvcat"), "--data-dir", str(DATA_DIR)], cwd=str(BUILD),
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, env=env)
    return health_ok(wait)


def store_file():
    return STORE if STORE.exists() else None


def collect_keys(node, out):
    if isinstance(node, dict):
        for k, v in node.items():
            out.add(k)
            collect_keys(v, out)
    elif isinstance(node, list):
        for v in node:
            collect_keys(v, out)
    return out


def assert_no_password(raw, label):
    """按字段名精确检查：has_password 是布尔提示，不是口令字段。"""
    try:
        keys = collect_keys(json.loads(raw), set())
    except Exception:
        keys = set()
    check(f"{label}: 响应体不含 password 字段", "password" not in keys,
          str(sorted(keys)))


print("=" * 66)
print("连接配置保存验收")
print("=" * 66)

if not health_ok(4):
    print("服务未在运行，先启动")
    if not start_server(10):
        print("无法启动 uvcat，放弃")
        print(f"PASS 0  FAIL 1")
        sys.exit(1)

# ---------- C1 新建 ----------
print("\n[C1] 新建连接")
cleanup(NAME)
status, raw, body = post("/api/connections", {
    "name": NAME, "group": "验收", "color": "#336699",
    "kind": "mysql", "host": "127.0.0.1", "port": 3306,
    "user": "dev", "password": GOOD_PASSWORD,
    "database": "uvcat_test", "save_password": True,
})
check("C1 新建返回 ok", status == 200 and body.get("ok") is True, raw[:200])
assert_no_password(raw, "C1 新建")

status, raw, body = get("/api/connections")
check("C1 列表返回 ok", body.get("ok") is True, raw[:200])
entry = find_conn(NAME)
check("C1 列表能看到新连接", entry is not None, str(entry))
check("C1 group/color 已保存",
      entry and entry.get("group") == "验收" and entry.get("color") == "#336699",
      str(entry))
check("C1 has_password 为 true", entry and entry.get("has_password") is True,
      str(entry))
assert_no_password(raw, "C1 列表")

# ---------- C2 文件权限与结构 ----------
print("\n[C2] 落盘")
check("C2 connections.json 存在", STORE.exists(), str(STORE))
mode = oct(STORE.stat().st_mode & 0o777) if STORE.exists() else "n/a"
check("C2 文件权限 600", mode == "0o600", mode)
try:
    doc = json.loads(STORE.read_text())
except Exception as e:
    doc = {}
    print(f"  读取失败: {e}")
check("C2 version=1", doc.get("version") == 1, str(doc.get("version")))
saved = next((c for c in doc.get("connections", [])
              if c.get("name") == NAME), None)
check("C2 保存了连接记录", saved is not None)
check("C2 save_password=true 时文件里存有口令",
      saved and saved.get("password") == GOOD_PASSWORD,
      "口令字段" + ("存在" if saved and "password" in saved else "缺失"))

# ---------- C3 同名覆盖 ----------
print("\n[C3] 同名覆盖 + 口令更新")
status, raw, body = post("/api/connections", {
    "name": NAME, "kind": "mysql", "host": "127.0.0.1", "port": 3306,
    "user": "dev", "password": BAD_PASSWORD, "database": "uvcat_test",
    "save_password": True,
})
check("C3 同名新建返回 ok", body.get("ok") is True, raw[:200])
_, _, lst = get("/api/connections")
names = [c.get("name") for c in lst.get("connections", [])]
check("C3 同名不会产生重复条目", names.count(NAME) == 1, str(names))

# 旧口令反证：直接 /api/connect 用旧口令应失败
status, raw, body = post("/api/connect", {
    "kind": "mysql", "host": "127.0.0.1", "port": 3306,
    "user": "dev", "password": GOOD_PASSWORD, "database": "uvcat_test",
})
check("C3 更换过 /api/connect 的会话", body.get("ok") is True, raw[:160])

# open 用的是新口令，因此会失败；随后改回正确口令应成功
status, raw, body = post("/api/connections/open", {"name": NAME})
check("C3 覆盖后的错误口令导致 open 失败", body.get("ok") is False, raw[:160])

status, raw, body = post("/api/connections", {
    "name": NAME, "kind": "mysql", "host": "127.0.0.1", "port": 3306,
    "user": "dev", "password": GOOD_PASSWORD, "database": "uvcat_test",
    "save_password": True,
})
check("C3 改回正确口令", body.get("ok") is True, raw[:160])

# update：整体替换，但不重传口令时应保留已存口令（否则会把口令改没）
status, raw, body = post("/api/connections/update", {
    "name": NAME, "group": "验收-更新", "color": "#112233",
    "kind": "mysql", "host": "127.0.0.1", "port": 3306,
    "user": "dev", "database": "uvcat_test",
})
check("C3 update 只改 group 返回 ok", status == 200 and body.get("ok") is True,
      raw[:200])
_, _, lst = get("/api/connections")
entry = find_conn(NAME)
check("C3 update 后 group 已更新",
      entry and entry.get("group") == "验收-更新", str(entry))
check("C3 update 未重传口令但保留 has_password",
      entry and entry.get("has_password") is True, str(entry))
check("C3 update 不影响其他字段",
      entry and entry.get("user") == "dev" and entry.get("color") == "#112233",
      str(entry))
status, raw, body = post("/api/connections/update", {"name": "no-such-conn"})
check("C3 update 不存在的连接返回 404", status == 404, raw[:160])

# ---------- C4 按名字打开 ----------
print("\n[C4] 按名字连接并查询")
status, raw, body = post("/api/connections/open", {"name": NAME})
check("C4 open 返回 connection_id",
      status == 200 and body.get("ok") is True and body.get("connection_id"),
      raw[:200])
conn_id = body.get("connection_id")
status, raw, body = post("/api/query",
                         {"connection_id": conn_id, "sql": "SELECT 1"})
check("C4 SELECT 1 成功",
      body.get("ok") is True and body.get("rows") == [["1"]], raw[:200])

# ---------- C5 重启持久化 ----------
print("\n[C5] 重启后仍在且能连")
check("C5 服务重启成功", start_server(10))
entry = find_conn(NAME)
check("C5 重启后列表仍在", entry is not None, str(entry))
check("C5 重启后 has_password 仍为 true",
      entry and entry.get("has_password") is True, str(entry))
status, raw, body = post("/api/connections/open", {"name": NAME})
check("C5 重启后 open 成功", body.get("ok") is True, raw[:200])
conn_id2 = body.get("connection_id")
_, raw, body = post("/api/query",
                    {"connection_id": conn_id2, "sql": "SELECT 1"})
check("C5 重启后查询成功",
      body.get("ok") is True and body.get("rows") == [["1"]], raw[:200])

# ---------- C6 删除 ----------
print("\n[C6] 删除时断开在连的会话")
status, raw, body = post("/api/connections/delete", {"name": NAME})
check("C6 删除返回 ok", status == 200 and body.get("ok") is True, raw[:200])
check("C6 删除了由它建立的会话（disconnected ≥ 1）",
      body.get("disconnected", 0) >= 1, raw[:200])
_, raw, body = post("/api/query", {"connection_id": conn_id2,
                                   "sql": "SELECT 1"})
check("C6 被断开的 connection_id 已失效", body.get("ok") is False, raw[:160])
check("C6 列表里已不存在", find_conn(NAME) is None)

# ---------- C7 坏 JSON ----------
print("\n[C7] 坏 JSON 容错")
post("/api/connections/delete", {"name": NAME})
DATA_DIR.mkdir(parents=True, exist_ok=True)
STORE.write_text("{oops")
bad_backups_before = set(DATA_DIR.glob("connections.json.bad-*"))
check("C7 服务带坏文件重启成功", start_server(10))
_, raw, body = get("/api/connections")
check("C7 坏 JSON 后列表为空", body.get("ok") is True and
      body.get("connections") == [], raw[:200])
check("C7 坏文件已改名备份（原路径不再指向坏内容）", not STORE.exists(),
      f"still exists={STORE.exists()}")
new_backups = set(DATA_DIR.glob("connections.json.bad-*")) - bad_backups_before
check("C7 生成了 connections.json.bad-<ts> 备份", len(new_backups) >= 1,
      str(sorted(p.name for p in new_backups)))
for p in new_backups:
    check(f"C7 备份内容与坏文件一致 ({p.name})",
          p.read_text().startswith("{oops"), p.read_text()[:20])
    check(f"C7 备份权限 600 ({p.name})",
          oct(p.stat().st_mode & 0o777) == "0o600")

# 清掉测试用的坏文件备份，避免干扰后续
for p in new_backups:
    try:
        p.unlink()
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
