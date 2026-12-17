#!/usr/bin/env python3
"""HTTP CONNECT / SOCKS5 代理连接验收

覆盖：
  P1 HTTP CONNECT 代理（无认证）连 MySQL → 查询成功，/api/connect 回 proxy.local_port；
  P2 SOCKS5 代理（无认证）连 PostgreSQL → 查询成功；
  P3 HTTP / SOCKS5 用户名口令认证成功；
  P4 认证失败 / 代理拒绝 CONNECT / 端口不可达 → 400 code=proxy_failed；
  P5 参数校验（非法 type / 缺 host / 非法 port）→ 400；
  P6 disconnect 后代理本地监听关闭。
依赖本机 MySQL/PG；代理服务器在脚本里用标准库 socket 启动。
"""
from verify_creds import cred as _vc
import base64
import json
import socket
import struct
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
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], PG["password"], "proxypass"]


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


def relay(a, b):
    def pump(src, dst):
        try:
            while True:
                data = src.recv(65536)
                if not data:
                    break
                dst.sendall(data)
        except Exception:
            pass
        try:
            dst.shutdown(socket.SHUT_WR)
        except Exception:
            pass
    t = threading.Thread(target=pump, args=(b, a), daemon=True)
    t.start()
    pump(a, b)
    t.join(timeout=2)
    try:
        a.close()
    except Exception:
        pass
    try:
        b.close()
    except Exception:
        pass


class TcpProxy:
    def __init__(self):
        self.hits = 0
        self.lock = threading.Lock()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(16)
        self.port = self.sock.getsockname()[1]
        self.stop = False
        threading.Thread(target=self._loop, daemon=True).start()

    def close(self):
        self.stop = True
        try:
            self.sock.close()
        except Exception:
            pass


class HttpConnectProxy(TcpProxy):
    def __init__(self, user=None, password=None):
        self.user = user
        self.password = password
        super().__init__()

    def _loop(self):
        while not self.stop:
            try:
                c, _ = self.sock.accept()
            except Exception:
                break
            threading.Thread(target=self._handle, args=(c,), daemon=True).start()

    def _handle(self, c):
        try:
            c.settimeout(10)
            buf = b""
            while b"\r\n\r\n" not in buf and len(buf) < 16384:
                d = c.recv(4096)
                if not d:
                    c.close(); return
                buf += d
            head = buf.split(b"\r\n\r\n", 1)[0].decode("latin1")
            lines = head.split("\r\n")
            parts = lines[0].split()
            if len(parts) < 2 or parts[0] != "CONNECT":
                c.sendall(b"HTTP/1.1 405 Method Not Allowed\r\n\r\n")
                c.close(); return
            if self.user is not None:
                want = "Basic " + base64.b64encode(
                    (self.user + ":" + self.password).encode()).decode()
                auth = ""
                for ln in lines[1:]:
                    if ln.lower().startswith("proxy-authorization:"):
                        auth = ln.split(":", 1)[1].strip()
                if auth != want:
                    c.sendall(b"HTTP/1.1 407 Proxy Authentication Required\r\n\r\n")
                    c.close(); return
            host, port = parts[1].rsplit(":", 1)
            up = socket.create_connection((host, int(port)), timeout=10)
            with self.lock:
                self.hits += 1
            c.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")
            c.settimeout(None); up.settimeout(None)
            relay(c, up)
        except Exception:
            try: c.close()
            except Exception: pass


