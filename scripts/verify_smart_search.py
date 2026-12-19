#!/usr/bin/env python3
"""全局智能搜索 + 对象树注释搜索验收（独立临时实例，不改动 8730）。

覆盖：
  1. 后端 GET/POST /api/quick_search：空 q、无 token 401、连接/库、历史、
     代码片段、备份文件命中；分组结构、items 上限 10、total<=10、排序
     （前缀优先于子串）、特殊字符安全；
  2. 权限：受限用户（无 data:real）看不到历史/片段/备份；API Key 仅能
     搜到 allowed_connections / allowed_schemas 范围内的连接、库、历史、备份；
  3. 注释：MySQL 可用时创建带表注释的表，验证 /api/meta/tables 透传
     comment；Saved connection 用于浏览器对象树注释过滤；
  4. 浏览器（google-chrome headless + websockets CDP，若可用）：全局搜索下拉
     分类标题、最多 10 项、↑/↓/Enter/Esc、点击跳转片段/备份、中英文文案、
     深浅色主题样式、对象树按表注释过滤；
  5. 静态构建检查：ObjectTree.vue 匹配 comment/remarks/description，
     store 保留注释，构建产物含 /api/quick_search 与样式。

只依赖标准库；浏览器部分需要本机 google-chrome 与 python websockets。
MySQL 注释用例需要 UVCAT_MYSQL_PASSWORD 或 tests/fixtures/credentials.env
（缺失时跳过并标记 SKIP，不影响其它用例）。结束时清理临时实例/数据。
"""
import asyncio
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
WEB = ROOT / "web"
UVBIN = BUILD / "uvcat"
PASS, FAIL, SKIP = [], [], []
BASE = ""
TOKEN = ""
SERVER = None
DATA_DIR = ""


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)[:240]) if detail else ""),
          flush=True)
    return bool(cond)


def skip(name, detail=""):
    SKIP.append(name)
    print("  [SKIP] %s%s" % (name, ("  " + str(detail)[:200]) if detail else ""),
          flush=True)


def server_env():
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


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def request(path, payload=None, method=None, token=None, timeout=30):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
    headers = {"Content-Type": "application/json; charset=utf-8"}
    if token:
        headers["Authorization"] = "Bearer " + token
    req = urllib.request.Request(
        BASE + path, data=data, headers=headers,
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        st = e.code
    except Exception as e:
        return 0, str(e), {"ok": False, "error": str(e)}
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:200]}
    return st, raw, body


def post(path, payload=None, token=None):
    return request(path, payload if payload is not None else {},
                   "POST", token=token)


def get(path, token=None):
    return request(path, None, "GET", token=token)


def qs(q, token=None, limit=10, method="GET"):
    params = urllib.parse.urlencode({"q": q, "limit": limit})
    return request("/api/quick_search?" + params, None, "GET", token=token)


def load_mysql_password():
    if "UVCAT_MYSQL_PASSWORD" in os.environ:
        return os.environ["UVCAT_MYSQL_PASSWORD"]
    candidates = []
    if os.environ.get("UVCAT_TEST_CREDENTIALS"):
        candidates.append(Path(os.environ["UVCAT_TEST_CREDENTIALS"]))
    candidates += [ROOT / "tests" / "fixtures" / "credentials.env",
                   ROOT.parent / "tests" / "fixtures" / "credentials.env"]
    for p in candidates:
        try:
            for line in Path(p).read_text(encoding="utf-8").splitlines():
                line = line.strip()
                if line.startswith("UVCAT_MYSQL_PASSWORD="):
                    return line.split("=", 1)[1].strip().strip('"').strip("'")
        except OSError:
            continue
    return None


def item_keys(body):
    return [it.get("category") for it in (body.get("items") or [])]


