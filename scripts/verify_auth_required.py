#!/usr/bin/env python3
"""鉴权回归：未登录调用受保护 API 必须 401，仅公开白名单可匿名访问。

用法：UVCAT_API=http://127.0.0.1:8730 python3 scripts/verify_auth_required.py
不携带 token；适合对已启用登录的实例（默认 auth_enabled=true）运行。
"""
import json
import os
import sys
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730").rstrip("/")
TIMEOUT = float(os.environ.get("UVCAT_TIMEOUT", "5"))

passed = 0
failed = 0


def check(ok, label, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"PASS {label}" + (f" | {detail}" if detail else ""))
    else:
        failed += 1
        print(f"FAIL {label}" + (f" | {detail}" if detail else ""))


def req(method, path, body=None):
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    r = urllib.request.Request(API + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(r, timeout=TIMEOUT) as resp:
            return resp.status, resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")
    except Exception as e:  # connection refused 等
        return 0, str(e)


def main():
    ok = False
    try:
        st, body = req("GET", "/api/health")
        ok = st == 200
    except Exception:
        pass
    if not ok:
        print(f"FAIL 服务不可达: {API}")
        return 2

    # 1) 公开白名单：健康检查 / 当前身份 / 安全状态（仅配置信息）
    st, body = req("GET", "/api/health")
    check(st == 200, "GET /api/health 公开", f"HTTP {st}")

    st, body = req("GET", "/api/auth/me")
    try:
        me = json.loads(body)
    except Exception:
        me = {}
    check(st == 200 and me.get("authenticated") is False,
          "GET /api/auth/me 匿名返回 authenticated=false", f"HTTP {st} {body[:100]}")

    st, body = req("GET", "/api/security/status")
    try:
        ss = json.loads(body)
    except Exception:
        ss = {}
    check(st == 200 and ss.get("authenticated") is False and "auth_enabled" in ss,
          "GET /api/security/status 仅返回认证配置", f"HTTP {st} auth_enabled={ss.get('auth_enabled')}")
    check(ss.get("auth_enabled") is True, "认证默认开启 (auth_enabled=true)", str(ss.get("auth_enabled")))

    # 2) 静态前端入口公开（登录页需要）
    st, body = req("GET", "/")
    check(st == 200 and "<div id=\"app\"" in body or st == 200, "GET / 登录页公开", f"HTTP {st}")

    # 3) 受保护 API：无 token GET 全部 401
    protected_gets = [
        "/api/connections",
        "/api/jobs",
        "/api/uploads",
        "/api/storage/summary",
        "/api/storage/files",
        "/api/backup/list",
        "/api/backups",
        "/api/logs",
        "/api/audit",
        "/api/security/roles",
        "/api/security/users",
        "/api/api-keys",
        "/api/snippets",
        "/api/history",
        "/api/settings",
        "/api/server/settings",
    ]
    for p in protected_gets:
        st, body = req("GET", p)
        try:
            j = json.loads(body)
        except Exception:
            j = {}
        check(st == 401 and j.get("code") == "unauthorized",
              f"GET {p} 未登录 401", f"HTTP {st} code={j.get('code')}")

    # 4) 受保护 API：无 token POST 全部 401（含写入/删除/查询/任务/资源清理）
    protected_posts = [
        ("/api/query", {"connection_id": "local-mysql", "sql": "SELECT 1"}),
        ("/api/job/delete", {"id": "x"}),
        ("/api/storage/delete", {"path": "x"}),
        ("/api/backup/delete", {"id": "x"}),
        ("/api/upload/delete", {"id": "x"}),
        ("/api/connections", {"name": "x"}),
        ("/api/export", {"connection_id": "local-mysql"}),
        ("/api/backup", {"connection_id": "local-mysql"}),
        ("/api/security/users", {"username": "x"}),
        ("/api/__no_such_route__", {}),
    ]
    for p, payload in protected_posts:
        st, body = req("POST", p, payload)
        try:
            j = json.loads(body)
        except Exception:
            j = {}
        check(st == 401 and j.get("code") == "unauthorized",
              f"POST {p} 未登录 401", f"HTTP {st} code={j.get('code')}")

    # 5) MCP HTTP JSON-RPC：无 API Key 必须 401
    st, body = req("POST", "/mcp", {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
    try:
        mj = json.loads(body)
    except Exception:
        mj = {}
    err = mj.get("error") or {}
    check(st == 401 and err.get("code") == -32001,
          "POST /mcp 无 API Key 401", f"HTTP {st} error={err.get('code')} {str(err.get('message', ''))[:40]}")

    print(f"汇总: PASS {passed}  FAIL {failed}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