class Socks5Proxy(TcpProxy):
    def __init__(self, user=None, password=None):
        self.user = user
        self.password = password
        super().__init__()

    def _loop(self):
        while not self.stop:
            try:
                c, _ = self.sock.accept()
            except Exception:
                break
            threading.Thread(target=self._handle, args=(c,), daemon=True).start()

    def _recvn(self, s, n):
        buf = b""
        while len(buf) < n:
            d = s.recv(n - len(buf))
            if not d:
                raise EOFError()
            buf += d
        return buf

    def _handle(self, c):
        try:
            c.settimeout(10)
            hdr = self._recvn(c, 2)
            if hdr[0] != 5:
                c.close(); return
            methods = self._recvn(c, hdr[1])
            if self.user is not None:
                if 2 not in methods:
                    c.sendall(b"\x05\xff"); c.close(); return
                c.sendall(b"\x05\x02")
                ver = self._recvn(c, 1)[0]
                ulen = self._recvn(c, 1)[0]
                u = self._recvn(c, ulen).decode()
                plen = self._recvn(c, 1)[0]
                pw = self._recvn(c, plen).decode()
                if ver != 1 or u != self.user or pw != self.password:
                    c.sendall(b"\x01\x01"); c.close(); return
                c.sendall(b"\x01\x00")
            else:
                if 0 not in methods:
                    c.sendall(b"\x05\xff"); c.close(); return
                c.sendall(b"\x05\x00")
            req = self._recvn(c, 4)
            if req[0] != 5 or req[1] != 1:
                c.close(); return
            atyp = req[3]
            if atyp == 1:
                host = socket.inet_ntoa(self._recvn(c, 4))
            elif atyp == 3:
                ln = self._recvn(c, 1)[0]
                host = self._recvn(c, ln).decode()
            else:
                host = socket.inet_ntoa(self._recvn(c, 4))
            port = struct.unpack(">H", self._recvn(c, 2))[0]
            up = socket.create_connection((host, port), timeout=10)
            with self.lock:
                self.hits += 1
            c.sendall(b"\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00")
            c.settimeout(None); up.settimeout(None)
            relay(c, up)
        except Exception:
            try: c.close()
            except Exception: pass


print("=" * 66)
print("HTTP CONNECT / SOCKS5 代理连接验收")
print("=" * 66)

http_p = HttpConnectProxy()
http_auth = HttpConnectProxy("pu", "proxypass")
socks_p = Socks5Proxy()
socks_auth = Socks5Proxy("pu", "proxypass")
# 找一个未监听端口作为不可达代理
tmp = socket.socket()
tmp.bind(("127.0.0.1", 0))
closed_port = tmp.getsockname()[1]
tmp.close()

