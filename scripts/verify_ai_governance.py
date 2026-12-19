#!/usr/bin/env python3
"""MCP AI 接口 / API Key / 危险命令拦截 / 审批 / 审计回放 / Skills 验收

判据：
  1. API Key 管理：创建/列表/轮换/删除、权限校验、连接/Schema 范围限制、
     过期失效、本地 api_keys.json 0600；无效/过期 key 401。
  2. MCP HTTP JSON-RPC：initialize / tools/list / tools/call / resources/list /
     resources/read / notifications；工具按 API Key 权限执行；只读/脱敏 Key 行为；
     越权连接/写 SQL 拒绝。
  3. 危险命令拦截：DROP DATABASE、无 WHERE DELETE/UPDATE、TRUNCATE、系统设置
     可配置启用/关闭，覆盖 SQL 与 object/op、set_variable、MCP 查询。
  4. 审批流：MCP 提交申请（approval:request）、管理员列表/通过/驳回/执行；
     通过后执行指定 SQL 并写审计；未授权申请 403；状态机校验。
  5. 审计模块：query/mcp_query/guard_blocked/approval_*/login 落盘 audit.jsonl
     0600，过滤/翻页；/api/audit/replay 历史回放（含脱敏与权限）。
  6. Skills：官方技能目录/下载 SKILL.md/安装到本地/启用禁用/自定义上传/删除，
     MCP resources 暴露已安装启用技能，tools 读取技能内容。
  7. 测试结束恢复配置并清理本地文件/用户/API Key/模板/测试库。

只依赖标准库；服务需已启动（UVCAT_API 可覆盖端口）。
"""
from verify_creds import cred as _vc
import json
import os as _uvc_os
import re
import sys
import urllib.error
import urllib.request

API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
ROOT_PASS = _uvc_os.environ.get("UVDB_MYSQL_ROOT_PASS",
                                _vc("UVDB_MYSQL_ROOT_PASS"))
ROOT_MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root", "password": ROOT_PASS, "database": "mysql"}
DB_NAME = "uv_ai_db"
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "root", "password": ROOT_PASS, "database": DB_NAME}
TEMPLATE = "uv_ai_tmpl"
PASS, FAIL = [], []
SECRETS = [ROOT_PASS]


def mask_s(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask_s(detail)}" if detail else ""))
    return cond


_LOCAL_TOKEN = None


def _local_token():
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


def request(path, payload=None, token=None, method="POST", timeout=90,
            raw=False, api_key=None):
    data = None
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    if (token is None and not api_key and
            path not in ("/api/auth/local-login", "/api/auth/login") and
            not path.startswith("/mcp")):
        token = _local_token()
    req = urllib.request.Request(API + path, data=data,
                                 headers={"Content-Type": "application/json"},
                                 method=method)
    if token:
        req.add_header("Authorization", "Bearer " + token)
    if api_key:
        req.add_header("X-API-Key", api_key)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            body = r.read()
            status = r.status
    except urllib.error.HTTPError as e:
        body = e.read()
        status = e.code
    except Exception as e:
        return 0, str(e).encode(), {"ok": False, "error": str(e)}
    if raw:
        return status, body, None
    try:
        decoded = body.decode("utf-8", "replace")
        return status, decoded.encode(), json.loads(decoded)
    except Exception:
        return status, body, {"ok": False, "error": "非 JSON 响应: " +
                             body[:200].decode("utf-8", "replace")}


def post(path, payload=None, token=None, timeout=90, raw=False, api_key=None):
    return request(path, payload, token=token, method="POST", timeout=timeout,
                   raw=raw, api_key=api_key)


def get(path, token=None, timeout=30, raw=False, api_key=None):
    return request(path, None, token=token, method="GET", timeout=timeout,
                   raw=raw, api_key=api_key)


def q(cid, sql, token=None):
    return post("/api/query", {"connection_id": cid, "sql": sql}, token=token)[2]


def rows(cid, sql, token=None):
    r = q(cid, sql, token=token)
    if not r.get("ok"):
        return []
    return [[None if v == "\\N" else v for v in row]
            for row in r.get("rows") or []]


def mcp(key, method, params=None, req_id=1, notify=False):
    payload = {"jsonrpc": "2.0", "method": method}
    if params is not None:
        payload["params"] = params
    if not notify:
        payload["id"] = req_id
    st, raw, body = post("/mcp", payload, api_key=key)
    return st, raw, body


