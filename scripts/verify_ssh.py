#!/usr/bin/env python3
"""SSH 隧道验收（/api/connect 的 ssh 子对象）

覆盖：
  1. 参数校验：缺 ssh.host → ssh_invalid；SQLite 不能走隧道；ssh_user / ssh_host
     非法字符；extra_args 白名单（拒绝 -V、ProxyCommand 等）；坏 key / 坏端口 /
     错误用户 → ssh_failed（错误文本含「SSH 隧道建立失败」）。
  2. MySQL 经本机 sshd 建隧道：返回 local_port（20000..30000）与 ssh_pid，
     ssh 进程命令行含转发参数，本地端口可连，SELECT 1 / DATABASE() 正常，
     /api/ping 返回 alive=true。
  3. 两个隧道并发端口不同；断开一条后对应 ssh 进程退出、本地端口关闭，
     另一条不受影响；断开后都清理干净。
  4. PostgreSQL 经隧道同样可用。
  5. 允许的 extra_args（-oConnectTimeout=... 等）可正常建隧道。
  6. ssh 进程被外部 kill 后：ping → disconnected，query → ssh_tunnel_down，
     随后 disconnect 正常，且能重新建新隧道（无端口/进程泄漏）。

依赖：本机 sshd 运行且当前用户可免密 `ssh localhost`（开发机已配好）；
不满足时脚本 SKIP 退出而不是 FAIL。只依赖标准库；服务需已启动。
"""
from verify_creds import cred as _vc
import getpass
import json
import os
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL_PASSWORD = _vc("UVCAT_MYSQL_PASSWORD")
PG_PASSWORD = _vc("UVCAT_PG_PASSWORD")
PASS, FAIL, SKIP = [], [], []


def mask(s):
    for p in (MYSQL_PASSWORD, PG_PASSWORD):
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=40):
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8") \
        if payload is not None else None
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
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


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def ssh_local_available():
    try:
        r = subprocess.run(
            ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5",
             "-o", "StrictHostKeyChecking=accept-new", "localhost", "true"],
            capture_output=True, timeout=8)
        return r.returncode == 0
    except Exception:
        return False


def port_open(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(0.5)
    try:
        return s.connect_ex(("127.0.0.1", port)) == 0
    finally:
        s.close()


def proc_alive(pid):
    return os.path.exists(f"/proc/{pid}")


def wait_gone(pid, timeout=5.0):
    end = time.time() + timeout
    while time.time() < end:
        if not proc_alive(pid):
            return True
        time.sleep(0.1)
    return not proc_alive(pid)


def ssh_spec(host="127.0.0.1", user=None, key=None, extra=None, port=22):
    s = {"host": host, "port": port, "user": user if user is not None
         else getpass.getuser()}
    if key is not None:
        s["key"] = key
    if extra is not None:
        s["extra_args"] = extra
    return s


def mysql_spec(ssh=None, password=None):
    spec = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
            "user": "dev", "password": password or MYSQL_PASSWORD,
            "database": "uvcat_test"}
    if ssh is not None:
        spec["ssh"] = ssh
    return spec


def pg_spec(ssh=None):
    spec = {"kind": "postgres", "host": "127.0.0.1", "port": 5432,
            "user": "dev", "password": PG_PASSWORD, "database": "uvcat_pg"}
    if ssh is not None:
        spec["ssh"] = ssh
    return spec


def teardown(cid):
    if cid:
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("SSH 隧道验收")
print("=" * 66)

if not ssh_local_available():
    print("\n[SKIP] 本机 sshd 未配置免密登录（ssh localhost 失败），跳过 SSH 隧道验收")
    print("SKIP 本机 sshd 未配置免密登录（ssh localhost 失败）")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)

USER = getpass.getuser()
KEYFILE = str(Path.home() / ".ssh" / "id_ed25519")
KEY = KEYFILE if os.path.exists(KEYFILE) else ""

# ---------- S1 参数校验 ----------
print("\n[S1] 参数校验（不应残留 ssh 进程）")
st, raw, b = post("/api/connect", mysql_spec(ssh={"user": USER, "port": 22}))
check("S1 ssh.host 为空 → 400 ssh_invalid",
      st == 400 and b.get("code") == "ssh_invalid", raw[:200])

sq = {"kind": "sqlite", "database": "/tmp/uvcat-ssh-sqlite.db",
      "ssh": ssh_spec(key=KEY)}
st, raw, b = post("/api/connect", sq)
check("S1 SQLite 走隧道 → ssh_failed + 明确原因",
      st == 400 and b.get("code") == "ssh_failed" and
      "SQLite" in b.get("error", "") and
      "SSH 隧道建立失败" in b.get("error", ""), raw[:240])

st, raw, b = post("/api/connect", mysql_spec(
    ssh=ssh_spec(user="bad user")))
