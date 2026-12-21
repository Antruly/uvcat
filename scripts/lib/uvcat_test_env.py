#!/usr/bin/env python3
"""uvcat 验收测试统一夹具。

职责：
  * 在随机端口启动一个临时 uvcat 实例，使用临时 data-dir；
  * 调 /api/auth/local-login 取得 local/admin 令牌；
  * 起一个只做认证注入的本地反向代理：转发原始请求/响应，仅在客户端没有
    自带认证头时补上 ``Authorization: Bearer <token>``，不吞、不改写任何业务
    响应（状态码 / 响应头 / 响应体原样透传，包括 chunked 传输）；
  * 通过 ``UVCAT_API`` 暴露代理地址给旧验收脚本复用；
  * 退出时终止临时实例/代理并清理临时目录；``UVCAT_TEST_KEEP=1`` 时保留
    临时目录与日志；
  * 支持 ``UVCAT_TEST_CREDENTIALS``（默认 ``tests/fixtures/credentials.env``）
    读取测试凭据，环境变量优先。

命令行用法::

  # 以代理模式运行单条命令：UVCAT_API 指向认证注入代理
  python3 scripts/lib/uvcat_test_env.py exec -- python3 scripts/verify_api.py

  # 以直连模式运行：UVCAT_API 指向临时实例本身（无代理，适合自带令牌或
  # 需要验证未登录 401 的脚本）
  python3 scripts/lib/uvcat_test_env.py exec --direct -- python3 scripts/verify_local_login.py

也提供 ``up`` / ``down`` 供需要跨多个进程共享一个临时实例的场景使用：

  python3 scripts/lib/uvcat_test_env.py up --state /tmp/uvcat-env.json
  # 读取 state 里的 UVCAT_API / UVCAT_TEST_DIRECT_API / UVCAT_TEST_DATA_DIR 等
  python3 scripts/lib/uvcat_test_env.py down --state /tmp/uvcat-env.json

脚本内也可直接复用本模块的辅助函数（``managed_env`` / ``managed_data_dir`` /
``managed_restart_server`` / ``managed_server_pid`` 等），用于把旧脚本里
「pkill -x uvcat + 在 8730 重启」的写法收敛到当前临时实例上。
"""
from __future__ import annotations

import argparse
import atexit
import http.client
import http.server
import json
import os
import shutil
import signal
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BIN = ROOT / "build" / "uvcat"
DEFAULT_WEB_ROOT = ROOT / "web"

LIB_DIR_CANDIDATES = [
    "/home/zwy/.local/opt/libuvcpp/1.16.0/lib",
    "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
]
CLIENT_LIB_DIRS = [
    str(ROOT / "third_party" / "mysql-client" / "lib"),
    "/home/zwy/.local/opt/pg-client/lib",
    "/home/zwy/.local/opt/sqlite-client/lib",
    "/home/zwy/.local/opt/odbc-client/lib",
    "/home/zwy/.local/opt/mongo-client/lib",
    "/home/zwy/.local/opt/oracle-client/lib",
]


def _truthy(value) -> bool:
    if value is None:
        return False
    return str(value).strip().lower() in ("1", "true", "yes", "on")


def credentials_path() -> str:
    """凭据文件路径：UVCAT_TEST_CREDENTIALS 优先，其次仓库内默认路径。"""
    return os.environ.get(
        "UVCAT_TEST_CREDENTIALS",
        str(ROOT / "tests" / "fixtures" / "credentials.env"),
    )