def tool_call(key, name, args=None, req_id=10):
    st, raw, body = mcp(key, "tools/call", {"name": name, "arguments": args or {}},
                        req_id=req_id)
    result = None
    parsed = None
    if isinstance(body, dict) and "result" in body:
        result = body["result"]
        text = ""
        try:
            text = (result.get("content") or [{}])[0].get("text", "")
            parsed = json.loads(text)
        except Exception:
            parsed = {"text": text}
        return st, body, result, parsed
    return st, body, None, None


CLEANUP = {
    "keys": ["ai-real", "ai-masked", "ai-appr", "ai-admin", "ai-wrongconn",
             "ai-schema", "ai-expired"],
    "users": ["admin1", "apikey_user"],
    "skills": ["my-skill"],
    "auth_token": None,
    "cid": None,
    "admin_cid": None,
}


def cleanup():
    tok = CLEANUP.get("auth_token")
    try:
        # 先关认证（此步可用管理员令牌），之后用本地管理员清理，避免删除用户后令牌失效
        post("/api/security/config", {
            "auth_enabled": False, "privacy_mode": False,
            "active_template": "", "guard_enabled": False}, token=tok)
        tok = None
        for name in CLEANUP["keys"]:
            post("/api/api-keys/delete", {"name": name})
        for u in CLEANUP["users"]:
            post("/api/security/users/delete", {"username": u})
        post("/api/mask/templates/delete", {"name": TEMPLATE})
        for sk in ("uvcat-db-query", "uvcat-schema-explore"):
            post("/api/skills/delete", {"name": sk})
        for sk in CLEANUP["skills"]:
            post("/api/skills/delete", {"name": sk})
        if CLEANUP.get("cid"):
            post("/api/disconnect", {"connection_id": CLEANUP["cid"]})
        if CLEANUP.get("admin_cid"):
            post("/api/query", {"connection_id": CLEANUP["admin_cid"],
                                "sql": "DROP DATABASE IF EXISTS `" + DB_NAME + "`"})
            post("/api/disconnect", {"connection_id": CLEANUP["admin_cid"]})
        post("/api/audit/clear", {})
    except Exception as e:
        print("  [WARN] cleanup:", e)