check("S1 ssh_user 含空格 → ssh_failed 非法字符",
      st == 400 and b.get("code") == "ssh_failed" and
      "非法字符" in b.get("error", ""), raw[:200])

st, raw, b = post("/api/connect", mysql_spec(
    ssh=ssh_spec(extra=["-V"])))
check("S1 extra_args -V 被拒绝",
      st == 400 and b.get("code") == "ssh_failed" and
      "只允许" in b.get("error", ""), raw[:200])

st, raw, b = post("/api/connect", mysql_spec(
    ssh=ssh_spec(extra=["-oProxyCommand=sh -c id"])))
check("S1 extra_args ProxyCommand 被拒绝",
      st == 400 and b.get("code") == "ssh_failed" and
      "不被允许" in b.get("error", ""), raw[:200])

badkey = "/tmp/uvcat-ssh-bad-key"
with open(badkey, "w") as f:
    f.write("not a valid ssh key\n")
os.chmod(badkey, 0o600)
st, raw, b = post("/api/connect", mysql_spec(
    ssh=ssh_spec(key=badkey)))
check("S1 无效 key 文件 → ssh_failed",
      st == 400 and b.get("code") == "ssh_failed" and
      "SSH 隧道建立失败" in b.get("error", ""), raw[:240])
try:
    os.unlink(badkey)
except OSError:
    pass

st, raw, b = post("/api/connect", mysql_spec(
    ssh=ssh_spec(key="/home/zwy/.ssh/bad key")))
check("S1 key 路径含空白 → ssh_failed",
      st == 400 and b.get("code") == "ssh_failed" and
      "ssh_key" in b.get("error", "") and "空白" in b.get("error", ""),
      raw[:200])

st, raw, b = post("/api/connect", mysql_spec(
    ssh=ssh_spec(user="uvcat_no_such_user_xyz", key=KEY)))
check("S1 不存在的 ssh 用户 → ssh_failed",
      st == 400 and b.get("code") == "ssh_failed" and
      "SSH 隧道建立失败" in b.get("error", ""), raw[:240])

st, raw, b = post("/api/connect", mysql_spec(
    ssh=ssh_spec(port=2222, key=KEY)))
check("S1 ssh 端口不通 → ssh_failed",
      st == 400 and b.get("code") == "ssh_failed", raw[:240])

# ---------- S2 MySQL 经隧道 ----------
print("\n[S2] MySQL 经 SSH 隧道")
st, raw, b = post("/api/connect", mysql_spec(ssh=ssh_spec(key=KEY)))
check("S2 建隧道连接 ok",
      st == 200 and b.get("ok") is True, raw[:200])
cid1 = b.get("connection_id")
tun = b.get("tunnel") or {}
port1 = tun.get("local_port")
pid1 = tun.get("ssh_pid")
check("S2 返回 tunnel.local_port 在 20000..30000",
      isinstance(port1, int) and 20000 <= port1 <= 30000, str(tun))
check("S2 返回 tunnel.ssh_pid > 0 且进程存活",
      isinstance(pid1, int) and pid1 > 0 and proc_alive(pid1), str(tun))
cmd = ""
try:
    cmd = open(f"/proc/{pid1}/cmdline", "rb").read().decode(
        errors="replace").replace("\0", " ")
except OSError:
    pass
check("S2 ssh 进程命令行含 -N/-L 转发参数",
      "ssh" in cmd and "-N" in cmd and "-L" in cmd and
      f"127.0.0.1:{port1}:127.0.0.1:3306" in cmd, cmd[:240])
check("S2 本地隧道端口在监听", port_open(port1), str(port1))

r = q(cid1, "SELECT 1 AS x")
check("S2 经隧道查询 SELECT 1 成功",
      r.get("ok") is True and r.get("rows") == [["1"]], str(r)[:200])
r = q(cid1, "SELECT DATABASE()")
check("S2 经隧道查询 DATABASE() = uvcat_test",
      r.get("ok") is True and r.get("rows") == [["uvcat_test"]],
      str(r)[:200])
st, raw, b = _request("/api/ping?connection_id=" + cid1)
check("S2 隧道连接 ping alive",
      b.get("ok") is True and b.get("alive") is True, raw[:160])

# ---------- S3 并发隧道 / 断开清理 ----------
print("\n[S3] 并发隧道与断开清理")
st, raw, b = post("/api/connect", mysql_spec(ssh=ssh_spec(key=KEY)))
cid2 = b.get("connection_id")
tun2 = b.get("tunnel") or {}
port2 = tun2.get("local_port")
pid2 = tun2.get("ssh_pid")
check("S3 第二条隧道 ok 且端口不同",
      b.get("ok") is True and isinstance(port2, int) and port2 != port1 and
      isinstance(pid2, int) and pid2 != pid1, f"{port1} vs {port2}")
