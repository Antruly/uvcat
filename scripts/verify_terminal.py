#!/usr/bin/env python3
"""终端命令窗口验收（POST /api/terminal/exec 真实执行 + 权限 + 审计）

判据：
  1. 基本执行：stdout / stderr / exit_code / duration_ms / cwd 字段齐全且真实
     （echo + pwd，stderr 与 stdout 分离，cwd 为绝对路径）；
  2. 非零退出码与 stderr 原样返回，不伪造成功；
  3. 不存在的命令退出码 127、ok=false、stderr 非空；
  4. 空命令 / 缺 command / 非法 JSON / 非法 cwd / timeout_ms 越界 → 400；
  5. cwd 参数生效：在指定临时目录执行 pwd 返回该目录；
  6. 超时：sleep + timeout_ms 约 300ms 内返回 ok=false、code=timeout，
     进程被杀（exit_code 非 0），耗时有界；
  7. 权限：非管理员普通用户令牌 → 403 forbidden；无效令牌 → 401；
     管理员令牌与本地管理员（认证关闭时）→ 可执行；
  8. 审计：执行记录写入 GET /api/audit（action=terminal_exec），
     超长命令在审计字段中截断（<= 4000 字符）。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
"""
import json
import os
import shutil
import sys
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
PASS, FAIL = [], []
PID = os.getpid()
ADMIN_USER = "uv_term_admin_%d" % PID
REAL_USER = "uv_term_real_%d" % PID
PERM_USER = "uv_term_perm_%d" % PID
ROLE_USER = "uv_term_roleuser_%d" % PID
ROLE_NAME = "uv_term_role_%d" % PID
PASSWORD = "TermPass%d" % PID
TMP_CWD = "/tmp/uvcat_terminal_cwd_%d" % PID


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)) if detail else ""))
    return cond


_LOCAL_TOKEN = None