def main():
    global BASE, TOKEN, SERVER, DATA_DIR
    if not UVBIN.exists():
        print("FAIL 缺少构建产物 build/uvcat，请先 cmake --build build --target uvcat")
        return 2
    port = free_port()
    BASE = "http://127.0.0.1:%d" % port
    DATA_DIR = tempfile.mkdtemp(prefix="uvcat-qs-data-", dir="/tmp")
    # 预置备份文件（不同连接前缀 / 未知前缀）
    bdir = Path(DATA_DIR) / "backups"
    bdir.mkdir(parents=True, exist_ok=True)
    (bdir / "alpha_local__main__uvb__1700000000.uvbak").write_bytes(b"UVB-alpha")
    (bdir / "beta_local__main__uvb__1700000001.uvbak").write_bytes(b"UVB-beta")
    (bdir / "qs_ui_marker_conn__main__uvb__1700000002.uvbak").write_bytes(b"UVB-ui")
    (bdir / "orphan_qs_backup.uvb").write_bytes(b"UVB-orphan")

    # SQLite 临时库
    sqlite_a = str(Path(DATA_DIR) / "db1.sqlite")
    sqlite_b = str(Path(DATA_DIR) / "db2.sqlite")
    Path(sqlite_a).write_bytes(b"")
    Path(sqlite_b).write_bytes(b"")

    SERVER = subprocess.Popen(
        [str(UVBIN), "--port", str(port), "--bind", "127.0.0.1",
         "--web-root", str(WEB), "--data-dir", DATA_DIR, "--history-size", "200"],
        cwd=str(BUILD), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, env=server_env())

    mysql_pw = load_mysql_password()
    mysql_cid = ""
    ui_mysql_conn = "qs_ui_mysql"
    try:
        ok = False
        for _ in range(80):
            try:
                st, _, b = get("/api/health")
                if st == 200 and b.get("ok") is True:
                    ok = True
                    break
            except Exception:
                pass
            time.sleep(0.15)
        if not check("S0 临时实例启动健康", ok, BASE):
            return 1
        # 等静态文件
        for _ in range(30):
            try:
                with urllib.request.urlopen(BASE + "/", timeout=3) as r:
                    if r.status == 200:
                        break
            except Exception:
                time.sleep(0.1)

        st, raw, r = post("/api/auth/local-login", {}, token=None)
        TOKEN = r.get("token") or ""
        check("S0 local-login 获得 admin token",
              st == 200 and bool(TOKEN), raw[:160])

        print("\n[A] 基础与路由")
        st, raw, r = get("/api/quick_search?q=alpha")
        check("A1 无 token → 401", st == 401 and r.get("ok") is False,
              "HTTP %s %s" % (st, raw[:120]))
        st, raw, r = qs("   ", TOKEN)
        check("A2 空 q 返回空结果", st == 200 and r.get("ok") is True and
              r.get("total") == 0 and r.get("items") == [] and
              r.get("groups") == [], raw[:160])

        print("\n[B] 准备数据（连接 / 历史 / 片段 / 备份）")
        for nm, path in [
            ("alpha_local", sqlite_a), ("beta_local", sqlite_b),
            ("zalpha_sub", sqlite_a),
            ("qs_ui_marker_conn", sqlite_a),
        ]:
            st, raw, r = post("/api/connections", {
                "name": nm, "kind": "sqlite", "database": path}, TOKEN)
            check("B1 保存连接 %s" % nm, st == 200 and r.get("ok") is True,
                  raw[:120])
        for i in range(12):
            nm = "many_match_%02d" % i
            st, raw, r = post("/api/connections", {
                "name": nm, "kind": "sqlite", "database": sqlite_a}, TOKEN)
            if not (st == 200 and r.get("ok") is True):
                check("B1 保存 many_match 连接", False, raw[:140])
                break

        # 打开两个已保存连接，产生带 username / connection_name 的历史
        st, raw, ra = post("/api/connections/open", {"name": "alpha_local"}, TOKEN)
        cid_a = ra.get("connection_id") or ""
        st, raw, rb = post("/api/connections/open", {"name": "beta_local"}, TOKEN)
        cid_b = rb.get("connection_id") or ""
        check("B2 打开已保存 SQLite 连接",
              bool(cid_a) and bool(cid_b), raw[:160])
        if cid_a:
            for sql in ["SELECT 'history_marker_alpha' AS v",
                        "SELECT 'qs_ui_marker_history' AS v",
                        "SELECT 'qs_kb_marker' AS hit"]:
                st, raw, r = post("/api/query", {
                    "connection_id": cid_a, "sql": sql}, TOKEN)
                check("B3 执行查询并记录历史", st == 200 and r.get("ok") is True,
                      raw[:120])
        if cid_b:
            st, raw, r = post("/api/query", {
                "connection_id": cid_b,
                "sql": "SELECT 'history_marker_beta' AS v"}, TOKEN)
            check("B3 执行 beta 查询", st == 200 and r.get("ok") is True,
                  raw[:120])

        st, raw, r = post("/api/snippets", {
            "name": "qs_ui_marker_snippet", "kind": "all", "label": "测试分组",
            "remarks": "片段备注 qs_ui_marker", "code": "SELECT 'qs_snippet_marker' AS v",
            "placeholders": ["qs_snippet_marker"]}, TOKEN)
        check("B4 创建自定义代码片段", st == 200 and r.get("ok") is True,
              raw[:160])

        st, raw, r = post("/api/security/users", {
            "username": "qs_limited_user", "role": "real", "permissions": [],
            "password": "QSearchPass123"}, TOKEN)
        limited_tok = r.get("token") or ""
        check("B5 创建受限用户（无 data:real）",
              st == 200 and r.get("ok") is True and bool(limited_tok),
              raw[:160])

        st, raw, r = post("/api/api-keys", {
            "name": "qs_key_limited", "permissions": ["data:real"],
            "allowed_connections": ["alpha_local"], "rotate": True}, TOKEN)
        key_tok = r.get("key") or ""
        check("B6 创建 API Key（仅 alpha_local）",
              st == 200 and r.get("ok") is True and bool(key_tok), raw[:160])

        st, raw, r = post("/api/api-keys", {
            "name": "qs_key_schema", "permissions": ["data:real"],
            "allowed_connections": ["alpha_local"],
            "allowed_schemas": ["other_schema"], "rotate": True}, TOKEN)
        key_schema_tok = r.get("key") or ""
        check("B6 创建 API Key（allowed_schemas=other_schema）",
              st == 200 and r.get("ok") is True and bool(key_schema_tok),
              raw[:160])

        print("\n[C] /api/quick_search 命中、结构、上限、排序、安全")
        st, raw, r = qs("qs_ui_marker", TOKEN)
        items = r.get("items") or []
        groups = r.get("groups") or []
        cats = set(g.get("category") for g in groups)
        check("C1 状态 / ok / 总条数 ≤10",
              st == 200 and r.get("ok") is True and
              r.get("total") == len(items) and len(items) <= 10,
              "total=%s items=%s" % (r.get("total"), len(items)))
        check("C2 四类分组齐全",
              {"object", "history", "snippet", "backup"} <= cats,
              str(sorted(cats)))
        check("C3 groups 标题且 item 总数不超过 10 且与 items 一致",
              all(g.get("label") for g in groups) and
              sum(len(g.get("items") or []) for g in groups) == len(items) and
              all(i.get("category") == c for g in groups
                  for i in (g.get("items") or [])
                  for c in [g.get("category")]),
              str([(g.get("category"), g.get("label"), len(g.get("items") or []))
                   for g in groups]))
        flat_text = json.dumps(items, ensure_ascii=False)
        check("C4 object / history / snippet / backup 均有命中",
              "qs_ui_marker_conn" in flat_text and
              any(i.get("category") == "history" and
                  "qs_ui_marker_history" in (i.get("sql") or "") for i in items) and
              any(i.get("category") == "snippet" and
                  i.get("name") == "qs_ui_marker_snippet" for i in items) and
              any(i.get("category") == "backup" and
                  i.get("name") == "qs_ui_marker_conn__main__uvb__1700000002.uvbak"
                  for i in items),
              flat_text[:300])

        st, raw, r = qs("alpha", TOKEN)
        its = r.get("items") or []
        idx_exact = next((i for i, x in enumerate(its)
                          if x.get("name") == "alpha_local" and
                          x.get("type") == "connection"), -1)
        idx_sub = next((i for i, x in enumerate(its)
                        if x.get("name") == "zalpha_sub" and
                        x.get("type") == "connection"), -1)
        check("C5 前缀匹配排在子串匹配前",
              idx_exact >= 0 and idx_sub >= 0 and idx_exact < idx_sub,
              "alpha_local=%s zalpha_sub=%s order=%s" %
              (idx_exact, idx_sub, [x.get("name") for x in its]))

        st, raw, r = qs("history_marker_alpha", TOKEN)
        h = [x for x in (r.get("items") or []) if x.get("category") == "history"]
        check("C6 历史命中并带跳转上下文",
              len(h) >= 1 and h[0].get("connection_name") == "alpha_local" and
              bool(h[0].get("database")) and h[0].get("id") is not None and
              "history_marker_alpha" in (h[0].get("sql") or ""),
              json.dumps(h[:1], ensure_ascii=False)[:220])
        st, raw, r = qs("qs_snippet_marker", TOKEN)
        sn = [x for x in (r.get("items") or []) if x.get("category") == "snippet"]
        check("C7 片段按代码/占位符命中",
              any(x.get("id") for x in sn), json.dumps(sn[:1])[:180])
        st, raw, r = qs("orphan_qs_backup", TOKEN)
        bk = [x for x in (r.get("items") or []) if x.get("category") == "backup"]
        check("C8 备份文件命中（格式/文件名）",
              len(bk) == 1 and bk[0].get("format") == "uvb" and
              bk[0].get("rel") == "orphan_qs_backup.uvb",
              json.dumps(bk[:1])[:200])

        st, raw, r = qs("many_match", TOKEN, limit=10)
        check("C9 上限 10（12 个连接匹配）",
              st == 200 and len(r.get("items") or []) == 10 and
              r.get("total") == 10 and r.get("matched_total", 0) >= 12,
              "items=%s total=%s matched=%s" %
              (len(r.get("items") or []), r.get("total"), r.get("matched_total")))
        st, raw, r = qs("many_match", TOKEN, limit=3)
        check("C10 limit=3 截断", len(r.get("items") or []) <= 3 and
              r.get("total") <= 3,
              "items=%s" % len(r.get("items") or []))
        st, raw, r = qs("many_match", TOKEN, limit=50)
        check("C11 limit>10 仍最多 10", len(r.get("items") or []) == 10,
              "items=%s" % len(r.get("items") or []))

        st, raw, r = post("/api/quick_search", {"q": "orphan_qs_backup",
                                                "limit": 5}, TOKEN)
        check("C12 POST JSON 兜底可用",
              st == 200 and r.get("ok") is True and
              len(r.get("items") or []) >= 1,
              raw[:160])

        for badq in ["%' OR 1=1 --", '"; DROP TABLE x; --', "\\", "中文 搜索_%"]:
            st, raw, r = qs(badq, TOKEN)
            if not check("C13 特殊字符安全 %r" % badq,
                         st == 200 and r.get("ok") is True and
                         isinstance(r.get("items"), list), raw[:160]):
                break
        st, raw, r = get("/api/health")
        check("C14 特殊字符后服务仍健康", st == 200 and r.get("ok") is True)

        print("\n[D] 权限过滤（服务端过滤，前端拿不到无权数据）")
        st, raw, r = qs("history_marker", limited_tok)
        check("D1 受限用户搜不到他人历史",
              all(x.get("category") != "history"
                  for x in (r.get("items") or [])),
              json.dumps(r.get("items") or [], ensure_ascii=False)[:220])
        st, raw, r = qs("qs_ui_marker", limited_tok)
        check("D2 受限用户搜不到片段与备份",
              all(x.get("category") not in ("snippet", "backup", "history")
                  for x in (r.get("items") or [])),
              str([(x.get("category"), x.get("name")) for x in (r.get("items") or [])]))
        st, raw, r = qs("beta_local", key_tok)
        blob = json.dumps(r.get("items") or [], ensure_ascii=False)
        check("D3 API Key 搜不到未授权连接/库/备份",
              "beta_local" not in blob,
              blob[:240])
        st, raw, r = qs("history_marker_beta", key_tok)
        check("D4 API Key 搜不到未授权连接的历史",
              all(x.get("category") != "history"
                  for x in (r.get("items") or [])),
              json.dumps(r.get("items") or [], ensure_ascii=False)[:200])
        st, raw, r = qs("history_marker_alpha", key_tok)
        check("D5 API Key 可搜到授权连接的历史",
              any(x.get("category") == "history" and
                  x.get("connection_name") == "alpha_local"
                  for x in (r.get("items") or [])),
              json.dumps(r.get("items") or [], ensure_ascii=False)[:220])
        st, raw, r = qs("alpha_local__main__uvb", key_tok)
        check("D6 API Key 可搜到授权连接的备份",
              any(x.get("category") == "backup" and
                  x.get("name") == "alpha_local__main__uvb__1700000000.uvbak"
                  for x in (r.get("items") or [])),
              json.dumps(r.get("items") or [], ensure_ascii=False)[:200])
        st, raw, r = qs("orphan_qs_backup", key_tok)
        check("D7 API Key 搜不到无法归属的备份",
              all(x.get("category") != "backup"
                  for x in (r.get("items") or [])),
              json.dumps(r.get("items") or [], ensure_ascii=False)[:160])
        st, raw, r = qs("alpha_local", key_schema_tok)
        blob = json.dumps(r.get("items") or [], ensure_ascii=False)
        check("D8 allowed_schemas 限制：备份/历史库不属于授权 schema 时不可见",
              "uvbak" not in blob and "history" not in blob,
              blob[:220])

        print("\n[E] MySQL 注释透传（可选）")
        comment_marker = "qs_comment_marker"
        ui_mysql_ok = False
        if not mysql_pw:
            skip("E 表注释用例", "未找到 UVCAT_MYSQL_PASSWORD / credentials.env")
        else:
            st, raw, r = post("/api/connect", {
                "kind": "mysql", "host": "127.0.0.1", "port": 3306,
                "user": "dev", "password": mysql_pw, "database": "uvcat_test"},
                TOKEN)
            mysql_cid = r.get("connection_id") or ""
            if not check("E1 连接 MySQL（dev/uvcat_test）",
                         st == 200 and r.get("ok") is True and bool(mysql_cid),
                         raw[:160]):
                mysql_pw = None
            else:
                for sql in ["DROP TABLE IF EXISTS uvcat_test.uv_qs_comment_tbl",
                            "CREATE TABLE uvcat_test.uv_qs_comment_tbl "
                            "(id INT PRIMARY KEY, name VARCHAR(32)) "
                            "COMMENT='%s 注释搜索'" % comment_marker]:
                    post("/api/query", {"connection_id": mysql_cid, "sql": sql},
                         TOKEN)
                st, raw, r = get("/api/meta/tables?connection_id=%s&schema=uvcat_test"
                                 % mysql_cid, TOKEN)
                tbl = next((t for t in (r.get("tables") or [])
                            if t.get("name") == "uv_qs_comment_tbl"), {})
                check("E2 /api/meta/tables 透传表注释 comment",
                      tbl.get("comment") == comment_marker + " 注释搜索",
                      json.dumps(tbl, ensure_ascii=False)[:200])
                st, raw, vr = get("/api/meta/views?connection_id=%s&schema=uvcat_test"
                                  % mysql_cid, TOKEN)
                views = vr.get("views") or []
                check("E3 /api/meta/views 返回 comment 字段",
                      st == 200 and vr.get("ok") is True and
                      (not views or "comment" in views[0]),
                      json.dumps(views[:1], ensure_ascii=False)[:180])
                st, raw, sr = post("/api/search", {
                    "connection_id": mysql_cid, "pattern": "%uv_qs_comment_tbl%",
                    "scope": "tables", "schemas": ["uvcat_test"]}, TOKEN)
                check("E4 既有 POST /api/search 未被破坏",
                      st == 200 and sr.get("ok") is True and
                      any(h.get("table") == "uv_qs_comment_tbl"
                          for h in (sr.get("results") or [])),
                      raw[:200])
                # 保存到临时实例，供浏览器对象树注释过滤
                st, raw, cr = post("/api/connections", {
                    "name": ui_mysql_conn, "kind": "mysql", "host": "127.0.0.1",
                    "port": 3306, "user": "dev", "password": mysql_pw,
                    "database": "uvcat_test", "save_password": True}, TOKEN)
                ui_mysql_ok = (st == 200 and cr.get("ok") is True)
                check("E5 保存 UI MySQL 连接（供对象树测试）", ui_mysql_ok,
                      raw[:160])

        print("\n[F] 构建产物 / 源码静态检查")
        ot = (ROOT / "frontend/src/components/ObjectTree.vue").read_text(
            encoding="utf-8")
        st_js = (ROOT / "frontend/src/store.js").read_text(encoding="utf-8")
        check("F1 ObjectTree.nodeMatches 匹配 comment/remarks/description",
              "node.comment" in ot and "node.remarks" in ot and
              "node.description" in ot, "comment matcher missing")
        check("F2 store 保留注释并支持 searchIndex comment",
              "objectComment" in st_js and "comment: objectComment" in st_js,
              "store comment normalization missing")
        js_files = list((WEB / "assets").glob("*.js")) if (WEB / "assets").exists() else []
        css_files = list((WEB / "assets").glob("*.css")) if (WEB / "assets").exists() else []
        js_text = "\n".join(p.read_text(encoding="utf-8", errors="ignore")
                            for p in js_files)
        css_text = "\n".join(p.read_text(encoding="utf-8", errors="ignore")
                             for p in css_files)
        check("F3 构建产物包含 quick_search 与分类样式",
              "/api/quick_search" in js_text and "os-group" in css_text and
              ("注释匹配" in js_text or "Comment match" in js_text),
              "js=%d css=%d" % (len(js_files), len(css_files)))

        print("\n[G] 浏览器验证（headless Chrome + CDP，若可用）")
        run_browser_checks(comment_marker, ui_mysql_ok, ui_mysql_conn)

        st, raw, r = get("/api/health")
        check("Z1 收尾服务仍健康", st == 200 and r.get("ok") is True)
    finally:
        try:
            if mysql_cid:
                post("/api/query", {"connection_id": mysql_cid,
                                    "sql": "DROP TABLE IF EXISTS uvcat_test.uv_qs_comment_tbl"},
                     TOKEN)
                post("/api/disconnect", {"connection_id": mysql_cid}, TOKEN)
        except Exception:
            pass
        if SERVER is not None:
            try:
                SERVER.terminate()
                SERVER.wait(timeout=5)
            except Exception:
                try:
                    SERVER.kill()
                except Exception:
                    pass
        shutil.rmtree(DATA_DIR, ignore_errors=True)

    print("\n" + "=" * 60)
    print("PASS %d  FAIL %d  SKIP %d" % (len(PASS), len(FAIL), len(SKIP)))
    if FAIL:
        print("失败项：")
        for f in FAIL:
            print("  - " + f)
    return 1 if FAIL else 0


