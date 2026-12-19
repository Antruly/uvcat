#!/usr/bin/env python3
"""本机登录页 / 本地 local 直接登录 / 防锁死校验探针。

判据：
  1. 未登录请求一律 401（含 auth_enabled=false），只有公开接口可匿名访问；
  2. GET /api/auth/me、/api/security/status、/api/security/config 返回
     local_login_enabled / is_local_request / authenticated；
  3. POST /api/auth/local-login：仅本机回环 + local_login_enabled=true 时签发
     local/admin token；审计记录 login（detail=local）；关闭后返回 403
     local_login_disabled，旧 local token 立即失效；
  4. 防锁死：
     - local_login_enabled=true 且无启用管理员时，关闭 local 登录被 400 拒绝且配置不变；
     - local 登录开启时允许删除最后一个用户/管理员；
     - local 登录关闭时，删除、禁用、降权最后一个具备管理权限（role=admin 或
       effective_permissions 含 security:manage）的用户被 400 拒绝，数据保持不变；
     - 修改角色权限去掉 security:manage 导致 0 个管理用户时被 400 拒绝；
     - 重新开启 local 登录后恢复允许；
  5. X-Forwarded-For 伪造头不影响本机判定（真实 peer IP 为准）。

只依赖标准库；默认连 UVCAT_API（http://127.0.0.1:8730）。建议在独立临时实例
（空数据目录）上运行。
"""
import json
import os
import sys
import time
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
PID = os.getpid()
ADMIN_USER = "uv_ll_admin_%d" % PID
MANAGER_USER = "uv_ll_mgr_%d" % PID
ROLE_USER = "uv_ll_roleuser_%d" % PID
ROLE_NAME = "uv_ll_role_%d" % PID
PASSWORD = "LocalLogin%d" % PID

PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)) if detail else ""))
    return bool(cond)