try:
    # P1 HTTP CONNECT 无认证
    spec = dict(MYSQL)
    spec["proxy"] = {"type": "http", "host": "127.0.0.1", "port": http_p.port}
    st, raw, r = post("/api/connect", spec)
    check("P1 HTTP 代理连接 MySQL ok 且返回 proxy.local_port",
          st == 200 and r.get("ok") is True and
          isinstance(r.get("proxy", {}).get("local_port"), int) and
          r["proxy"]["local_port"] > 0, raw[:260])
    if r.get("ok"):
        cid = r["connection_id"]
        res = post("/api/query", {"connection_id": cid, "sql": "SELECT 123"})[2]
        check("P1 经 HTTP 代理查询成功",
              res.get("ok") is True and res.get("rows") == [["123"]], str(res)[:160])
        lport = r["proxy"]["local_port"]
        post("/api/disconnect", {"connection_id": cid})
        time.sleep(0.2)
        closed_ok = False
        try:
            s = socket.create_connection(("127.0.0.1", lport), timeout=1)
            s.close()
        except Exception:
            closed_ok = True
        check("P1 disconnect 后本地代理监听关闭", closed_ok, f"port={lport}")
    check("P1 HTTP 代理确实收到 CONNECT 转发", http_p.hits >= 1,
          f"hits={http_p.hits}")

    # P2 SOCKS5 无认证
    spec = dict(PG)
    spec["proxy"] = {"type": "socks5", "host": "127.0.0.1", "port": socks_p.port}
    st, raw, r = post("/api/connect", spec)
    check("P2 SOCKS5 代理连接 PG ok 且返回 proxy.local_port",
          st == 200 and r.get("ok") is True and
          isinstance(r.get("proxy", {}).get("local_port"), int),
          raw[:260])
    if r.get("ok"):
        cid = r["connection_id"]
        res = post("/api/query", {"connection_id": cid, "sql": "SELECT 456"})[2]
        check("P2 经 SOCKS5 代理查询成功",
              res.get("ok") is True and res.get("rows") == [["456"]], str(res)[:160])
        post("/api/disconnect", {"connection_id": cid})
    check("P2 SOCKS5 代理确实转发", socks_p.hits >= 1, f"hits={socks_p.hits}")

    # P3 认证成功
    spec = dict(MYSQL)
    spec["proxy"] = {"type": "http", "host": "127.0.0.1",
                     "port": http_auth.port, "user": "pu",
                     "password": "proxypass"}
    st, raw, r = post("/api/connect", spec)
    check("P3 HTTP Basic 认证代理连接成功",
          st == 200 and r.get("ok") is True, raw[:220])
    if r.get("ok"):
        cid = r["connection_id"]
        res = post("/api/query", {"connection_id": cid, "sql": "SELECT 1"})[2]
        check("P3 HTTP 认证代理查询成功", res.get("ok") is True, str(res)[:120])
        post("/api/disconnect", {"connection_id": cid})

    spec = dict(PG)
    spec["proxy"] = {"type": "socks5", "host": "127.0.0.1",
                     "port": socks_auth.port, "user": "pu",
                     "password": "proxypass"}
    st, raw, r = post("/api/connect", spec)
    check("P3 SOCKS5 用户名口令认证连接成功",
          st == 200 and r.get("ok") is True, raw[:220])
    if r.get("ok"):
        cid = r["connection_id"]
        res = post("/api/query", {"connection_id": cid, "sql": "SELECT 2"})[2]
        check("P3 SOCKS5 认证代理查询成功", res.get("ok") is True, str(res)[:120])
        post("/api/disconnect", {"connection_id": cid})

    # P4 失败场景
    spec = dict(MYSQL)
    spec["proxy"] = {"type": "http", "host": "127.0.0.1",
                     "port": http_auth.port, "user": "pu",
                     "password": "wrongpass"}
    st, raw, r = post("/api/connect", spec)
    check("P4 HTTP 代理认证失败 → 400 proxy_failed",
          st == 400 and r.get("code") == "proxy_failed" and
          ("407" in r.get("error", "") or "代理" in r.get("error", "")),
          raw[:240])

    spec = dict(PG)
    spec["proxy"] = {"type": "socks5", "host": "127.0.0.1",
                     "port": socks_auth.port, "user": "pu",
                     "password": "wrongpass"}
    st, raw, r = post("/api/connect", spec)
    check("P4 SOCKS5 认证失败 → 400 proxy_failed",
          st == 400 and r.get("code") == "proxy_failed", raw[:240])

    spec = dict(MYSQL)
    spec["proxy"] = {"type": "http", "host": "127.0.0.1",
                     "port": closed_port}
    st, raw, r = post("/api/connect", spec)
    check("P4 代理端口不可达 → 400 proxy_failed",
          st == 400 and r.get("code") == "proxy_failed", raw[:220])

    # P5 参数校验
    for label, proxy, needle in [
        ("非法 type", {"type": "ftp", "host": "127.0.0.1", "port": 8080}, "http"),
        ("缺 host", {"type": "http", "host": "", "port": 8080}, "host"),
        ("端口 0", {"type": "http", "host": "127.0.0.1", "port": 0}, "port"),
    ]:
        spec = dict(MYSQL)
        spec["proxy"] = proxy
        st, raw, r = post("/api/connect", spec)
        check(f"P5 {label} → 400 且含「{needle}」",
              st == 400 and needle in r.get("error", ""), raw[:220])

    # P6 普通直连不受影响（无 proxy 字段）
    st, raw, r = post("/api/connect", MYSQL)
    check("P6 无 proxy 字段直连仍 ok",
          st == 200 and r.get("ok") is True and "proxy" not in r, raw[:220])
    if r.get("ok"):
        post("/api/disconnect", {"connection_id": r["connection_id"]})

finally:
    for p in (http_p, http_auth, socks_p, socks_auth):
        p.close()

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