# ---------------- 浏览器探针 ----------------
async def browser_checks(comment_marker, ui_mysql_ok, ui_mysql_conn):
    try:
        import websockets
    except Exception as e:
        skip("G 浏览器验证", "缺少 python websockets: %s" % e)
        return
    chrome = shutil.which("google-chrome") or shutil.which("chromium") or shutil.which("chromium-browser")
    if not chrome:
        skip("G 浏览器验证", "未找到 Chrome/Chromium")
        return
    if not (WEB / "index.html").exists():
        skip("G 浏览器验证", "web/index.html 不存在，请先 npm --prefix frontend run build")
        return
    cport = free_port()
    profile = tempfile.mkdtemp(prefix="uvcat-chrome-qs-", dir="/tmp")
    proc = subprocess.Popen(
        [chrome, "--headless=new", "--disable-gpu", "--no-sandbox",
         "--remote-debugging-port=%d" % cport, "--user-data-dir=" + profile,
         "--window-size=1440,900", "--hide-scrollbars",
         "--disable-extensions", "--no-first-run", "about:blank"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        ws_url = None
        for _ in range(100):
            try:
                with urllib.request.urlopen(
                        "http://127.0.0.1:%d/json/list" % cport, timeout=2) as rr:
                    for t in json.loads(rr.read().decode()):
                        if t.get("type") == "page":
                            ws_url = t.get("webSocketDebuggerUrl")
                            break
                if ws_url:
                    break
            except Exception:
                pass
            await asyncio.sleep(0.2)
        if not check("G0 Chrome 调试端口就绪", bool(ws_url)):
            return
        ws = await websockets.connect(ws_url, max_size=64 * 1024 * 1024)
        mid = [0]

        async def cmd(method, **params):
            mid[0] += 1
            i = mid[0]
            await ws.send(json.dumps({"id": i, "method": method, "params": params}))
            while True:
                m = json.loads(await ws.recv())
                if m.get("id") == i:
                    if "error" in m:
                        raise RuntimeError(m["error"])
                    return m.get("result", {})

        async def ev(expr):
            r = await cmd("Runtime.evaluate", expression=expr,
                          awaitPromise=True, returnByValue=True)
            if "exceptionDetails" in r:
                return None
            return r.get("result", {}).get("value")

        async def wait_for(expr, timeout=15, interval=0.15):
            t0 = time.time()
            while time.time() - t0 < timeout:
                v = await ev(expr)
                if v:
                    return v
                await asyncio.sleep(interval)
            return None

        async def key(k, code, vk):
            await cmd("Input.dispatchKeyEvent", type="keyDown", key=k,
                      code=code, windowsVirtualKeyCode=vk, nativeVirtualKeyCode=vk)
            await cmd("Input.dispatchKeyEvent", type="keyUp", key=k,
                      code=code, windowsVirtualKeyCode=vk, nativeVirtualKeyCode=vk)

        async def type_q(text):
            await ev("""(function(){
              var el=document.querySelector('#globalSearch');
              if(!el) return false;
              el.focus();
              el.value=%s;
              el.dispatchEvent(new Event('input',{bubbles:true}));
              return true;
            })()""" % json.dumps(text))
            await asyncio.sleep(0.35)
            await wait_for("document.querySelectorAll('#globalSearchPop .os-item').length > 0", 8)

        async def popup_snapshot():
            return await ev("""(function(){
              var pop=document.querySelector('#globalSearchPop');
              if(!pop) return null;
              var items=Array.from(pop.querySelectorAll('.os-item'));
              var groups=Array.from(pop.querySelectorAll('.os-group'));
              return {
                itemCount: items.length,
                cats: groups.map(function(g){return g.getAttribute('data-category');}),
                labels: groups.map(function(g){return (g.textContent||'').trim();}),
                itemCats: items.map(function(it){return it.getAttribute('data-category');}),
                itemTypes: items.map(function(it){return it.getAttribute('data-type');}),
                texts: items.map(function(it){return (it.textContent||'').trim();}),
                active: items.findIndex(function(it){return it.classList.contains('on');}),
                bg: getComputedStyle(pop).backgroundColor,
                color: getComputedStyle(pop).color,
                header: (pop.querySelector('.os-head')||{}).textContent||''
              };
            })()""")

        await cmd("Page.enable")
        await cmd("Runtime.enable")
        await cmd("Page.navigate", url=BASE + "/")
        await asyncio.sleep(0.8)
        await ev("localStorage.setItem('uvcat.token', %s); location.reload();" %
                 json.dumps(TOKEN))
        ok = await wait_for(
            "!!document.querySelector('#globalSearch') && !!document.querySelector('#treeFilter')",
            20)
        if not check("G1 登录后主界面与搜索框加载", bool(ok)):
            return
        # 等连接列表加载
        await wait_for("document.querySelectorAll('.tree-row[data-type=\"connection\"]').length > 0", 10)

        # 四类分组命中
        await type_q("qs_ui_marker")
        snap = await popup_snapshot()
        check("G2 下拉分类标题含四类且总项 ≤10",
              bool(snap) and snap["itemCount"] <= 10 and
              {"object", "history", "snippet", "backup"} <= set(snap["cats"]),
              json.dumps(snap, ensure_ascii=False)[:300] if snap else "no popup")
        if snap:
            zh_expected = {"object": "对象树", "history": "查询历史",
                           "snippet": "代码片段", "backup": "备份文件"}
            lang_now = await ev("document.documentElement.lang")
            # 切换语言并复核两套文案
            await ev("document.querySelector('#btnLang').click()")
            await asyncio.sleep(0.25)
            await type_q("qs_ui_marker")
            snap2 = await popup_snapshot()
            if snap2:
                labels_text = " | ".join(snap2["labels"])
                eng_expected = ["Objects", "Query history", "Code snippets", "Backup files"]
                if any(k in labels_text for k in eng_expected):
                    check("G3 英文分类文案", all(k in labels_text for k in eng_expected),
                          labels_text)
                    await ev("document.querySelector('#btnLang').click()")
                    await asyncio.sleep(0.25)
                    await type_q("qs_ui_marker")
                    snap3 = await popup_snapshot()
                    lbl3 = " | ".join(snap3["labels"]) if snap3 else ""
                    check("G3 中文分类文案",
                          all(v in lbl3 for v in zh_expected.values()), lbl3)
                else:
                    check("G3 中文分类文案",
                          all(v in labels_text for v in zh_expected.values()),
                          labels_text)
                    await ev("document.querySelector('#btnLang').click()")
                    await asyncio.sleep(0.25)
                    await type_q("qs_ui_marker")
                    snap3 = await popup_snapshot()
                    lbl3 = " | ".join(snap3["labels"]) if snap3 else ""
                    check("G3 英文分类文案",
                          all(k in lbl3 for k in eng_expected), lbl3)
                # 主题：点击顶栏按钮会关闭下拉，切换后重新输入查看弹层样式
                bg1 = snap3["bg"] if snap3 else ""
                await ev("document.querySelector('#btnTheme').click()")
                await asyncio.sleep(0.25)
                await type_q("qs_ui_marker")
                snap4 = await popup_snapshot()
                bg2 = snap4["bg"] if snap4 else ""
                check("G4 深浅色主题样式切换生效（使用主题变量）",
                      bool(bg1) and bool(bg2) and bg1 != bg2 and
                      bg1 not in ("rgba(0, 0, 0, 0)", "transparent") and
                      bg2 not in ("rgba(0, 0, 0, 0)", "transparent"),
                      "%s -> %s" % (bg1, bg2))

        # 最多 10 项
        await type_q("many_match")
        snap = await popup_snapshot()
        check("G5 下拉最多 10 项", bool(snap) and 0 < snap["itemCount"] <= 10,
              "count=%s" % (snap or {}).get("itemCount"))
        check("G6 最多 10 项时恰好截断为 10",
              bool(snap) and snap["itemCount"] == 10,
              "count=%s" % (snap or {}).get("itemCount"))

        # 键盘 ↑/↓ 选择 + Esc 关闭
        await type_q("qs_ui_marker")
        snap_a = await popup_snapshot()
        await ev("""(function(){
          var el=document.querySelector('#globalSearch');
          if(!el) return false;
          el.focus();
          el.dispatchEvent(new KeyboardEvent('keydown',{key:'ArrowDown',code:'ArrowDown',keyCode:40,which:40,bubbles:true,cancelable:true}));
          return true;
        })()""")
        await asyncio.sleep(0.2)
        snap_b = await popup_snapshot()
        check("G7 ↓ 键切换高亮项",
              bool(snap_a) and bool(snap_b) and
              snap_b["itemCount"] > 1 and snap_a["active"] != snap_b["active"],
              "%s -> %s" % ((snap_a or {}).get("active"), (snap_b or {}).get("active")))
        await key("Escape", "Escape", 27)
        await asyncio.sleep(0.15)
        closed = await ev("!document.querySelector('#globalSearchPop')")
        check("G8 Esc 关闭下拉", bool(closed))

        # Enter 打开历史到查询编辑器
        await type_q("qs_kb_marker")
        await ev("document.querySelector('#globalSearch').focus()")
        await key("Enter", "Enter", 13)
        got_sql = await wait_for(
            "!!document.querySelector('#sqlInput') && "
            "document.querySelector('#sqlInput').value.indexOf('qs_kb_marker') >= 0", 8)
        check("G9 Enter 打开历史并填入 SQL 编辑器", bool(got_sql))

        # 点击片段结果 -> 填入编辑器
        await type_q("qs_ui_marker_snippet")
        clicked = await ev("""(function(){
          var el=document.querySelector('#globalSearchPop .os-item[data-category="snippet"]');
          if(!el) return false;
          el.click(); return true;
        })()""")
        got_snip = await wait_for(
            "!!document.querySelector('#sqlInput') && "
            "document.querySelector('#sqlInput').value.indexOf('qs_snippet_marker') >= 0", 8)
        check("G10 点击片段结果填入编辑器", bool(clicked) and bool(got_snip))

        # 点击备份结果 -> 打开备份面板并预填筛选
        await type_q("alpha_local__main__uvb")
        clicked_bk = await ev("""(function(){
          var el=document.querySelector('#globalSearchPop .os-item[data-category="backup"]');
          if(!el) return false;
          el.click(); return true;
        })()""")
        bk_ok = await wait_for(
            "!!document.querySelector('.pane.active #bkRecentFilter') && "
            "document.querySelector('.pane.active #bkRecentFilter').value.indexOf('alpha_local') >= 0",
            10)
        check("G11 点击备份结果打开备份面板并预填筛选",
              bool(clicked_bk) and bool(bk_ok))

        # 对象树按表注释过滤（需要 MySQL 连接）
        if ui_mysql_ok:
            conn_sel = '.tree-row[data-type="connection"][data-name="%s"]' % ui_mysql_conn
            has_conn = await wait_for("!!document.querySelector(%s)" %
                                      json.dumps(conn_sel), 8)
            if has_conn:
                await ev("document.querySelector(%s).click()" % json.dumps(conn_sel))
                db_sel = '.tree-row[data-type="db"][data-name="uvcat_test"]'
                has_db = await wait_for("!!document.querySelector(%s)" %
                                        json.dumps(db_sel), 15)
                if has_db:
                    await ev("document.querySelector(%s).click()" % json.dumps(db_sel))
                    await asyncio.sleep(1.0)
                    await ev("""(function(){
                      var el=document.querySelector('#treeFilter');
                      if(!el) return false;
                      el.value=%s;
                      el.dispatchEvent(new Event('input',{bubbles:true}));
                      return true;
                    })()""" % json.dumps(comment_marker))
                    hit_tbl = await wait_for(
                        "!!document.querySelector('.tree-row[data-type=\"table\"][data-name=\"uv_qs_comment_tbl\"]')",
                        12)
                    check("G12 对象树过滤匹配表注释", bool(hit_tbl),
                          "table=%s marker=%s" % (ui_mysql_conn, comment_marker))
                    # 全局搜索合并已加载对象树：注释命中应显示表格项与“注释匹配”标注
                    await type_q(comment_marker)
                    snap_c = await popup_snapshot()
                    cmatch = False
                    if snap_c:
                        for txt in snap_c["texts"]:
                            if "uv_qs_comment_tbl" in txt and comment_marker in txt:
                                cmatch = True
                                break
                    check("G13 全局搜索合并已加载对象并标注注释匹配",
                          bool(snap_c) and cmatch and
                          any("注释匹配" in x or "Comment match" in x
                              for x in snap_c["texts"]),
                          json.dumps(snap_c, ensure_ascii=False)[:260] if snap_c else "no popup")
                    await key("Escape", "Escape", 27)
                    await ev("""(function(){
                      var el=document.querySelector('#treeFilter');
                      if(el){ el.value=''; el.dispatchEvent(new Event('input',{bubbles:true})); }
                    })()""")
                else:
                    check("G12 对象树过滤匹配表注释", False, "db node not loaded")
            else:
                check("G12 对象树过滤匹配表注释", False, "connection row missing")
        else:
            skip("G12 对象树注释过滤", "MySQL 连接未准备")

        try:
            await ws.close()
        except Exception:
            pass
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass
        shutil.rmtree(profile, ignore_errors=True)


def run_browser_checks(comment_marker, ui_mysql_ok, ui_mysql_conn):
    try:
        asyncio.run(browser_checks(comment_marker, ui_mysql_ok, ui_mysql_conn))
    except Exception as e:
        check("G 浏览器验证执行", False, "%s: %s" % (type(e).__name__, e))


if __name__ == "__main__":
    sys.exit(main())