check("S3 两条隧道都能查询",
      q(cid1, "SELECT 2")["rows"] == [["2"]] and
      q(cid2, "SELECT 3")["rows"] == [["3"]])

st, raw, b = post("/api/disconnect", {"connection_id": cid1})
check("S3 断开第一条 ok", st == 200 and b.get("ok") is True, raw[:160])
check("S3 第一条 ssh 进程已退出", wait_gone(pid1), str(pid1))
time.sleep(0.2)
check("S3 第一条本地端口已关闭", not port_open(port1), str(port1))
check("S3 第二条隧道不受影响",
      q(cid2, "SELECT 4")["rows"] == [["4"]], str(q(cid2, "SELECT 4"))[:160])
st, raw, b = post("/api/disconnect", {"connection_id": cid2})
check("S3 断开第二条清理", b.get("ok") is True and wait_gone(pid2),
      f"{raw[:100]} pid={pid2}")

# ---------- S4 PostgreSQL 经隧道 ----------
print("\n[S4] PostgreSQL 经隧道")
st, raw, b = post("/api/connect", pg_spec(ssh=ssh_spec(key=KEY)))
check("S4 PG 经隧道连接 ok", st == 200 and b.get("ok") is True, raw[:200])
pcid = b.get("connection_id")
ptun = b.get("tunnel") or {}
pport = ptun.get("local_port")
ppid = ptun.get("ssh_pid")
check("S4 PG tunnel 字段正确",
      isinstance(pport, int) and 20000 <= pport <= 30000 and
      isinstance(ppid, int) and proc_alive(ppid), str(ptun))
r = q(pcid, "SELECT 42 AS v")
check("S4 PG 经隧道查询成功",
      r.get("ok") is True and r.get("rows") == [["42"]], str(r)[:160])
teardown(pcid)
check("S4 PG 断开后 ssh 退出", wait_gone(ppid), str(ppid))

# ---------- S5 允许的 extra_args ----------
print("\n[S5] 合法 extra_args")
st, raw, b = post("/api/connect", mysql_spec(
    ssh=ssh_spec(key=KEY, extra=["-oConnectTimeout=8",
                                 "-oServerAliveInterval=5"])))
check("S5 白名单 -o 参数可建隧道",
      st == 200 and b.get("ok") is True and
      q(b.get("connection_id"), "SELECT 5")["rows"] == [["5"]], raw[:200])
teardown(b.get("connection_id"))

# ---------- S6 隧道断开检测 ----------
print("\n[S6] ssh 进程被杀后的降级行为")
st, raw, b = post("/api/connect", mysql_spec(ssh=ssh_spec(key=KEY)))
check("S6 建隧道连接 ok", st == 200 and b.get("ok") is True, raw[:200])
bcid = b.get("connection_id")
btun = b.get("tunnel") or {}
bport = btun.get("local_port")
bpid = btun.get("ssh_pid")
try:
    os.kill(bpid, 9)
except OSError as e:
    print("  kill ssh 失败:", e)
check("S6 ssh 进程已被杀", wait_gone(bpid), str(bpid))

st, raw, b = _request("/api/ping?connection_id=" + bcid)
check("S6 ping → alive:false + disconnected",
      b.get("ok") is False and b.get("alive") is False and
      b.get("code") == "disconnected" and "隧道" in b.get("error", ""),
      raw[:240])
st, raw, b = post("/api/query", {"connection_id": bcid, "sql": "SELECT 1"})
check("S6 query → 400 ssh_tunnel_down",
      st == 400 and b.get("ok") is False and
      b.get("code") == "ssh_tunnel_down" and "隧道" in b.get("error", ""),
      raw[:240])
st, raw, b = post("/api/disconnect", {"connection_id": bcid})
check("S6 断开的连接可正常 disconnect", b.get("ok") is True, raw[:160])

st, raw, b = post("/api/connect", mysql_spec(ssh=ssh_spec(key=KEY)))
check("S6 断开后可重新建隧道并查询",
      b.get("ok") is True and
      q(b.get("connection_id"), "SELECT 6")["rows"] == [["6"]], raw[:200])
teardown(b.get("connection_id"))

# ---------- S7 无残留 ssh 进程 ----------
print("\n[S7] 残留检查")
time.sleep(0.3)
left = []
for p in Path("/proc").iterdir():
    if not p.name.isdigit():
        continue
    try:
        cl = (p / "cmdline").read_bytes().decode(errors="replace").replace(
            "\0", " ")
    except OSError:
        continue
    if cl.startswith("ssh ") and "127.0.0.1:" in cl and "127.0.0.1:3306" in cl:
        left.append((p.name, cl[:120]))
check("S7 测试结束后无残留 ssh 转发进程", len(left) == 0, str(left)[:200])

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