def _local_token():
    global _LOCAL_TOKEN
    if _LOCAL_TOKEN is not None:
        return _LOCAL_TOKEN
    req = urllib.request.Request(
        API + "/api/auth/local-login",
        data=b"{}",
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            _LOCAL_TOKEN = (json.loads(r.read().decode("utf-8", "replace")) or {}).get("token") or ""
    except Exception:
        _LOCAL_TOKEN = ""
    return _LOCAL_TOKEN


def _request(path, payload=None, method=None, timeout=30, headers=None):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
    h = {"Content-Type": "application/json; charset=utf-8"}
    if headers:
        h.update(headers)
    if path not in ("/api/health", "/api/auth/local-login", "/api/auth/login"):
        has_auth = any(k.lower() in ("authorization", "x-api-key", "x-uvcat-token")
                       for k in h)
        if not has_auth:
            tok = _local_token()
            if tok:
                h["Authorization"] = "Bearer " + tok
    req = urllib.request.Request(
        API + path, data=data, headers=h,
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        status = e.code
    except Exception as e:
        return 0, str(e), {"ok": False, "error": "%s: %s" % (type(e).__name__, e)}
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return status, raw, body


def post(path, payload, headers=None, timeout=30):
    return _request(path, payload, "POST", timeout=timeout, headers=headers)


def get(path, headers=None, timeout=30):
    return _request(path, None, "GET", timeout=timeout, headers=headers)


def exec_term(payload, headers=None, timeout=30):
    return post("/api/terminal/exec", payload, headers=headers, timeout=timeout)


def main():
    created_users = []
    created_role = ""
    try:
        print("\n[T1] 真实执行 echo / pwd")
        st, raw, r = exec_term(
            {"command": "echo hello-terminal; pwd"})
        out = r.get("stdout") or ""
        check("T1 HTTP 200 ok=true exit_code=0",
              st == 200 and r.get("ok") is True and r.get("exit_code") == 0,
              raw[:180])
        check("T1 stdout 含 hello-terminal 与 pwd 输出",
              "hello-terminal" in out and "\n/" in out, repr(out[:160]))
        check("T1 stderr 为空且 duration_ms/cwd 字段有效",
              r.get("stderr") == "" and isinstance(r.get("duration_ms"), int)
              and r.get("duration_ms") >= 0 and
              isinstance(r.get("cwd"), str) and
              r.get("cwd").startswith("/"), repr(r)[:200])

        print("\n[T2] stdout / stderr 分离与非零退出码")
        st, raw, r = exec_term(
            {"command": "printf 'out-line\\n'; printf 'err-line\\n' >&2; exit 7"})
        check("T2 非零退出码 7 原样返回 ok=false",
              st == 200 and r.get("ok") is False and r.get("exit_code") == 7,
              raw[:160])
        check("T2 stdout=out-line、stderr=err-line 互不混杂",
              r.get("stdout") == "out-line\n" and
              r.get("stderr") == "err-line\n",
              "stdout=%r stderr=%r" % (r.get("stdout"), r.get("stderr")))

        print("\n[T3] 不存在的命令")
        st, raw, r = exec_term({"command": "definitely_not_a_cmd_uvcat_xyz"})
        check("T3 exit_code=127、ok=false、stderr 非空",
              st == 200 and r.get("ok") is False and r.get("exit_code") == 127
              and bool((r.get("stderr") or "").strip()),
              raw[:200])

        print("\n[T4] 参数校验")
        st, raw, r = exec_term({"command": "   "})
        check("T4 空命令 → 400 empty_command",
              st == 400 and r.get("ok") is False and
              r.get("code") == "empty_command" and bool(r.get("error")),
              raw[:140])
        st, raw, r = post("/api/terminal/exec", {})
        check("T4 缺少 command → 400", st == 400 and r.get("ok") is False,
              raw[:140])
        st, raw, r = post("/api/terminal/exec", {"command": "pwd", "cwd": "/no/such/dir_uvcat"})
        check("T4 非法 cwd → 400 invalid_cwd",
              st == 400 and r.get("code") == "invalid_cwd", raw[:140])
        st, raw, r = exec_term({"command": "pwd", "timeout_ms": 0})
        check("T4 timeout_ms=0 → 400", st == 400 and r.get("ok") is False,
              raw[:140])
        st, raw, r = _request("/api/terminal/exec", None, "POST")
        check("T4 空请求体非法 JSON → 400", st == 400, raw[:140])

        print("\n[T5] cwd 参数")
        os.makedirs(TMP_CWD, exist_ok=True)
        st, raw, r = exec_term({"command": "pwd", "cwd": TMP_CWD})
        check("T5 cwd 生效且响应 cwd 一致",
              st == 200 and r.get("ok") is True and
              (r.get("stdout") or "").strip() == TMP_CWD and
              r.get("cwd") == TMP_CWD, raw[:180])

        print("\n[T6] 超时终止")
        t0 = time.perf_counter()
        st, raw, r = exec_term(
            {"command": "sleep 5", "timeout_ms": 300}, timeout=15)
        wall = time.perf_counter() - t0
        check("T6 超时返回 ok=false code=timeout 且很快返回",
              st == 200 and r.get("ok") is False and
              r.get("code") == "timeout" and wall < 3.0,
              "wall=%.2fs %s" % (wall, raw[:180]))
        check("T6 超时进程已被终止（exit_code 非 0）且 error 非空",
              isinstance(r.get("exit_code"), int) and r.get("exit_code") != 0
              and bool(r.get("error")), raw[:180])

        print("\n[T7] 权限校验")
        st, raw, r = post("/api/security/users", {
            "username": ADMIN_USER, "role": "admin",
            "password": PASSWORD, "enabled": True})
        admin_token = r.get("token") if r.get("ok") else ""
        if r.get("ok") and admin_token:
            created_users.append(ADMIN_USER)
        check("T7 创建临时管理员用户", bool(admin_token), raw[:160])
        st, raw, r = post("/api/security/users", {
            "username": REAL_USER, "role": "real",
            "password": PASSWORD, "enabled": True})
        real_token = r.get("token") if r.get("ok") else ""
        if r.get("ok") and real_token:
            created_users.append(REAL_USER)
        check("T7 创建临时普通用户", bool(real_token), raw[:160])

        st, raw, r = exec_term({"command": "echo nope"},
                               headers={"Authorization": "Bearer " + real_token})
        check("T7 非管理员普通用户 → 403 forbidden",
              st == 403 and r.get("ok") is False and
              r.get("code") == "forbidden" and
              "terminal.execute" in (r.get("error") or ""), raw[:180])
        st, raw, r = exec_term({"command": "echo nope"},
                               headers={"X-API-Key": "uvk_invalid_terminal_key"})
        check("T7 无效令牌 → 401 unauthorized",
              st == 401 and r.get("ok") is False, raw[:160])
        st, raw, r = exec_term({"command": "echo admin-ok"},
                               headers={"Authorization": "Bearer " + admin_token})
        check("T7 管理员令牌可执行",
              st == 200 and r.get("ok") is True and
              (r.get("stdout") or "").strip() == "admin-ok", raw[:160])

        print("\n[T7b] terminal.execute 注册与授予（角色 / 用户权限）")
        st, raw, r = get("/api/security/roles")
        all_perms = r.get("all_permissions") or []
        role_map = {x.get("role"): x for x in (r.get("roles") or [])}
        check("T7b all_permissions 含 terminal.execute 且无重复（含 system:storage）",
              st == 200 and "terminal.execute" in all_perms and
              "system:storage" in all_perms and
              len(all_perms) == len(set(all_perms)) and
              len(all_perms) >= 11, raw[:260])
        check("T7b 内置 admin 默认含 terminal.execute，real/masked 不含",
              "terminal.execute" in role_map.get("admin", {}).get("permissions", []) and
              "terminal.execute" not in role_map.get("real", {}).get("permissions", []) and
              "terminal.execute" not in role_map.get("masked", {}).get("permissions", []))

        st, raw, r = post("/api/security/roles", {
            "name": ROLE_NAME, "description": "终端授权角色",
            "permissions": ["terminal.execute"]})
        role_ok = st == 200 and r.get("ok") is True and r.get("created") is True and             (r.get("role") or {}).get("permissions") == ["terminal.execute"]
        if role_ok:
            created_role = ROLE_NAME
        check("T7b 创建带 terminal.execute 的自定义角色", role_ok, raw[:200])
        st, raw, r = post("/api/security/roles", {
            "name": ROLE_NAME, "description": "终端授权角色（修改）",
            "permissions": ["data:real", "terminal.execute"]})
        check("T7b 修改角色权限为 data:real + terminal.execute",
              st == 200 and r.get("ok") is True and
              (r.get("role") or {}).get("permissions") ==
              ["data:real", "terminal.execute"], raw[:200])
        st, raw, r = get("/api/security/roles")
        persisted = {x.get("role"): x for x in (r.get("roles") or [])}
        check("T7b 角色权限持久化并回读一致",
              st == 200 and
              persisted.get(ROLE_NAME, {}).get("permissions") ==
              ["data:real", "terminal.execute"])

        st, raw, r = post("/api/security/users", {
            "username": ROLE_USER, "role": ROLE_NAME,
            "password": PASSWORD, "enabled": True})
        role_token = r.get("token") if r.get("ok") else ""
        if r.get("ok") and role_token:
            created_users.append(ROLE_USER)
        check("T7b 创建使用该角色的用户", bool(role_token), raw[:160])
        st, raw, r = exec_term(
            {"command": "echo role-terminal-ok"},
            headers={"Authorization": "Bearer " + role_token})
        check("T7b 自定义角色授予后非 admin 可执行终端",
              st == 200 and r.get("ok") is True and r.get("exit_code") == 0 and
              (r.get("stdout") or "").strip() == "role-terminal-ok", raw[:180])

        st, raw, r = post("/api/security/users", {
            "username": PERM_USER, "role": "real",
            "permissions": ["terminal.execute"],
            "password": PASSWORD, "enabled": True})
        perm_token = r.get("token") if r.get("ok") else ""
        if r.get("ok") and perm_token:
            created_users.append(PERM_USER)
        check("T7b 创建带 permissions=[terminal.execute] 的用户",
              st == 200 and r.get("ok") is True and
              (r.get("user") or {}).get("permissions") == ["terminal.execute"],
              raw[:200])
        st, raw, r = exec_term(
            {"command": "echo user-perm-ok"},
            headers={"Authorization": "Bearer " + perm_token})
        check("T7b 用户级 terminal.execute 授权后可执行终端",
              st == 200 and r.get("ok") is True and r.get("exit_code") == 0 and
              (r.get("stdout") or "").strip() == "user-perm-ok", raw[:180])

        print("\n[T8] 审计日志")
        marker = "echo TERM_AUDIT_%d" % PID
        st, raw, r = exec_term(
            {"command": marker},
            headers={"Authorization": "Bearer " + admin_token})
        check("T8 审计用命令执行成功", st == 200 and r.get("ok") is True,
              raw[:120])
        st, raw, r = get("/api/audit?action=terminal_exec&limit=50",
                         headers={"Authorization": "Bearer " + admin_token})
        entries = r.get("entries") or []
        hit = [e for e in entries if e.get("sql") == marker]
        check("T8 审计记录存在且 actor/action/ok 正确",
              st == 200 and bool(hit) and hit[0].get("action") == "terminal_exec"
              and hit[0].get("ok") is True and
              hit[0].get("actor") == ADMIN_USER, raw[:200])

        long_cmd = "true #" + ("a" * 5000)
        st, raw, r = exec_term({"command": long_cmd})
        st2, raw2, r2 = get("/api/audit?action=terminal_exec&limit=10",
                            headers={"Authorization": "Bearer " + admin_token})
        hit2 = [e for e in (r2.get("entries") or [])
                if str(e.get("sql", "")).startswith("true #")]
        check("T8 超长命令在审计中截断（<=4000 字符）",
              st == 200 and r.get("ok") is True and bool(hit2) and
              len(hit2[0].get("sql", "")) <= 4000,
              "audit_len=%s" % (len(hit2[0].get("sql", "")) if hit2 else "none"))
    finally:
        for u in created_users:
            try:
                post("/api/security/users/delete", {"username": u})
            except Exception:
                pass
        if created_role:
            try:
                post("/api/security/roles/delete", {"name": created_role})
            except Exception:
                pass
        shutil.rmtree(TMP_CWD, ignore_errors=True)

    print("\n" + "=" * 66)
    print("PASS %d  FAIL %d" % (len(PASS), len(FAIL)))
    if FAIL:
        print("失败项:")
        for f in FAIL:
            print("  ✗", f)
    else:
        print("全部通过")
    print("=" * 66)
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