print("=" * 66)
print("MCP / API Key / 危险拦截 / 审批 / 审计回放 / Skills 验收")
print("=" * 66)
try:
    print("\n[A0] 准备库表 / 模板")
    c0 = post("/api/connect", ROOT_MYSQL)[2]
    if not check("A0 连接 MySQL(root)", c0.get("ok") is True, str(c0)[:160]):
        raise SystemExit(1)
    admin_cid = c0["connection_id"]
    CLEANUP["admin_cid"] = admin_cid
    q(admin_cid, "DROP DATABASE IF EXISTS `" + DB_NAME + "`")
    r = q(admin_cid, "CREATE DATABASE `" + DB_NAME + "` CHARACTER SET utf8mb4 "
                     "COLLATE utf8mb4_0900_ai_ci")
    check("A0 创建独立库", r.get("ok") is True, str(r)[:120])
    c1 = post("/api/connect", MYSQL)[2]
    check("A0 连接测试库", c1.get("ok") is True, str(c1)[:120])
    cid = c1["connection_id"]
    CLEANUP["cid"] = cid
    q(cid, "CREATE TABLE users (id INT PRIMARY KEY, user_name VARCHAR(64) "
           "COMMENT '用户姓名', phone VARCHAR(32) COMMENT '手机号码', "
           "idcard VARCHAR(32) COMMENT '身份证号', note VARCHAR(255) COMMENT '备注')")
    q(cid, "INSERT INTO users VALUES "
           "(1,'张三','13396639333','332529197312027430','初始备注'),"
           "(2,'李四','13912345678','332525198912230933','保留行')")
    q(cid, "CREATE TABLE guard_t (id INT PRIMARY KEY, v VARCHAR(20))")
    q(cid, "INSERT INTO guard_t VALUES (1,'a'),(2,'b')")
    q(cid, "CREATE TABLE approval_t (id INT PRIMARY KEY, v VARCHAR(20))")
    q(cid, "INSERT INTO approval_t VALUES (1,'x'),(2,'y')")
    check("A0 建表插数据",
          rows(cid, "SELECT COUNT(*) FROM users") == [["2"]])
    # 模板：扫描+保存+激活（privacy 先保持关闭，masked key 仍强制脱敏）
    st, raw, r = post("/api/mask/templates/scan", {
        "connection_id": cid, "schema": DB_NAME, "tables": ["users"],
        "name": TEMPLATE, "save": True, "activate": True})
    check("A0 扫描保存并激活模板",
          r.get("ok") is True and r.get("saved") is True, raw[:160])

    print("\n[A1] API Key 管理")
    st, raw, r = post("/api/api-keys", {
        "name": "ai-real", "permissions": ["data:real"],
        "allowed_connections": [cid]})
    real_key = r.get("key", "")
    check("A1 创建 ai-real API Key",
          st == 200 and r.get("ok") is True and r.get("created") is True and
          real_key.startswith("uvk_") and len(real_key) > 40, raw[:200])
    st, raw, r = post("/api/api-keys", {
        "name": "ai-masked", "permissions": [], "allowed_connections": [cid]})
    masked_key = r.get("key", "")
    check("A1 创建 ai-masked API Key", r.get("ok") is True and masked_key, raw[:160])
    st, raw, r = post("/api/api-keys", {
        "name": "ai-appr", "permissions": ["data:real", "approval:request"],
        "allowed_connections": [cid]})
    appr_key = r.get("key", "")
    check("A1 创建 ai-appr API Key（含 approval:request）",
          r.get("ok") is True and appr_key, raw[:160])
    st, raw, r = post("/api/api-keys", {
        "name": "ai-admin",
        "permissions": ["data:real", "data:edit", "ddl:create", "ddl:alter",
                        "ddl:drop", "ddl:maintenance", "approval:request"],
        "allowed_connections": [cid]})
    admin_key = r.get("key", "")
    check("A1 创建 ai-admin API Key", r.get("ok") is True and admin_key, raw[:160])
    st, raw, r = post("/api/api-keys", {
        "name": "ai-wrongconn", "permissions": ["data:real"],
        "allowed_connections": ["no-such-conn"]})
    wrong_key = r.get("key", "")
    check("A1 创建连接受限 Key", r.get("ok") is True and wrong_key, raw[:160])
    st, raw, r = post("/api/api-keys", {
        "name": "ai-schema", "permissions": ["data:real"],
        "allowed_connections": [cid], "allowed_schemas": ["other_db"]})
    schema_key = r.get("key", "")
    check("A1 创建 Schema 受限 Key", r.get("ok") is True and schema_key, raw[:160])
    st, raw, r = post("/api/api-keys", {
        "name": "ai-expired", "permissions": ["data:real"],
        "allowed_connections": [cid], "expires_at_ms": 1})
    expired_key = r.get("key", "")
    check("A1 创建已过期 Key", r.get("ok") is True and expired_key, raw[:160])
    st, raw, r = post("/api/api-keys", {
        "name": "bad-key", "permissions": ["security:manage"]})
    check("A1 API Key 不可授予 security:manage → 400",
          st == 400 and r.get("ok") is False, raw[:160])
    st, raw, r = get("/api/api-keys")
    found_real = [k for k in r.get("keys") or [] if k.get("name") == "ai-real"]
    check("A1 Key 列表不返回明文密钥",
          r.get("ok") is True and found_real and
          "key" not in found_real[0] and found_real[0].get("key_prefix", "").startswith("uvk_"),
          str(found_real[:1])[:200])
    ak_store = r.get("storage", "")
    if ak_store and _uvc_os.path.exists(ak_store):
        check("A1 api_keys.json 权限 0600",
              oct(_uvc_os.stat(ak_store).st_mode & 0o777) == "0o600")
    # 轮换 ai-real 后旧 key 失效、新 key 可用
    st, raw, r = post("/api/api-keys/rotate", {"name": "ai-real"})
    real_key2 = r.get("key", "")
    check("A1 轮换 ai-real key", r.get("ok") is True and real_key2 and
          real_key2 != real_key, raw[:160])
    st, raw, r = post("/api/query", {"connection_id": cid, "sql": "SELECT 1"},
                      api_key=real_key)
    check("A1 轮换后旧 Key → 401", st == 401, raw[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid,
        "sql": "SELECT user_name,phone FROM users WHERE id=1"}, api_key=real_key2)
    check("A1 新 Key 可访问允许的连接",
          st == 200 and r.get("ok") is True and
          r["rows"][0] == ["张三", "13396639333"], raw[:200])
    st, raw, r = post("/api/query", {
        "connection_id": cid, "sql": "SELECT user_name,phone FROM users WHERE id=1"},
        api_key=masked_key)
    check("A1 无 data:real 的 Key 查询自动脱敏",
          r.get("ok") is True and r["rows"][0][0] != "张三" and
          r["rows"][0][1] != "13396639333", str(r.get("rows"))[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid, "sql": "SELECT 1"}, api_key=wrong_key)
    check("A1 越权连接 Key → 403 api_key_forbidden",
          st == 403 and r.get("code") == "api_key_forbidden", raw[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid, "sql": "SELECT 1"}, api_key=schema_key)
    check("A1 越权 Schema Key → 403 api_key_forbidden",
          st == 403 and r.get("code") == "api_key_forbidden", raw[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid, "sql": "SELECT 1"}, api_key=expired_key)
    check("A1 过期 Key → 401", st == 401, raw[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid, "sql": "SELECT 1"}, api_key="uvk_deadbeef")
    check("A1 伪造 Key → 401", st == 401, raw[:160])

    print("\n[A2] Skills 官方技能下载/安装/配置")
    st, raw, r = get("/api/skills")
    byname = {s["name"]: s for s in r.get("skills") or []}
    check("A2 skills 列表含官方 uvcat-db-query",
          r.get("ok") is True and "uvcat-db-query" in byname and
          byname["uvcat-db-query"].get("source") == "official" and
          byname["uvcat-db-query"].get("installed") is False, raw[:220])
    st, dl, _ = get("/api/skills/download?name=uvcat-db-query", raw=True)
    dl_text = dl.decode("utf-8", "replace") if isinstance(dl, bytes) else str(dl)
    check("A2 下载官方技能 SKILL.md",
          st == 200 and "# UVcat 数据库查询技能" in dl_text and
          "uvcat_query" in dl_text, dl_text[:120])
    st, raw, r = post("/api/skills/install", {"name": "uvcat-db-query"})
    check("A2 安装官方技能到本地",
          r.get("ok") is True and (r.get("skill") or {}).get("installed") is True, raw[:160])
    sk_path = (r.get("skill") or {}).get("path", "")
    check("A2 技能文件落盘 SKILL.md",
          sk_path.endswith("uvcat-db-query/SKILL.md") and
          _uvc_os.path.exists(sk_path), sk_path)
    st, raw, r = get("/api/skills?name=uvcat-db-query")
    check("A2 读取技能内容",
          r.get("ok") is True and "uvcat_query" in (r.get("skill") or {}).get("content", ""))
    st, raw, r = post("/api/skills/enable", {"name": "uvcat-db-query", "enabled": False})
    check("A2 禁用技能", r.get("ok") is True and
          (r.get("skill") or {}).get("enabled") is False, raw[:160])
    post("/api/skills/enable", {"name": "uvcat-db-query", "enabled": True})
    st, raw, r = post("/api/skills/upload", {
        "name": "my-skill", "title": "自定义技能",
        "description": "测试自定义", "content": "# 自定义技能\n使用 uvcat_query"})
    check("A2 上传自定义技能", r.get("ok") is True and
          (r.get("skill") or {}).get("source") == "custom", raw[:180])
    st, raw, r = get("/api/skills")
    check("A2 技能列表含自定义", any(s.get("name") == "my-skill"
                                for s in r.get("skills") or []))
    st, raw, r = post("/api/skills/delete", {"name": "my-skill"})
    check("A2 删除自定义技能", r.get("ok") is True and r.get("removed") is True)

    print("\n[A3] MCP JSON-RPC：握手 / 工具 / 资源")
    st, raw, r = mcp(None, "initialize", {"protocolVersion": "2025-03-26"}, 1)
    check("A3 无 API Key 访问 MCP → 401", st == 401, raw[:160])
    st, raw, r = mcp("uvk_bad", "initialize", {}, 1)
    check("A3 无效 API Key 访问 MCP → 401", st == 401, raw[:160])
    st, raw, r = mcp(real_key2, "initialize", {"protocolVersion": "2025-03-26"}, 1)
    check("A3 initialize 成功",
          st == 200 and r.get("jsonrpc") == "2.0" and r.get("id") == 1 and
          r.get("result", {}).get("serverInfo", {}).get("name") == "uvcat" and
          "tools" in r.get("result", {}).get("capabilities", {}), raw[:240])
    st, raw, r = mcp(real_key2, "notifications/initialized", None, notify=True)
    check("A3 notifications/initialized → 202", st == 202, f"st={st}")
    st, raw, r = mcp(real_key2, "tools/list", {}, 2)
    tools = [t["name"] for t in r.get("result", {}).get("tools", [])]
    check("A3 tools/list 含完整工具集",
          {"uvcat_list_connections", "uvcat_list_tables", "uvcat_describe_table",
           "uvcat_query", "uvcat_request_approval", "uvcat_list_skills",
           "uvcat_read_skill"}.issubset(set(tools)), str(tools))
    st, raw, r = mcp(real_key2, "ping", {}, 3)
    check("A3 ping", r.get("result") == {}, raw[:120])
    st, raw, r = mcp(real_key2, "no/such/method", {}, 4)
    check("A3 未知方法 → JSON-RPC -32601",
          r.get("error", {}).get("code") == -32601, raw[:160])
    st, body, res, parsed = tool_call(real_key2, "uvcat_list_connections", {}, 5)
    conns = [c["connection_id"] for c in (parsed or {}).get("connections", [])]
    check("A3 uvcat_list_connections", parsed and parsed.get("ok") is True and
          cid in conns, str(parsed)[:180])
    st, body, res, parsed = tool_call(real_key2, "uvcat_list_tables", {
        "connection_id": cid, "schema": DB_NAME}, 6)
    tnames = [t["name"] for t in (parsed or {}).get("tables", [])]
    check("A3 uvcat_list_tables", parsed and parsed.get("ok") is True and
          "users" in tnames, str(tnames))
    st, body, res, parsed = tool_call(real_key2, "uvcat_describe_table", {
        "connection_id": cid, "schema": DB_NAME, "table": "users"}, 7)
    colmap = {c["name"]: c for c in (parsed or {}).get("columns", [])}
    check("A3 uvcat_describe_table（含注释/数据类别）",
          parsed and parsed.get("ok") is True and
          colmap.get("user_name", {}).get("comment") == "用户姓名" and
          colmap.get("phone", {}).get("data_class") == "string" and
          colmap.get("id", {}).get("key") == "PRI", str(colmap)[:240])
    st, body, res, parsed = tool_call(real_key2, "uvcat_query", {
        "connection_id": cid,
        "sql": "SELECT user_name,phone,idcard FROM users WHERE id=1"}, 8)
    check("A3 MCP uvcat_query 真实 Key 返回真实值",
          parsed and parsed.get("ok") is True and parsed.get("masked") is False and
          parsed["rows"][0] == ["张三", "13396639333", "332529197312027430"],
          str(parsed)[:200])
    st, body, res, parsed = tool_call(masked_key, "uvcat_query", {
        "connection_id": cid,
        "sql": "SELECT user_name,phone,idcard FROM users WHERE id=1"}, 9)
    check("A3 MCP uvcat_query 脱敏 Key 返回脱敏值",
          parsed and parsed.get("ok") is True and parsed.get("masked") is True and
          parsed["rows"][0][0] != "张三" and parsed["rows"][0][1] != "13396639333" and
          parsed["rows"][0][2] != "332529197312027430", str(parsed)[:200])
    st, body, res, parsed = tool_call(real_key2, "uvcat_query", {
        "connection_id": cid,
        "sql": "UPDATE users SET note='x' WHERE id=1"}, 10)
    check("A3 MCP 只读 Key 执行 UPDATE → tool error",
          res and res.get("isError") is True and
          (parsed or {}).get("code") in ("read_only", "forbidden"), str(parsed)[:160])
    st, body, res, parsed = tool_call(wrong_key, "uvcat_query", {
        "connection_id": cid, "sql": "SELECT 1"}, 11)
    check("A3 MCP 越权连接 Key → tool error",
          res and res.get("isError") is True and
          "无权" in (parsed or {}).get("error", ""), str(parsed)[:160])
    st, body, res, parsed = tool_call(real_key2, "uvcat_list_skills", {}, 12)
    check("A3 MCP uvcat_list_skills",
          parsed and parsed.get("ok") is True and
          any(s.get("name") == "uvcat-db-query" for s in parsed.get("skills", [])),
          str(parsed)[:180])
    st, raw, r = mcp(real_key2, "resources/list", {}, 13)
    uris = [x.get("uri") for x in r.get("result", {}).get("resources", [])]
    check("A3 MCP resources/list 暴露已安装技能",
          "skill://uvcat-db-query" in uris, str(uris))
    st, raw, r = mcp(real_key2, "resources/read", {"uri": "skill://uvcat-db-query"}, 14)
    texts = [c.get("text", "") for c in r.get("result", {}).get("contents", [])]
    check("A3 MCP resources/read 读取技能",
          texts and "uvcat_query" in texts[0], raw[:180])
    st, body, res, parsed = tool_call(real_key2, "uvcat_read_skill", {
        "name": "uvcat-db-query"}, 15)
    check("A3 MCP uvcat_read_skill",
          parsed and parsed.get("ok") is True and
          "uvcat_query" in parsed.get("content", ""), str(parsed)[:160])

    print("\n[A4] 危险命令拦截（可配置）")
    st, raw, r = get("/api/security/status")
    check("A4 初始 guard_enabled=false",
          r.get("guard_enabled") is False and
          (r.get("guard") or {}).get("enabled") is False, raw[:220])
    st, raw, r = post("/api/security/config", {
        "guard_enabled": True})
    check("A4 启用危险命令拦截",
          r.get("ok") is True and r.get("config", {}).get("guard_enabled") is True,
          raw[:200])
    for label, sql, rule in [
        ("DROP DATABASE", "DROP DATABASE `" + DB_NAME + "`", "drop_database"),
        ("DELETE 无 WHERE", "DELETE FROM users", "delete_without_where"),
        ("UPDATE 无 WHERE", "UPDATE users SET note='x'", "update_without_where"),
        ("TRUNCATE", "TRUNCATE TABLE users", "truncate"),
        ("SET GLOBAL", "SET GLOBAL max_connections=100", "system_settings"),
    ]:
        st, raw, r = post("/api/query", {"connection_id": cid, "sql": sql})
        check(f"A4 {label} 被拦截 → 403 dangerous_sql",
              st == 403 and r.get("code") == "dangerous_sql" and
              rule in r.get("error", ""), raw[:180])
    st, raw, r = post("/api/admin/set_variable", {
        "connection_id": cid, "name": "max_connections", "value": "100"})
    check("A4 set_variable 被拦截 → 403 dangerous_sql",
          st == 403 and r.get("code") == "dangerous_sql", raw[:180])
    st, raw, r = post("/api/object/op", {
        "connection_id": cid, "op": "drop", "kind": "database",
        "schema": "", "name": DB_NAME})
    check("A4 object/op 删除数据库被拦截 → 403 dangerous_sql",
          st == 403 and r.get("code") == "dangerous_sql", raw[:180])
    r = post("/api/query", {
        "connection_id": cid,
        "sql": "UPDATE users SET note='带条件' WHERE id=2"})[2]
    check("A4 带 WHERE 的 UPDATE 正常放行", r.get("ok") is True, str(r)[:140])
    r = post("/api/query", {
        "connection_id": cid,
        "sql": "DELETE FROM guard_t WHERE id=1"})[2]
    check("A4 带 WHERE 的 DELETE 正常放行", r.get("ok") is True, str(r)[:140])
    # 配置单项关闭：关闭 delete_without_where
    st, raw, r = post("/api/security/config", {
        "guard_block_delete_without_where": False})
    check("A4 单项关闭 delete_without_where 配置",
          r.get("ok") is True and
          r.get("config", {}).get("guard_block_delete_without_where") is False,
          raw[:180])
    r = post("/api/query", {
        "connection_id": cid, "sql": "DELETE FROM guard_t"})[2]
    check("A4 关闭后 DELETE 无 WHERE 放行", r.get("ok") is True, str(r)[:150])
    post("/api/security/config", {"guard_block_delete_without_where": True})
    st, raw, r = post("/api/security/config", {"guard_enabled": False})
    r2 = post("/api/query", {
        "connection_id": cid, "sql": "UPDATE guard_t SET v='z'"})[2]
    check("A4 总开关关闭后放行", r.get("ok") is True and r2.get("ok") is True,
          str(r2)[:140])
    post("/api/security/config", {"guard_enabled": True})
    # MCP 危险 SQL 拦截（使用有 DDL 权限的 ai-admin key）
    st, body, res, parsed = tool_call(admin_key, "uvcat_query", {
        "connection_id": cid, "sql": "DELETE FROM guard_t"}, 20)
    check("A4 MCP 危险 SQL 被拦截",
          res and res.get("isError") is True and
          (parsed or {}).get("code") == "dangerous_sql", str(parsed)[:160])

    print("\n[A5] 审批申请 / 审核 / 执行")
    st, body, res, parsed = tool_call(real_key2, "uvcat_request_approval", {
        "connection_id": cid, "sql": "UPDATE users SET note='x' WHERE id=1"}, 30)
    check("A5 无 approval:request 权限的 Key 申请审批 → tool error",
          res and res.get("isError") is True, str(parsed)[:160])
    st, raw, r = post("/api/approvals/request", {
        "connection_id": cid, "sql": "UPDATE users SET note='x' WHERE id=1"},
        api_key=real_key2)
    check("A5 无 approval:request 权限的 Key 调用审批接口 → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, body, res, parsed = tool_call(appr_key, "uvcat_request_approval", {
        "connection_id": cid,
        "sql": "UPDATE users SET note='审批通过' WHERE id=1",
        "reason": "AI 需要更新测试备注"}, 31)
    ap1 = (parsed or {}).get("id")
    check("A5 MCP 提交审批申请成功",
          parsed and parsed.get("ok") is True and parsed.get("status") == "pending" and
          ap1, str(parsed)[:180])
    st, body, res, parsed = tool_call(appr_key, "uvcat_request_approval", {
        "connection_id": cid, "sql": "DELETE FROM approval_t",
        "reason": "危险删除申请"}, 32)
    ap2 = (parsed or {}).get("id")
    check("A5 危险 SQL 申请记录 risk=high",
          parsed and parsed.get("ok") is True and
          parsed.get("risk") == "high" and
          parsed.get("guard_rule") == "delete_without_where", str(parsed)[:180])
    st, raw, r = get("/api/approvals?status=pending")
    check("A5 审批列表包含 pending 申请",
          r.get("ok") is True and
          any(x.get("id") == ap1 for x in r.get("approvals") or []), raw[:180])
    # 普通无权限用户不能审批
    st, raw, r = post("/api/approvals/approve", {"id": ap1, "execute": False},
                      api_key=appr_key)
    check("A5 非管理员不能审批 → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/approvals/approve", {"id": ap1, "execute": False,
                                                 "note": "同意"})
    check("A5 管理员 approve（不立即执行）",
          st == 200 and r.get("ok") is True and r.get("executed") is False and
          (r.get("approval") or {}).get("status") == "approved", raw[:220])
    check("A5 approve 未执行 SQL（备注未变）",
          rows(cid, "SELECT note FROM users WHERE id=1") == [["初始备注"]])
    st, raw, r = post("/api/approvals/execute", {"id": ap1})
    check("A5 执行已批准的 SQL",
          st == 200 and r.get("ok") is True and r.get("executed") is True and
          (r.get("approval") or {}).get("status") == "executed", raw[:220])
    check("A5 执行结果生效",
          rows(cid, "SELECT note FROM users WHERE id=1") == [["审批通过"]])
    st, raw, r = post("/api/approvals/execute", {"id": ap1})
    check("A5 已执行申请不可重复执行 → bad_state",
          st == 200 and r.get("ok") is False and r.get("code") == "bad_state",
          raw[:160])
    # 危险 SQL 审批通过后执行（管理员显式批准，绕过 guard 拦截）
    st, raw, r = post("/api/approvals/approve", {"id": ap2, "execute": True,
                                                 "note": "批准删除"})
    check("A5 危险 SQL approve+execute 成功",
          st == 200 and r.get("ok") is True and r.get("executed") is True and
          (r.get("approval") or {}).get("status") == "executed", raw[:220])
    check("A5 危险 SQL 执行结果生效",
          rows(cid, "SELECT COUNT(*) FROM approval_t") == [["0"]])
    st, body, res, parsed = tool_call(appr_key, "uvcat_request_approval", {
        "connection_id": cid,
        "sql": "UPDATE users SET note='将被驳回' WHERE id=1"}, 33)
    ap3 = (parsed or {}).get("id")
    st, raw, r = post("/api/approvals/reject", {"id": ap3, "note": "不允许"})
    check("A5 驳回申请",
          r.get("ok") is True and (r.get("approval") or {}).get("status") == "rejected",
          raw[:180])
    st, raw, r = post("/api/approvals/execute", {"id": ap3})
    check("A5 rejected 申请不可执行 → bad_state",
          st == 200 and r.get("ok") is False and r.get("code") == "bad_state",
          raw[:160])
    check("A5 rejected 未改库",
          rows(cid, "SELECT note FROM users WHERE id=1") == [["审批通过"]])
    st, body, res, parsed = tool_call(appr_key, "uvcat_get_approval", {
        "id": ap1}, 34)
    check("A5 MCP 查询审批状态",
          parsed and parsed.get("ok") is True and parsed.get("status") == "executed",
          str(parsed)[:160])

    print("\n[A6] 审计与历史回放")
    st, raw, r = get("/api/audit?limit=200")
    entries = r.get("entries") or []
    actions = {e.get("action") for e in entries}
    check("A6 审计列表 ok 且包含核心动作",
          r.get("ok") is True and len(entries) > 0 and
          {"query", "mcp_query", "guard_blocked", "approval_request",
           "approval_approve", "approval_execute", "approval_reject"}.issubset(actions),
          str(sorted(actions)))
    au_path = r.get("storage", "")
    if au_path and _uvc_os.path.exists(au_path):
        check("A6 audit.jsonl 权限 0600",
              oct(_uvc_os.stat(au_path).st_mode & 0o777) == "0o600")
    st, raw, r = get("/api/audit?action=guard_blocked&limit=50")
    gb = r.get("entries") or []
    check("A6 action 过滤 guard_blocked",
          len(gb) >= 5 and all(e.get("action") == "guard_blocked" and
                               e.get("code") == "dangerous_sql" for e in gb),
          str(len(gb)))
    st, raw, r = get("/api/audit?ok=false&limit=10")
    check("A6 ok=false 过滤",
          all(e.get("ok") is False for e in (r.get("entries") or [])))
    st, raw, r = get("/api/audit?limit=2")
    check("A6 limit 截断与 next_before_id",
          len(r.get("entries") or []) <= 2 and r.get("has_more") is True and
          r.get("next_before_id"), str(r)[:180])
    # 回放一条查询审计记录
    st, raw, r = get("/api/audit?action=query&limit=50")
    qentries = [e for e in r.get("entries") or [] if e.get("sql", "").startswith("SELECT")]
    qid = qentries[0]["id"] if qentries else 0
    st, raw, r = post("/api/audit/replay", {"id": qid, "connection_id": cid})
    check("A6 /api/audit/replay 历史回放成功",
          st == 200 and r.get("ok") is True and r.get("executed") is True and
          r.get("replayed_id") == qid and
          (r.get("result") or {}).get("columns") is not None, raw[:220])
    st, raw, r = post("/api/audit/replay", {"id": qid, "execute": False})
    check("A6 replay execute=false 只返回 SQL",
          r.get("ok") is True and r.get("executed") is False and r.get("sql"), raw[:160])
    st, raw, r = post("/api/audit/replay", {"id": 99999999})
    check("A6 replay 不存在记录 → 404", st == 404, raw[:140])
    # 脱敏 Key 回放只读查询：仍脱敏（回放走权限/脱敏逻辑）
    st, raw, r = get("/api/audit?action=mcp_query&limit=50")
    mq = [e for e in r.get("entries") or [] if "SELECT" in e.get("sql", "")]
    st, raw, r = get("/api/audit?limit=500")
    # 使用 ai-masked key 调用 /api/audit/replay 会被权限拒绝（security:manage）
    if qid:
        st, raw, r = post("/api/audit/replay", {"id": qid}, api_key=masked_key)
        check("A6 无权限 Key 不可回放 → 403", st == 403, raw[:160])

    print("\n[A7] 认证开启后 API Key / MCP 与管理隔离")
    st, raw, r = post("/api/security/users", {
        "username": "apikey_user", "role": "admin", "password": "adminpass"})
    admin_tok = r.get("token")
    CLEANUP["auth_token"] = admin_tok
    st, raw, r = post("/api/security/config", {"auth_enabled": True}, token=admin_tok)
    check("A7 启用认证", r.get("ok") is True, raw[:140])
    st, raw, r = post("/api/query", {"connection_id": cid, "sql": "SELECT 1"},
                      token="")
    check("A7 无令牌访问 API → 401", st == 401, raw[:140])
    st, body, res, parsed = tool_call(real_key2, "uvcat_query", {
        "connection_id": cid, "sql": "SELECT phone FROM users WHERE id=1"}, 40)
    check("A7 认证开启后 API Key 仍可调 MCP",
          parsed and parsed.get("ok") is True and
          parsed["rows"][0][0] == "13396639333", str(parsed)[:160])
    st, raw, r = get("/api/api-keys", api_key=admin_key)
    check("A7 API Key 不可管理 API Key → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/auth/login", {"username": "apikey_user",
                                          "password": "adminpass"})
    check("A7 管理员密码登录", st == 200 and r.get("ok") is True, raw[:160])
    st, raw, r = get("/api/api-keys", token=admin_tok)
    check("A7 管理员令牌可管理 API Key", st == 200 and r.get("ok") is True, raw[:140])
    st, raw, r = post("/api/security/config", {"auth_enabled": False},
                      token=admin_tok)
    check("A7 关闭认证恢复", r.get("ok") is True, raw[:140])

finally:
    cleanup()

print(f"\nPASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败用例:", FAIL)
    sys.exit(1)