def load_credentials() -> bool:
    """把凭据文件里的 KEY=VALUE 注入环境变量（已有环境变量优先）。"""
    path = credentials_path()
    try:
        with open(path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                k, v = line.split("=", 1)
                k = k.strip()
                v = v.strip()
                if len(v) >= 2 and v[0] == v[-1] and v[0] in ("'", '"'):
                    v = v[1:-1]
                if k:
                    os.environ.setdefault(k, v)
        return True
    except OSError:
        return False


def free_port() -> int:
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def build_server_env(extra: dict | None = None) -> dict:
    """构造启动 uvcat 子进程的环境：补齐库路径、凭据与客户端配置。"""
    load_credentials()
    env = os.environ.copy()
    parts: list[str] = []
    explicit = env.get("UVCAT_LIB_PATH", "")
    for p in [explicit] + LIB_DIR_CANDIDATES + CLIENT_LIB_DIRS:
        if p and os.path.isdir(p) and p not in parts:
            parts.append(p)
    existing = env.get("LD_LIBRARY_PATH", "")
    for p in existing.split(":"):
        if p and p not in parts:
            parts.append(p)
    env["LD_LIBRARY_PATH"] = ":".join(parts)
    plugin = env.get("MARIADB_PLUGIN_DIR")
    default_plugin = str(
        ROOT / "third_party" / "mysql-client" / "lib" / "libmariadb3" / "plugin")
    if not plugin:
        if os.path.isdir(default_plugin):
            env["MARIADB_PLUGIN_DIR"] = default_plugin
        elif os.path.isdir("/usr/lib/x86_64-linux-gnu/libmariadb3/plugin"):
            env["MARIADB_PLUGIN_DIR"] = "/usr/lib/x86_64-linux-gnu/libmariadb3/plugin"
    # CI 上 libmariadb 在系统目录（/usr/lib/...），补进搜索路径便于 dlopen
    for sysdir in ("/usr/lib/x86_64-linux-gnu", "/usr/lib64", "/usr/lib"):
        if os.path.isdir(sysdir) and sysdir not in parts:
            parts.append(sysdir)
    env["LD_LIBRARY_PATH"] = ":".join(parts)
    odbc = "/home/zwy/.local/opt/odbc-client/etc-onlydrv"
    tns = "/home/zwy/.local/opt/oracle-client/etc-net"
    if os.path.isdir(odbc):
        env.setdefault("ODBCSYSINI", odbc)
    if os.path.isdir(tns):
        env.setdefault("TNS_ADMIN", tns)
    if extra:
        env.update({k: str(v) for k, v in extra.items()})
    return env


def http_json(url: str, payload=None, method=None, timeout: float = 15.0,
              headers: dict | None = None):
    data = None
    hdrs = {"Accept": "application/json"}
    if headers:
        hdrs.update(headers)
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        hdrs.setdefault("Content-Type", "application/json; charset=utf-8")
    req = urllib.request.Request(
        url, data=data, headers=hdrs,
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        status = e.code
    try:
        body = json.loads(raw) if raw else {}
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return status, body, raw


def local_login(direct_url: str, timeout: float = 15.0) -> str:
    """直接向临时实例申请 local/admin 令牌。"""
    status, body, raw = http_json(
        direct_url.rstrip("/") + "/api/auth/local-login", payload={},
        method="POST", timeout=timeout)
    token = (body or {}).get("token") or ""
    if status != 200 or not token:
        raise RuntimeError(
            "local-login 失败: HTTP %s %s" % (status, raw[:200]))
    return token


class _ProxyHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "uvcat-test-proxy/1.0"

    # 以下由 AuthProxy 注入到类上
    backend_host = "127.0.0.1"
    backend_port = 0
    proxy = None

    def log_message(self, fmt, *args):
        # 保持输出安静；需要排障时可设置 UVCAT_TEST_PROXY_VERBOSE=1
        if _truthy(os.environ.get("UVCAT_TEST_PROXY_VERBOSE")):
            sys.stderr.write("[proxy] " + (fmt % args) + "\n")

    def _read_request_body(self, headers: dict) -> bytes:
        te = headers.get("Transfer-Encoding", "").lower()
        if "chunked" in te:
            chunks = []
            while True:
                line = self.rfile.readline()
                if not line:
                    break
                size_str = line.split(b";", 1)[0].strip()
                if not size_str:
                    continue
                try:
                    size = int(size_str, 16)
                except ValueError:
                    break
                if size == 0:
                    # 吃掉 trailer 与结尾空行
                    while True:
                        tail = self.rfile.readline()
                        if tail in (b"\r\n", b"\n", b""):
                            break
                    break
                chunks.append(self.rfile.read(size))
                self.rfile.read(2)
            return b"".join(chunks)
        cl = headers.get("Content-Length")
        if cl:
            try:
                n = int(cl)
            except ValueError:
                n = 0
            return self.rfile.read(n) if n > 0 else b""
        return b""

    def _forward(self, method: str):
        proxy = self.proxy
        length = int(self.headers.get("Content-Length", "0") or 0)
        body = b""
        if length > 0 or self.headers.get("Transfer-Encoding"):
            body = self._read_request_body(self.headers)
        # 复制请求头，去掉逐跳头与 Host，按需注入认证
        hop = {
            "connection", "keep-alive", "proxy-authenticate",
            "proxy-authorization", "te", "trailers", "transfer-encoding",
            "upgrade", "host", "content-length",
        }
        out_headers = {}
        has_auth = False
        for k, v in self.headers.items():
            lk = k.lower()
            if lk in ("authorization", "x-api-key", "x-uvcat-token") and v.strip():
                has_auth = True
            if lk in hop:
                continue
            if lk == "accept-encoding":
                # 让后端返回未压缩响应，避免代理层拆包出错
                continue
            out_headers[k] = v
        injected = False
        if not has_auth:
            token = proxy.current_token()
            if token:
                out_headers["Authorization"] = "Bearer " + token
                injected = True
        if body:
            out_headers["Content-Length"] = str(len(body))
        else:
            out_headers["Content-Length"] = "0" if method in (
                "POST", "PUT", "PATCH") else None
            if out_headers["Content-Length"] is None:
                out_headers.pop("Content-Length", None)

        retry = injected
        while True:
            conn = http.client.HTTPConnection(
                self.backend_host, self.backend_port, timeout=300)
            try:
                conn.request(method, self.path, body=body if body else None,
                             headers=out_headers)
                resp = conn.getresponse()
                status = resp.status
                headers = resp.getheaders()
                if retry and status == 401:
                    # 临时实例可能被脚本重启过 -> 旧 local token 失效。
                    # 对经代理注入令牌的请求重新登录后重放一次；客户端自带
                    # 认证头的请求不重试，避免掩盖真实 401。
                    err_body = resp.read()
                    conn.close()
                    retry = False
                    try:
                        new_token = proxy.refresh_token()
                    except Exception:
                        new_token = ""
                    if new_token:
                        out_headers["Authorization"] = "Bearer " + new_token
                        continue
                    # 登录失败：原样返回后端 401 响应
                    self._send_raw_response(status, headers, err_body)
                    return
                self._relay_response(status, headers, resp)
                return
            except Exception as e:
                try:
                    conn.close()
                except Exception:
                    pass
                payload = json.dumps({
                    "ok": False, "code": "proxy_error",
                    "error": "测试代理转发失败: %s: %s" % (type(e).__name__, e),
                }, ensure_ascii=False).encode("utf-8")
                self._send_raw_response(
                    502,
                    [("Content-Type", "application/json; charset=utf-8"),
                     ("Content-Length", str(len(payload)))],
                    payload)
                return

    def _send_raw_response(self, status, headers, body: bytes):
        hop = {
            "connection", "keep-alive", "proxy-authenticate",
            "proxy-authorization", "te", "trailers", "upgrade",
            "transfer-encoding", "content-length",
        }
        self.send_response_only(status)
        for k, v in headers:
            if k.lower() in hop:
                continue
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        if body:
            self.wfile.write(body)
        try:
            self.wfile.flush()
        except Exception:
            pass

    def _relay_response(self, status, headers, resp):
        hop = {
            "connection", "keep-alive", "proxy-authenticate",
            "proxy-authorization", "te", "trailers", "upgrade",
            "transfer-encoding", "content-length",
        }
        te_value = ""
        cl_value = ""
        for k, v in headers:
            lk = k.lower()
            if lk == "transfer-encoding":
                te_value = v
            elif lk == "content-length":
                cl_value = v
        self.send_response_only(status)
        for k, v in headers:
            lk = k.lower()
            if lk in hop:
                continue
            self.send_header(k, v)
        no_body = (self.command == "HEAD" or status in (204, 304) or
                   (100 <= status < 200))
        chunked = bool(te_value) and "chunked" in te_value.lower() and not no_body
        if no_body:
            pass
        elif chunked:
            self.send_header("Transfer-Encoding", "chunked")
        elif cl_value:
            self.send_header("Content-Length", cl_value)
        self.send_header("Connection", "close")
        self.end_headers()
        if no_body:
            try:
                resp.read()
            except Exception:
                pass
            return
        try:
            if chunked:
                while True:
                    data = resp.read(65536)
                    if not data:
                        break
                    self.wfile.write(("%x\r\n" % len(data)).encode("ascii"))
                    self.wfile.write(data)
                    self.wfile.write(b"\r\n")
                self.wfile.write(b"0\r\n\r\n")
            else:
                while True:
                    data = resp.read(65536)
                    if not data:
                        break
                    self.wfile.write(data)
            try:
                self.wfile.flush()
            except Exception:
                pass
        finally:
            try:
                resp.close()
            except Exception:
                pass

    def _dispatch(self):
        try:
            self._forward(self.command)
        except BrokenPipeError:
            pass
        except Exception as e:
            try:
                payload = json.dumps({
                    "ok": False, "code": "proxy_error",
                    "error": "%s: %s" % (type(e).__name__, e),
                }).encode("utf-8")
                self.send_response_only(502)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(payload)
            except Exception:
                pass
        finally:
            self.close_connection = True

    do_GET = _dispatch
    do_POST = _dispatch
    do_PUT = _dispatch
    do_DELETE = _dispatch
    do_PATCH = _dispatch
    do_HEAD = _dispatch
    do_OPTIONS = _dispatch


class _ThreadingHTTPServer(socketserver.ThreadingMixIn,
                           http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


class AuthProxy:
    """本机认证注入反向代理（只加 Authorization 头，不改业务响应）。"""

    def __init__(self, backend_port: int, direct_url: str, token: str):
        self.backend_port = backend_port
        self.direct_url = direct_url.rstrip("/")
        self._token = token
        self._lock = threading.Lock()
        self.port = free_port()
        handler = type("BoundProxyHandler", (_ProxyHandler,), {
            "backend_host": "127.0.0.1",
            "backend_port": backend_port,
            "proxy": self,
        })
        self._server = _ThreadingHTTPServer(("127.0.0.1", self.port), handler)
        self._thread = threading.Thread(
            target=self._server.serve_forever,
            kwargs={"poll_interval": 0.1}, daemon=True)
        self._thread.start()

    @property
    def url(self) -> str:
        return "http://127.0.0.1:%d" % self.port

    def current_token(self) -> str:
        with self._lock:
            return self._token

    def refresh_token(self) -> str:
        tok = local_login(self.direct_url)
        with self._lock:
            self._token = tok
        return tok

    def close(self):
        try:
            self._server.shutdown()
            self._server.server_close()
        except Exception:
            pass


class UvcatTestEnv:
    """临时 uvcat 实例 + 临时 data-dir +（可选）认证注入代理。"""

    def __init__(self, binary=None, web_root=None, data_dir=None,
                 extra_args=None, start_proxy=True, keep=None,
                 proxy_url=None):
        self.binary = Path(binary or os.environ.get("UVCAT_BIN") or DEFAULT_BIN)
        self.web_root = Path(web_root or os.environ.get("UVCAT_WEB_ROOT") or
                             DEFAULT_WEB_ROOT)
        self.extra_args = list(extra_args or [])
        self.start_proxy = start_proxy
        self.keep = _truthy(os.environ.get("UVCAT_TEST_KEEP")) if keep is None else bool(keep)
        self._data_dir_arg = data_dir
        self.data_dir = None
        self.port = None
        self.direct_url = ""
        self.token = ""
        self.proc = None
        self.proxy = None
        self.server_log = ""
        self._pid_file = ""
        self._extra_env = {}

    # ----- lifecycle -----
    def start(self):
        if not self.binary.is_file():
            raise RuntimeError("找不到 uvcat 可执行文件: %s" % self.binary)
        if not (self.web_root / "index.html").is_file():
            raise RuntimeError(
                "找不到前端静态文件 %s/index.html（请先构建前端或确认 web 目录存在）"
                % self.web_root)
        load_credentials()
        if self._data_dir_arg:
            self.data_dir = Path(self._data_dir_arg)
            self.data_dir.mkdir(parents=True, exist_ok=True)
        else:
            self.data_dir = Path(tempfile.mkdtemp(
                prefix="uvcat-test-data-", dir="/tmp"))
        self.server_log = str(self.data_dir / "uvcat-test.log")
        self._pid_file = str(self.data_dir / "uvcat-test.pid")
        self.port = free_port()
        self.direct_url = "http://127.0.0.1:%d" % self.port
        cmd = [
            str(self.binary),
            "--port", str(self.port),
            "--bind", "127.0.0.1",
            "--web-root", str(self.web_root),
            "--data-dir", str(self.data_dir),
        ] + self.extra_args
        env = build_server_env()
        with open(self.server_log, "ab") as log_fh:
            self.proc = subprocess.Popen(
                cmd, cwd=str(self.binary.parent),
                stdout=log_fh, stderr=subprocess.STDOUT,
                stdin=subprocess.DEVNULL,
                start_new_session=True, env=env)
        self._write_pid(self.proc.pid)
        if not self._wait_health(self.direct_url, 20.0):
            tail = self._log_tail()
            self.stop()
            raise RuntimeError("uvcat 临时实例启动失败（%s）\n%s" % (
                self.server_log, tail))
        self.token = local_login(self.direct_url)
        if self.start_proxy:
            backend_port = self.port
            # 代理始终指向该端口；脚本重启临时实例后仍在同一端口重连
            self.proxy = AuthProxy(backend_port, self.direct_url, self.token)
        return self

    def _write_pid(self, pid: int):
        try:
            Path(self._pid_file).write_text(str(pid) + "\n", encoding="utf-8")
        except OSError:
            pass

    def _log_tail(self, n: int = 60) -> str:
        try:
            lines = Path(self.server_log).read_text(
                encoding="utf-8", errors="replace").splitlines()
            return "\n".join(lines[-n:])
        except OSError:
            return ""

    def _wait_health(self, base: str, timeout: float) -> bool:
        end = time.time() + timeout
        while time.time() < end:
            if self.proc is not None and self.proc.poll() is not None:
                return False
            try:
                status, body, _ = http_json(
                    base.rstrip("/") + "/api/health", timeout=1.5)
                if status == 200 and body.get("ok") is True:
                    return True
            except Exception:
                pass
            time.sleep(0.1)
        return False

    def api_url(self) -> str:
        return self.proxy.url if self.proxy else self.direct_url

    def env_vars(self, direct=False) -> dict:
        """子进程所需环境变量；direct=True 时 UVCAT_API 指向实例本身。"""
        env = os.environ.copy()
        env.update(build_server_env())
        env["UVCAT_API"] = self.direct_url if direct else self.api_url()
        env["UVCAT_TEST_DIRECT_API"] = self.direct_url
        env["UVCAT_TEST_DATA_DIR"] = str(self.data_dir)
        env["UVCAT_TEST_PORT"] = str(self.port)
        env["UVCAT_TEST_PID_FILE"] = self._pid_file
        env["UVCAT_PID"] = str(self._current_pid() or "")
        env["UVCAT_BIN"] = str(self.binary)
        env["UVCAT_WEB_ROOT"] = str(self.web_root)
        env["UVCAT_TEST_TOKEN"] = self.token
        env["UVCAT_DATA_DIR"] = str(self.data_dir)
        return env

    def _current_pid(self):
        pid = self._read_pid()
        if pid:
            return pid
        if self.proc and self.proc.poll() is None:
            return self.proc.pid
        return None

    def _read_pid(self):
        try:
            return int(Path(self._pid_file).read_text().strip().split()[0])
        except Exception:
            return None

    def stop(self):
        if self.proxy is not None:
            self.proxy.close()
            self.proxy = None
        # 脚本可能重启过临时实例：按 pid 文件终止当前实例
        pids = []
        pid = self._read_pid()
        if pid:
            pids.append(pid)
        if self.proc is not None and self.proc.poll() is None:
            if self.proc.pid not in pids:
                pids.append(self.proc.pid)
        for p in pids:
            try:
                os.killpg(p, signal.SIGTERM)
            except Exception:
                try:
                    os.kill(p, signal.SIGTERM)
                except Exception:
                    pass
        deadline = time.time() + 8.0
        while time.time() < deadline:
            alive = False
            for p in pids:
                try:
                    os.kill(p, 0)
                    alive = True
                except ProcessLookupError:
                    pass
                except PermissionError:
                    alive = True
            if not alive:
                break
            # 僵尸进程不算存活
            if self.proc is not None:
                self.proc.poll()
            time.sleep(0.1)
        for p in pids:
            try:
                os.killpg(p, signal.SIGKILL)
            except Exception:
                try:
                    os.kill(p, signal.SIGKILL)
                except Exception:
                    pass
        if self.proc is not None:
            try:
                self.proc.wait(timeout=2)
            except Exception:
                pass
        if self.data_dir:
            if self.keep:
                print("[UVCAT_TEST_KEEP] 保留临时目录: %s" % self.data_dir)
            else:
                shutil.rmtree(self.data_dir, ignore_errors=True)

    def __enter__(self):
        return self.start()

    def __exit__(self, exc_type, exc, tb):
        self.stop()
        return False


# ---------------------------------------------------------------------------
# 供旧脚本复用的托管重启辅助
# ---------------------------------------------------------------------------

def managed_active() -> bool:
    """当前是否由统一夹具托管（设置了临时实例直连地址与数据目录）。"""
    return bool(os.environ.get("UVCAT_TEST_DATA_DIR") and
                os.environ.get("UVCAT_TEST_PORT"))


def managed_data_dir(default=None) -> Path:
    d = os.environ.get("UVCAT_TEST_DATA_DIR")
    if d:
        return Path(d)
    return Path(default) if default is not None else ROOT / "build" / "data"


def managed_direct_api() -> str:
    return os.environ.get("UVCAT_TEST_DIRECT_API", "").rstrip("/")


def managed_direct_port() -> int:
    try:
        return int(os.environ.get("UVCAT_TEST_PORT", "0"))
    except ValueError:
        return 0


def managed_pid_file() -> str:
    return os.environ.get("UVCAT_TEST_PID_FILE", "")


def managed_server_pid():
    pf = managed_pid_file()
    if pf:
        try:
            return int(Path(pf).read_text().strip().split()[0])
        except Exception:
            pass
    env_pid = os.environ.get("UVCAT_PID", "").strip()
    if env_pid.isdigit():
        return int(env_pid)
    return None


def _pid_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    try:
        with open("/proc/%d/stat" % pid, "r", encoding="utf-8") as f:
            parts = f.read().split()
        if len(parts) > 2 and parts[2] == "Z":
            return False
    except OSError:
        pass
    return True


def stop_managed_server(timeout: float = 10.0):
    """只停止夹具托管的那一个临时实例，不碰其它 uvcat 进程。"""
    pid = managed_server_pid()
    if not pid:
        return
    try:
        os.killpg(pid, signal.SIGTERM)
    except Exception:
        try:
            os.kill(pid, signal.SIGTERM)
        except Exception:
            pass
    end = time.time() + timeout
    while time.time() < end and _pid_alive(pid):
        time.sleep(0.1)
    if _pid_alive(pid):
        try:
            os.killpg(pid, signal.SIGKILL)
        except Exception:
            try:
                os.kill(pid, signal.SIGKILL)
            except Exception:
                pass
        time.sleep(0.2)
    pf = managed_pid_file()
    if pf:
        try:
            os.unlink(pf)
        except OSError:
            pass


def start_managed_server(extra_args=None, wait: float = 15.0,
                         env_overrides: dict | None = None):
    """在夹具的临时端口 + 临时 data-dir 上重启临时实例。

    返回新进程 PID，失败返回 None。仅当 ``managed_active()`` 为真时可用；
    旧脚本在非托管模式下应回退到原有启动逻辑。
    """
    if not managed_active():
        return None
    stop_managed_server()
    data_dir = managed_data_dir()
    data_dir.mkdir(parents=True, exist_ok=True)
    port = managed_direct_port()
    if not port:
        return None
    binary = Path(os.environ.get("UVCAT_BIN") or DEFAULT_BIN)
    web_root = Path(os.environ.get("UVCAT_WEB_ROOT") or DEFAULT_WEB_ROOT)
    cmd = [
        str(binary),
        "--port", str(port),
        "--bind", "127.0.0.1",
        "--web-root", str(web_root),
        "--data-dir", str(data_dir),
    ] + list(extra_args or [])
    env = build_server_env(env_overrides)
    log_path = data_dir / "uvcat-test.log"
    with open(log_path, "ab") as log:
        proc = subprocess.Popen(
            cmd, cwd=str(binary.parent),
            stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
            start_new_session=True, env=env)
    pf = managed_pid_file()
    if pf:
        try:
            Path(pf).write_text(str(proc.pid) + "\n", encoding="utf-8")
        except OSError:
            pass
    os.environ["UVCAT_PID"] = str(proc.pid)
    direct = managed_direct_api() or ("http://127.0.0.1:%d" % port)
    end = time.time() + wait
    while time.time() < end:
        if proc.poll() is not None:
            return None
        try:
            st, body, _ = http_json(direct + "/api/health", timeout=1.5)
            if st == 200 and body.get("ok") is True:
                return proc.pid
        except Exception:
            pass
        time.sleep(0.12)
    return None


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _cmd_exec(args):
    cmd = list(args.cmd)
    if cmd and cmd[0] == "--":
        cmd = cmd[1:]
    if not cmd:
        print("用法: uvcat_test_env.py exec [--direct] [--] <command...>",
              file=sys.stderr)
        return 2
    env = UvcatTestEnv(start_proxy=not args.direct)
    try:
        env.start()
    except Exception as e:
        print("[uvcat_test_env] 启动临时实例失败: %s" % e, file=sys.stderr)
        return 3
    try:
        child_env = env.env_vars(direct=args.direct)
        if args.direct:
            # 直连模式也暴露临时目录/端口，便于调试与断言
            print("[uvcat_test_env] direct %s data=%s" % (
                env.direct_url, env.data_dir), file=sys.stderr)
        else:
            print("[uvcat_test_env] api=%s direct=%s data=%s" % (
                env.api_url(), env.direct_url, env.data_dir), file=sys.stderr)
        proc = subprocess.Popen(cmd, env=child_env)
        try:
            rc = proc.wait()
        except KeyboardInterrupt:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except Exception:
                proc.kill()
            rc = 130
        return rc
    finally:
        env.stop()


def _cmd_up(args):
    env = UvcatTestEnv(start_proxy=not args.direct,
                       data_dir=args.data_dir)
    env.start()
    state = {
        "supervisor_pid": os.getpid(),
        "api_url": env.env_vars(direct=args.direct)["UVCAT_API"],
        "proxy_url": env.proxy.url if env.proxy else "",
        "direct_url": env.direct_url,
        "data_dir": str(env.data_dir),
        "port": env.port,
        "pid": env._current_pid(),
        "pid_file": env._pid_file,
        "server_log": env.server_log,
        "token": env.token,
    }
    state_path = Path(args.state)
    state_path.write_text(json.dumps(state, ensure_ascii=False, indent=1),
                          encoding="utf-8")
    print(json.dumps(state, ensure_ascii=False))
    # 分离运行：由 down 终止；up 本身退出后代理会随进程结束，因此 up 模式
    # 保持本进程前台等候，适合在后台 shell 里运行。
    if args.hold:
        stop = threading.Event()

        def _sig(_signum, _frame):
            stop.set()
        signal.signal(signal.SIGTERM, _sig)
        signal.signal(signal.SIGINT, _sig)
        try:
            while not stop.is_set():
                if env.proc is not None and env.proc.poll() is not None:
                    break
                time.sleep(0.2)
        finally:
            env.stop()
    return 0


def _cmd_down(args):
    state_path = Path(args.state)
    try:
        state = json.loads(state_path.read_text(encoding="utf-8"))
    except Exception:
        return 0
    pids = []
    if state.get("supervisor_pid"):
        try:
            os.kill(int(state["supervisor_pid"]), signal.SIGTERM)
        except Exception:
            pass
    pid = state.get("pid")
    if pid:
        pids.append(int(pid))
    pf = state.get("pid_file")
    if pf:
        try:
            pids.append(int(Path(pf).read_text().strip().split()[0]))
        except Exception:
            pass
    for p in set(pids):
        try:
            os.killpg(p, signal.SIGTERM)
        except Exception:
            try:
                os.kill(p, signal.SIGTERM)
            except Exception:
                pass
    time.sleep(0.5)
    for p in set(pids):
        try:
            os.killpg(p, signal.SIGKILL)
        except Exception:
            try:
                os.kill(p, signal.SIGKILL)
            except Exception:
                pass
    if not _truthy(os.environ.get("UVCAT_TEST_KEEP")):
        d = state.get("data_dir")
        if d:
            shutil.rmtree(d, ignore_errors=True)
    else:
        print("[UVCAT_TEST_KEEP] 保留临时目录: %s" % state.get("data_dir"))
    try:
        state_path.unlink()
    except OSError:
        pass
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="uvcat 验收测试统一夹具")
    sub = ap.add_subparsers(dest="cmd", required=True)

    ex = sub.add_parser("exec", help="启动临时环境并运行一条命令")
    ex.add_argument("--direct", action="store_true",
                    help="UVCAT_API 指向临时实例本身（不经过认证代理）")
    ex.add_argument("cmd", nargs=argparse.REMAINDER)
    ex.set_defaults(func=_cmd_exec)

    up = sub.add_parser("up", help="启动临时环境并输出状态 JSON")
    up.add_argument("--state", required=True)
    up.add_argument("--direct", action="store_true")
    up.add_argument("--data-dir")
    up.add_argument("--hold", action="store_true",
                    help="前台保持运行，直到收到 SIGTERM 或 down 命令")
    up.set_defaults(func=_cmd_up)

    dn = sub.add_parser("down", help="按状态文件停止并清理临时环境")
    dn.add_argument("--state", required=True)
    dn.set_defaults(func=_cmd_down)

    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