def request(path, payload=None, method=None, token=None, timeout=30,
            headers=None, base=None):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
    h = {"Content-Type": "application/json; charset=utf-8"}
    if headers:
        h.update(headers)
    if token:
        h["Authorization"] = "Bearer " + token
    req = urllib.request.Request(
        (base or API) + path, data=data, headers=h,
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


def post(path, payload=None, token=None, headers=None):
    return request(path, payload if payload is not None else {}, "POST",
                   token=token, headers=headers)


def get(path, token=None):
    return request(path, None, "GET", token=token)


def main():
    local_tok = ""
    admin_tok = ""
    mgr_tok = ""
    role_tok = ""
    created_users = []
    created_roles = []
    try:
        print("\n[P1] 公开接口与登录门槛")
        st, raw, r = get("/api/health")
        check("P1 /api/health 匿名可访问", st == 200 and r.get("ok") is True,
              "HTTP %s %s" % (st, raw[:160]))
        st, raw, r = get("/api/auth/me")
        check("P1 /api/auth/me 匿名返回登录配置",
              st == 200 and r.get("ok") is True and
              r.get("authenticated") is False and
              isinstance(r.get("local_login_enabled"), bool) and
              r.get("is_local_request") is True and
              isinstance(r.get("auth_enabled"), bool), raw[:240])
        check("P1 /api/auth/me 默认 local_login_enabled=true",
              r.get("local_login_enabled") is True, raw[:180])
        st, raw, r = get("/api/security/status")
        check("P1 /api/security/status 匿名可读配置且未认证",
              st == 200 and r.get("authenticated") is False and
              r.get("local_login_enabled") is True and
              r.get("is_local_request") is True, raw[:240])
        st, raw, r = post("/api/query", {"connection_id": "nope",
                                         "sql": "SELECT 1"})
        check("P1 未登录访问 /api/query → 401",
              st == 401 and r.get("ok") is False, raw[:180])
        st, raw, r = post("/api/query", {"connection_id": "nope",
                                         "sql": "SELECT 1"}, token="bad-token")
        check("P1 无效 token 访问 → 401",
              st == 401 and r.get("ok") is False, raw[:180])
        st, raw, r = get("/api/security/users")
        check("P1 未登录访问 /api/security/users → 401",
              st == 401 and r.get("ok") is False, raw[:180])

        print("\n[P2] 本地 local 直接登录（回环 + 开关）")
        st, raw, r = post("/api/auth/local-login",
                          headers={"X-Forwarded-For": "203.0.113.9"})
        local_tok = r.get("token") or ""
        check("P2 本机回环 local-login 成功（忽略 X-Forwarded-For）",
              st == 200 and r.get("ok") is True and bool(local_tok) and
              (r.get("user") or {}).get("username") == "local" and
              (r.get("user") or {}).get("role") == "admin" and
              "security:manage" in ((r.get("user") or {}).get("permissions") or []) and
              r.get("auth_enabled") is True, raw[:260])
        st, raw, r = get("/api/security/status", token=local_tok)
        check("P2 local token 认证为 local/admin",
              st == 200 and r.get("authenticated") is True and
              (r.get("user") or {}).get("username") == "local" and
              (r.get("user") or {}).get("role") == "admin", raw[:240])
        st, raw, r = get("/api/security/config", token=local_tok)
        check("P2 GET /api/security/config 返回 local_login_enabled",
              st == 200 and r.get("local_login_enabled") is True and
              (r.get("config") or {}).get("local_login_enabled") is True,
              raw[:240])
        st, raw, r = get("/api/audit?action=login&limit=50", token=local_tok)
        hits = [e for e in (r.get("entries") or [])
                if e.get("action") == "login" and e.get("actor") == "local"
                and e.get("detail") == "local"]
        check("P2 local-login 写入审计 login（local）",
              st == 200 and bool(hits), raw[:240])
        # auth_enabled=false 也必须登录
        st, raw, r = post("/api/security/config", {"auth_enabled": False},
                          token=local_tok)
        check("P2 POST /api/security/config 接受 auth_enabled=false",
              st == 200 and r.get("ok") is True, raw[:180])
        st, raw, r = post("/api/query", {"connection_id": "nope",
                                         "sql": "SELECT 1"})
        check("P2 auth_enabled=false 时未登录仍 401",
              st == 401 and r.get("ok") is False, raw[:180])
        st, raw, r = post("/api/security/config", {"auth_enabled": True},
                          token=local_tok)
        check("P2 恢复 auth_enabled=true", st == 200 and r.get("ok") is True,
              raw[:180])

        print("\n[P3] 初始用户与关闭本地登录的防锁死")
        st, raw, r = get("/api/security/users", token=local_tok)
        users0 = r.get("users") or []
        check("P3 独立临时实例初始无用户", st == 200 and len(users0) == 0,
              "count=%d" % len(users0))
        st, raw, r = post("/api/security/users", {
            "username": "local", "role": "admin", "password": PASSWORD},
            token=local_tok)
        check("P3 内置账号 local 不可创建/覆盖 → 400",
              st == 400 and r.get("ok") is False, raw[:200])
        st, raw, r = post("/api/security/users/delete",
                          {"username": "local"}, token=local_tok)
        check("P3 内置账号 local 不可删除 → 400",
              st == 400 and r.get("ok") is False, raw[:200])
        st, raw, r = post("/api/security/config",
                          {"local_login_enabled": False}, token=local_tok)
        check("P3 无启用管理用户时关闭 local 登录 → 400 且提示明确",
              st == 400 and r.get("ok") is False and
              "关闭本地 local 登录前" in (r.get("error") or "") and
              "管理权限" in (r.get("error") or ""), raw[:240])
        st, raw, r = get("/api/security/config", token=local_tok)
        check("P3 拒绝后配置仍为 local_login_enabled=true",
              st == 200 and r.get("local_login_enabled") is True, raw[:200])

        print("\n[P4] local 登录开启时允许删除最后一个用户/管理员")
        st, raw, r = post("/api/security/users", {
            "username": ADMIN_USER, "role": "admin", "password": PASSWORD,
            "enabled": True}, token=local_tok)
        admin_tok = r.get("token") or ""
        if r.get("ok"):
            created_users.append(ADMIN_USER)
        check("P4 创建 admin 用户", st == 200 and r.get("ok") is True and
              bool(admin_tok), raw[:200])
        st, raw, r = post("/api/security/users/delete",
                          {"username": ADMIN_USER}, token=local_tok)
        check("P4 local 登录开启时允许删除最后一个管理员",
              st == 200 and r.get("ok") is True and r.get("removed") is True,
              raw[:200])
        if r.get("ok") and r.get("removed"):
            created_users = [u for u in created_users if u != ADMIN_USER]
            admin_tok = ""
        st, raw, r = post("/api/security/users", {
            "username": ADMIN_USER, "role": "admin", "password": PASSWORD,
            "enabled": True}, token=local_tok)
        admin_tok = r.get("token") or ""
        if r.get("ok") and ADMIN_USER not in created_users:
            created_users.append(ADMIN_USER)
        check("P4 重新创建 admin 用户", st == 200 and r.get("ok") is True and
              bool(admin_tok), raw[:200])

        print("\n[P5] 关闭 local 登录后拒绝删除/禁用/降权最后一个管理用户")
        st, raw, r = post("/api/security/config",
                          {"local_login_enabled": False}, token=local_tok)
        check("P5 local 登录关闭成功（已有启用管理员）",
              st == 200 and r.get("ok") is True and
              (r.get("config") or {}).get("local_login_enabled") is False and
              r.get("local_login_enabled") is False,
              raw[:220])
        st, raw, r = post("/api/auth/local-login")
        check("P5 local 登录关闭后 local-login → 403 local_login_disabled",
              st == 403 and r.get("code") == "local_login_disabled", raw[:200])
        st, raw, r = get("/api/security/status", token=local_tok)
        check("P5 关闭后旧 local token 立即失效",
              st == 200 and r.get("authenticated") is False, raw[:200])
        st, raw, r = post("/api/security/config", {"auth_enabled": True},
                          token=local_tok)
        check("P5 旧 local token 访问受保护写接口 → 401",
              st == 401 and r.get("ok") is False, raw[:180])
        st, raw, r = post("/api/security/users", {
            "username": ADMIN_USER, "enabled": False}, token=admin_tok)
        check("P5 禁用最后一个 admin → 400 防锁死",
              st == 400 and r.get("ok") is False and
              "管理权限" in (r.get("error") or ""), raw[:220])
        st, raw, r = get("/api/security/users", token=admin_tok)
        u = [x for x in (r.get("users") or []) if x.get("username") == ADMIN_USER]
        check("P5 防锁死拒绝后用户仍启用",
              st == 200 and bool(u) and u[0].get("enabled") is True, raw[:200])
        st, raw, r = post("/api/security/users", {
            "username": ADMIN_USER, "role": "real"}, token=admin_tok)
        check("P5 降权最后一个 admin → 400 防锁死",
              st == 400 and r.get("ok") is False, raw[:220])
        st, raw, r = get("/api/security/users", token=admin_tok)
        u = [x for x in (r.get("users") or []) if x.get("username") == ADMIN_USER]
        check("P5 防锁死拒绝后角色仍为 admin",
              st == 200 and bool(u) and u[0].get("role") == "admin", raw[:200])
        st, raw, r = post("/api/security/users/delete",
                          {"username": ADMIN_USER}, token=admin_tok)
        check("P5 删除最后一个 admin → 400 防锁死",
              st == 400 and r.get("ok") is False, raw[:220])
        st, raw, r = get("/api/security/users", token=admin_tok)
        names = [x.get("username") for x in (r.get("users") or [])]
        check("P5 防锁死拒绝后用户仍存在", ADMIN_USER in names, str(names))

        print("\n[P6] security:manage 自定义权限用户的防锁死")
        st, raw, r = post("/api/security/users", {
            "username": MANAGER_USER, "role": "real",
            "permissions": ["data:real", "security:manage"],
            "password": PASSWORD, "enabled": True}, token=admin_tok)
        mgr_tok = r.get("token") or ""
        if r.get("ok") and MANAGER_USER not in created_users:
            created_users.append(MANAGER_USER)
        check("P6 创建带 security:manage 的 real 用户",
              st == 200 and r.get("ok") is True and
              "security:manage" in ((r.get("user") or {}).get("permissions") or []),
              raw[:220])
        st, raw, r = post("/api/security/users/delete",
                          {"username": ADMIN_USER}, token=admin_tok)
        check("P6 另有 security:manage 用户时允许删除 admin",
              st == 200 and r.get("ok") is True and r.get("removed") is True,
              raw[:200])
        if r.get("ok") and r.get("removed"):
            created_users = [u for u in created_users if u != ADMIN_USER]
            admin_tok = ""
        st, raw, r = post("/api/security/users", {
            "username": MANAGER_USER, "permissions": ["data:real"]},
            token=mgr_tok)
        check("P6 移除最后一个管理用户的 security:manage → 400",
              st == 400 and r.get("ok") is False and
              "管理权限" in (r.get("error") or ""), raw[:220])
        st, raw, r = get("/api/security/users", token=mgr_tok)
        u = [x for x in (r.get("users") or []) if x.get("username") == MANAGER_USER]
        check("P6 拒绝后仍保留 security:manage",
              st == 200 and bool(u) and
              "security:manage" in (u[0].get("permissions") or []), raw[:200])
        st, raw, r = post("/api/security/users/delete",
                          {"username": MANAGER_USER}, token=mgr_tok)
        check("P6 删除最后一个管理用户 → 400", st == 400 and r.get("ok") is False,
              raw[:200])

        print("\n[P7] 角色权限去掉 security:manage 的防锁死")
        st, raw, r = post("/api/security/roles", {
            "name": ROLE_NAME, "description": "probe",
            "permissions": ["data:real", "security:manage"]}, token=mgr_tok)
        created_roles.append(ROLE_NAME)
        check("P7 创建带 security:manage 的自定义角色",
              st == 200 and r.get("ok") is True, raw[:200])
        st, raw, r = post("/api/security/users", {
            "username": ROLE_USER, "role": ROLE_NAME,
            "password": PASSWORD, "enabled": True}, token=mgr_tok)
        role_tok = r.get("token") or ""
        if r.get("ok") and ROLE_USER not in created_users:
            created_users.append(ROLE_USER)
        check("P7 创建使用自定义角色的用户",
              st == 200 and r.get("ok") is True and bool(role_tok), raw[:200])
        st, raw, r = post("/api/security/users/delete",
                          {"username": MANAGER_USER}, token=mgr_tok)
        check("P7 删除前一个管理用户（角色用户仍在）",
              st == 200 and r.get("ok") is True and r.get("removed") is True,
              raw[:200])
        if r.get("ok") and r.get("removed"):
            created_users = [u for u in created_users if u != MANAGER_USER]
            mgr_tok = ""
        st, raw, r = post("/api/security/roles", {
            "name": ROLE_NAME, "description": "probe",
            "permissions": ["data:real"]}, token=role_tok)
        check("P7 角色权限去掉 security:manage → 400 防锁死",
              st == 400 and r.get("ok") is False and
              "管理权限" in (r.get("error") or ""), raw[:220])
        st, raw, r = get("/api/security/roles", token=role_tok)
        role_map = {x.get("role"): x for x in (r.get("roles") or [])}
        check("P7 拒绝后角色仍保留 security:manage",
              st == 200 and "security:manage" in
              (role_map.get(ROLE_NAME, {}).get("permissions") or []), raw[:200])
        st, raw, r = post("/api/security/users", {
            "username": ROLE_USER, "role": "real"}, token=role_tok)
        check("P7 角色用户切换为 real（失去管理权限）→ 400",
              st == 400 and r.get("ok") is False, raw[:220])
        st, raw, r = post("/api/security/users", {
            "username": ROLE_USER, "enabled": False}, token=role_tok)
        check("P7 禁用最后一个管理用户 → 400", st == 400 and r.get("ok") is False,
              raw[:220])
        st, raw, r = post("/api/security/users/delete",
                          {"username": ROLE_USER}, token=role_tok)
        check("P7 删除最后一个管理用户 → 400", st == 400 and r.get("ok") is False,
              raw[:220])

        print("\n[P8] 重新开启 local 登录后恢复允许")
        st, raw, r = post("/api/security/config",
                          {"local_login_enabled": True}, token=role_tok)
        check("P8 重新开启 local 登录成功",
              st == 200 and r.get("ok") is True and
              (r.get("config") or {}).get("local_login_enabled") is True,
              raw[:220])
        st, raw, r = post("/api/auth/local-login")
        local_tok = r.get("token") or ""
        check("P8 local 登录恢复可用",
              st == 200 and r.get("ok") is True and bool(local_tok), raw[:180])
        st, raw, r = post("/api/security/users/delete",
                          {"username": ROLE_USER}, token=local_tok)
        check("P8 local 登录开启时允许删除最后一个管理用户",
              st == 200 and r.get("ok") is True and r.get("removed") is True,
              raw[:200])
        if r.get("ok") and r.get("removed"):
            created_users = [u for u in created_users if u != ROLE_USER]
            role_tok = ""
        st, raw, r = post("/api/security/roles/delete",
                          {"name": ROLE_NAME}, token=local_tok)
        check("P8 删除探针角色", st == 200 and r.get("ok") is True, raw[:200])
        if r.get("ok"):
            created_roles = [x for x in created_roles if x != ROLE_NAME]

        print("\n[P9] 清理后再次确认无管理员时禁止关闭 local 登录")
        st, raw, r = get("/api/security/users", token=local_tok)
        users = r.get("users") or []
        check("P9 用户已全部清理", st == 200 and len(users) == 0,
              str([x.get("username") for x in users]))
        st, raw, r = post("/api/security/config",
                          {"local_login_enabled": False}, token=local_tok)
        check("P9 无管理用户时关闭 local 登录被拒且配置不变",
              st == 400 and "管理权限" in (r.get("error") or ""), raw[:220])
        st, raw, r = get("/api/security/config", token=local_tok)
        check("P9 local_login_enabled 仍为 true",
              st == 200 and r.get("local_login_enabled") is True, raw[:180])
    finally:
        # 尽力恢复：确保 local 登录开启并清理探针数据
        try:
            tok = local_tok or admin_tok or mgr_tok or role_tok
            if tok:
                post("/api/security/config", {"local_login_enabled": True},
                     token=tok)
            st, _, r = post("/api/auth/local-login")
            if r.get("ok") and r.get("token"):
                tok = r["token"]
            for u in created_users:
                post("/api/security/users/delete", {"username": u}, token=tok)
            for rn in created_roles:
                post("/api/security/roles/delete", {"name": rn}, token=tok)
        except Exception as e:
            print("  [WARN] cleanup:", e)

    print("\n" + "=" * 66)
    print("PASS %d  FAIL %d" % (len(PASS), len(FAIL)))
    if FAIL:
        print("失败用例:", FAIL)
        sys.exit(1)


if __name__ == "__main__":
    main()
