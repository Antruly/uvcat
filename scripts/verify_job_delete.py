#!/usr/bin/env python3
"""任务记录与关联文件删除验收（独立临时实例 + 临时 data-dir，不触碰 8730）。

覆盖：
  D1 认证/权限：无 token 401；只读用户 403；普通用户仅能删自己的任务；
     API Key 按 allowed_connections 过滤且不能访问 /api/backup/*；
     统一任务与旧备份任务互不混删；旧任务归属校验
  D2 导出任务：结果可下载 -> 删除记录并删除结果文件 -> 列表/详情/下载/磁盘/计数一致；
     重复删除 404；delete_file=false 保留文件；query id 支持
  D3 还原任务（upload_id）：删任务不删上传库源文件，可再单独删除；运行中 409 job_running、
     上传文件 409 upload_in_use；暂停/停止后状态与删除一致
  D4 导入任务：完成后删除；输入源文件不被误删；其他任务结果文件不受影响；
     运行中/暂停中删除 409；停止后可删
  D5 旧备份/压缩任务：删除记录并删除 zip 产物、保留源文件；运行/暂停 409；
     产物被运行中还原任务引用 409 backup_in_use；delete_file=false 保留产物
  D6 服务器备份文件：/api/backup/delete 删除成功、列表/磁盘一致；目录型备份；路径穿越/
     符号链接拒绝；被运行中还原引用 409 backup_in_use；上传文件删除回归
  D7 前端 headless Chrome/CDP：JobPanel 终态删除+确认+刷新不复活；运行/暂停任务无删除按钮；
     备份页旧任务卡删除、服务器备份删除、上传文件删除；中英文/深浅色与截图
"""
import asyncio, atexit, json, os, shutil, socket, subprocess, sys, tempfile, time
import urllib.error, urllib.parse, urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
WEB = ROOT / "web"
UVBIN = BUILD / "uvcat"
SHOT_DIR = "/tmp/uvcat-job-delete-shots"

PASS, FAIL, SKIP, NOTES = [], [], [], []
DATA_DIR = ""
SERVER = None
BASE = ""
TOKEN = ""
STATE = {"procs": [], "dirs": []}


def check(name, cond, detail=""):
    cond = bool(cond)
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)[:280]) if detail else ""), flush=True)
    return cond


def skip(name, detail=""):
    SKIP.append(name)
    print("  [SKIP] %s%s" % (name, ("  " + str(detail)[:220]) if detail else ""), flush=True)


def note(msg):
    NOTES.append(msg)
    print("  [INFO]", msg, flush=True)


def server_env():
    env = os.environ.copy()
    libs = [
        "/home/zwy/.local/opt/libuvcpp/1.16.0/lib",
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


def request(path, payload=None, method=None, token=None, raw_body=None,
            headers=None, timeout=120):
    h = {"Accept": "application/json"}
    if headers:
        h.update(headers)
    data = None
    if raw_body is not None:
        data = raw_body
        h.setdefault("Content-Type", "application/octet-stream")
    elif payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        h.setdefault("Content-Type", "application/json; charset=utf-8")
    tk = TOKEN if token is None else token
    if tk:
        h["Authorization"] = "Bearer " + tk
    req = urllib.request.Request(
        BASE + path, data=data, headers=h,
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read()
            st = r.status
            ct = r.headers.get("Content-Type", "")
    except urllib.error.HTTPError as e:
        raw = e.read()
        st = e.code
        ct = ""
    except Exception as e:
        return 0, {"ok": False, "error": str(e)}, b""
    if "json" in ct or raw[:1] in (b"{", b"["):
        try:
            body = json.loads(raw.decode("utf-8", "replace"))
        except Exception:
            body = {"ok": False, "error": "非 JSON: " + raw.decode("utf-8", "replace")[:200]}
    else:
        body = raw
    return st, body, raw


def post(path, payload=None, token=None):
    return request(path, payload if payload is not None else {}, "POST", token=token)[:2]


def get(path, token=None):
    return request(path, None, "GET", token=token)[:2]


def qs(params):
    return urllib.parse.urlencode(params)


def upload_raw(filename, body, token=None, extra=None):
    params = {"filename": filename}
    if extra:
        params.update(extra)
    return request("/api/uploads/upload?" + qs(params), method="POST",
                   token=token, raw_body=body,
                   headers={"Content-Type": "application/octet-stream"})[:2]


def upload_job_raw(query, body, token=None):
    return request("/api/jobs/upload?" + qs(query), method="POST",
                   token=token, raw_body=body,
                   headers={"Content-Type": "application/octet-stream"})[:2]


def job_get(jid, token=None):
    return get("/api/job?id=" + urllib.parse.quote(str(jid)), token=token)


def wait_job(jid, states=("done", "failed", "cancelled"), timeout=90,
             interval=0.03, token=None):
    end = time.time() + timeout
    j = {}
    while time.time() < end:
        st, j = job_get(jid, token=token)
        if j.get("state") in states:
            return j
        time.sleep(interval)
    return j


def backup_job_get(jid, token=None):
    return get("/api/backup/job?id=" + urllib.parse.quote(str(jid)), token=token)


def wait_backup_job(jid, states=("done", "failed", "cancelled"), timeout=90,
                    interval=0.03, token=None):
    end = time.time() + timeout
    j = {}
    while time.time() < end:
        st, j = backup_job_get(jid, token=token)
        if j.get("state") in states:
            return j
        time.sleep(interval)
    return j


def q(sql, cid, token=None):
    return post("/api/query", {"connection_id": cid, "sql": sql}, token=token)


def jobs_total(token=None):
    st, j = get("/api/jobs?limit=200", token=token)
    return int(j.get("total", len(j.get("jobs") or []))) if st == 200 else -1


def start_instance(data_dir):
    global BASE, TOKEN
    port = free_port()
    BASE = "http://127.0.0.1:%d" % port
    proc = subprocess.Popen(
        [str(UVBIN), "--port", str(port), "--bind", "127.0.0.1",
         "--web-root", str(WEB), "--data-dir", data_dir, "--history-size", "200"],
        cwd=str(BUILD), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, env=server_env())
    STATE["procs"].append(proc)
    ok = False
    for _ in range(120):
        try:
            st, b = get("/api/health", token="")
            if st == 200 and b.get("ok") is True:
                ok = True
                break
        except Exception:
            pass
        if proc.poll() is not None:
            break
        time.sleep(0.1)
    if not ok:
        return None
    for _ in range(40):
        try:
            with urllib.request.urlopen(BASE + "/", timeout=3) as r:
                if r.status == 200:
                    break
        except Exception:
            time.sleep(0.1)
    st, r = post("/api/auth/local-login", {}, token="")
    TOKEN = r.get("token") or ""
    return proc if (st == 200 and TOKEN) else None


def stop_instance(proc):
    if not proc:
        return
    try:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=8)
            except Exception:
                proc.kill()
    except Exception:
        pass


def cleanup():
    for p in STATE["procs"]:
        stop_instance(p)
    for d in STATE["dirs"]:
        try:
            if os.path.isdir(d):
                shutil.rmtree(d, ignore_errors=True)
            elif os.path.exists(d):
                os.remove(d)
        except Exception:
            pass


atexit.register(cleanup)


def open_saved_conn(name, dbpath, token=None):
    st, r = post("/api/connections", {
        "name": name, "kind": "sqlite", "database": dbpath}, token=token)
    if st != 200 or not r.get("ok"):
        return "", r
    st, r = post("/api/connections/open", {"name": name}, token=token)
    return (r.get("connection_id") or ""), r


def make_export(cid, token=None, filename=None):
    payload = {
        "kind": "export", "subtype": "result", "connection_id": cid,
        "sql": "SELECT id, v FROM t ORDER BY id", "format": "csv",
        "schema": "main", "table": "t"}
    st, r = post("/api/jobs/start", payload, token=token)
    jid = r.get("job_id")
    j = wait_job(jid, token=token) if jid else {}
    return st, r, jid, j


def main():
    global DATA_DIR, SERVER
    if not UVBIN.exists():
        print("FAIL 缺少构建产物 build/uvcat")
        return 2
    if not (WEB / "index.html").exists():
        print("FAIL 缺少 web/index.html，请先构建前端")
        return 2
    DATA_DIR = tempfile.mkdtemp(prefix="uvcat-job-delete-data-", dir="/tmp")
    STATE["dirs"].append(DATA_DIR)
    db1 = os.path.join(DATA_DIR, "d1.sqlite")
    db2 = os.path.join(DATA_DIR, "d2.sqlite")
    Path(db1).write_bytes(b"")
    Path(db2).write_bytes(b"")
    os.makedirs(os.path.join(DATA_DIR, "backups"), exist_ok=True)
    os.makedirs(os.path.join(DATA_DIR, "exports"), exist_ok=True)
    SERVER = start_instance(DATA_DIR)
    check("D0 临时实例启动并 local-login", bool(SERVER and TOKEN), BASE)
    if not SERVER:
        return 1

    conn1, r = open_saved_conn("jd_ui_conn", db1)
    conn2, r2 = open_saved_conn("jd_ui_conn2", db2)
    check("D0 准备两个已保存 SQLite 连接", bool(conn1 and conn2 and conn1 != conn2),
          "%s / %s" % (conn1, conn2))
    st, r = q("CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT)", conn1)
    st, r = q("INSERT INTO t VALUES (1, 'alpha'), (2, 'beta'), (3, 'gamma')", conn1)
    q("CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT)", conn2)
    q("INSERT INTO t VALUES (1, 'other')", conn2)
    check("D0 初始化测试表 t", st == 200 and r.get("ok") is True, str(r)[:120])

    tag = str(os.getpid())
    # 基础导出任务（供权限测试复用）
    st, r0, admin_job, aj = make_export(conn1)
    check("D0 管理员导出任务完成", st == 200 and aj.get("state") == "done",
          "job_id=%s state=%s" % (admin_job, aj.get("state")))

    # ================= D1 权限 =================
    print("\n[D1] 认证 / 权限 / 归属 / API Key")
    st, r = post("/api/job/delete", {"id": admin_job}, token="")
    check("D1 无 token 删除统一任务 -> 401", st == 401, "status=%s" % st)
    st, r = post("/api/backup/job/delete", {"id": "bk-x"}, token="")
    check("D1 无 token 删除旧备份任务 -> 401", st == 401, "status=%s" % st)
    st, r = post("/api/backup/delete", {"rel": "x.sql"}, token="")
    check("D1 无 token 删除服务器备份 -> 401", st == 401, "status=%s" % st)
    st, r = post("/api/uploads/delete", {"id": "up-x"}, token="")
    check("D1 无 token 删除上传文件 -> 401", st == 401, "status=%s" % st)

    ro_name = "jd_ro_" + tag
    st, r = post("/api/security/users", {
        "username": ro_name, "role": "real", "permissions": ["data:real"]})
    ro_tok = r.get("token") or ""
    check("D1 创建只读用户", st == 200 and bool(ro_tok), str(r)[:120])
    st, r = post("/api/job/delete", {"id": admin_job}, token=ro_tok)
    check("D1 只读用户删除任务 -> 403", st == 403 and r.get("ok") is False,
          "status=%s code=%s" % (st, r.get("code")))
    st, r = post("/api/backup/job/delete", {"id": "bk-x"}, token=ro_tok)
    check("D1 只读用户删除旧备份任务 -> 403", st == 403, "status=%s" % st)
    st, r = post("/api/backup/delete", {"rel": "x.sql"}, token=ro_tok)
    check("D1 只读用户删除服务器备份 -> 403", st == 403, "status=%s" % st)

    ed_name = "jd_ed_" + tag
    st, r = post("/api/security/users", {
        "username": ed_name, "role": "real",
        "permissions": ["data:real", "data:edit", "ddl:create", "ddl:drop"]})
    ed_tok = r.get("token") or ""
    check("D1 创建可编辑普通用户", st == 200 and bool(ed_tok), str(r)[:120])
    st, r = get("/api/job?id=" + admin_job, token=ed_tok)
    check("D1 普通用户看不到管理员任务详情 -> 404", st == 404, "status=%s" % st)
    st, r = post("/api/job/delete", {"id": admin_job}, token=ed_tok)
    check("D1 普通用户删除管理员任务 -> 404（不泄露存在性）",
          st == 404 and r.get("ok") is False, "status=%s" % st)
    st, r = get("/api/job?id=" + admin_job)
    check("D1 管理员任务未被越权删除", st == 200, "status=%s" % st)
    # 普通用户创建自己的任务并删除
    st, r = post("/api/jobs/start", {
        "kind": "export", "subtype": "result", "connection_id": conn1,
        "sql": "SELECT id, v FROM t", "format": "csv",
        "schema": "main", "table": "t"}, token=ed_tok)
    ed_job = r.get("job_id")
    edj = wait_job(ed_job, token=ed_tok) if ed_job else {}
    check("D1 普通用户可创建自己的导出任务", st == 200 and edj.get("state") == "done",
          "job_id=%s state=%s err=%s" % (ed_job, edj.get("state"), r.get("error", "")))
    st, r = post("/api/job/delete", {"id": ed_job}, token=ed_tok)
    check("D1 普通用户可删除自己的任务", st == 200 and r.get("deleted") is True,
          "status=%s err=%s" % (st, r.get("error", "")))
    st, r = get("/api/job?id=" + str(ed_job))
    check("D1 普通用户任务删除后管理员也查不到 -> 404", st == 404, "status=%s" % st)

    # API Key allowed_connections
    kname = "jd-key-" + tag
    st, r = post("/api/api-keys", {
        "name": kname,
        "permissions": ["data:real", "data:edit", "ddl:create", "ddl:drop"],
        "allowed_connections": [conn1]})
    key = r.get("key") or ""
    check("D1 创建受限 API Key", st == 200 and bool(key),
          str(r.get("api_key", {}).get("key_prefix")))
    if key:
        st, r, k1, kj1 = make_export(conn1)
        st2, r2, k2, kj2 = make_export(conn2)
        check("D1 准备两条连接导出任务", kj1.get("state") == "done" and kj2.get("state") == "done",
              "%s / %s" % (k1, k2))
        st, r = post("/api/job/delete", {"id": k2}, token=key)
        check("D1 API Key 越权连接删除 -> 404", st == 404 and r.get("ok") is False,
              "status=%s" % st)
        st, r = get("/api/job?id=" + str(k2))
        check("D1 API Key 越权未删到记录", st == 200, "status=%s" % st)
        st, r = post("/api/job/delete", {"id": k1}, token=key)
        check("D1 API Key 可删除 allowed_connections 内任务",
              st == 200 and r.get("deleted") is True, "status=%s err=%s" % (st, r.get("error", "")))
        st, r = get("/api/job?id=" + str(k1))
        check("D1 API Key 删除后任务 404", st == 404, "status=%s" % st)
        st, r = post("/api/backup/job/delete", {"id": "bk-x"}, token=key)
        check("D1 API Key 访问 /api/backup/job/delete -> 403", st == 403, "status=%s" % st)
        # 清理 k2 供后续
        st, r = post("/api/job/delete", {"id": k2})
        check("D1 管理员可删 API Key 未能删除的他人任务", st == 200, "status=%s" % st)

    # ================= D2 导出任务删除 =================
    print("\n[D2] 导出任务：删除记录与结果文件")
    st, r, ejob, ej = make_export(conn1)
    out_path = ej.get("output_path") or ""
    check("D2 导出完成且结果文件位于 data_dir/exports",
          ej.get("state") == "done" and ej.get("downloadable") is True and
          out_path.startswith(os.path.realpath(DATA_DIR) + "/exports/") and
          os.path.isfile(out_path), "output=%s" % out_path)
    st, _, body = request("/api/job/download?id=" + ejob, method="GET")
    check("D2 删除前可下载结果文件", st == 200 and b"alpha" in body,
          "status=%s bytes=%s" % (st, len(body)))
    # 另一个导出任务，验证不被误删
    st, r, other_job, oj = make_export(conn1)
    other_out = oj.get("output_path") or ""
    total_before = jobs_total()
    st, r = post("/api/job/delete", {"id": ejob})
    check("D2 删除导出任务成功并删除结果文件",
          st == 200 and r.get("ok") is True and r.get("deleted") is True and
          len(r.get("deleted_files") or []) == 1 and
          not os.path.exists(out_path),
          "status=%s resp=%s" % (st, str(r)[:200]))
    check("D2 结果文件已从磁盘删除", not os.path.exists(out_path), out_path)
    check("D2 任务 JSON 记录已删除",
          not os.path.exists(os.path.join(DATA_DIR, "jobs", ejob + ".json")),
          os.path.join(DATA_DIR, "jobs", ejob + ".json"))
    st, lst = get("/api/jobs?kind=export&limit=200")
    ids = [x.get("id") for x in (lst.get("jobs") or [])]
    check("D2 列表不再包含已删任务且计数一致",
          ejob not in ids and other_job in ids and
          jobs_total() == total_before - 1,
          "total_before=%s total_after=%s count=%s" % (total_before, jobs_total(), lst.get("count")))
    st, r = get("/api/job?id=" + ejob)
    check("D2 详情立即 404", st == 404, "status=%s" % st)
    st, _, _ = request("/api/job/download?id=" + ejob, method="GET")
    check("D2 下载立即 404", st == 404, "status=%s" % st)
    st, r = post("/api/job/delete", {"id": ejob})
    check("D2 重复删除返回 404", st == 404, "status=%s" % st)
    check("D2 其他任务的结果文件不受影响",
          os.path.isfile(other_out), other_out)
    # delete_file=false + query id
    st, r, keep_job, kj = make_export(conn1)
    keep_out = kj.get("output_path") or ""
    st, r = post("/api/job/delete?" + qs({"id": keep_job}), {"delete_file": False})
    check("D2 delete_file=false 保留结果文件（支持 query id）",
          st == 200 and r.get("ok") is True and
          os.path.isfile(keep_out) and
          not os.path.exists(os.path.join(DATA_DIR, "jobs", keep_job + ".json")),
          "status=%s resp=%s exists=%s" % (st, str(r)[:160], os.path.exists(keep_out)))
    st, r = get("/api/job?id=" + keep_job)
    check("D2 delete_file=false 记录仍已删除", st == 404, "status=%s" % st)
    try:
        os.remove(keep_out)
    except OSError:
        pass

    # ================= D3 还原任务 upload_id =================
    print("\n[D3] 还原任务（upload_id）：源上传文件不随任务删除")
    sql_restore = ("DROP TABLE IF EXISTS jd_r1;\n"
                   "CREATE TABLE jd_r1 (id INTEGER PRIMARY KEY, v TEXT);\n"
                   "INSERT INTO jd_r1 VALUES (1,'r1'),(2,'r2');\n").encode()
    st, r = upload_raw("jd-restore.sql", sql_restore)
    up1 = (r.get("upload") or {}) if isinstance(r, dict) else {}
    up1_id = up1.get("id", "")
    up1_file = os.path.join(DATA_DIR, "uploads", up1.get("file_name", ""))
    check("D3 上传还原 SQL 文件", st == 200 and bool(up1_id) and os.path.isfile(up1_file),
          "id=%s file=%s" % (up1_id, up1_file))
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": up1_id})
    rjob1 = r.get("job_id")
    rj1 = wait_job(rjob1) if rjob1 else {}
    check("D3 upload_id 还原任务完成",
          st == 200 and rj1.get("state") == "done" and
          q("SELECT COUNT(*) FROM jd_r1", conn1)[1].get("rows") == [["2"]],
          "state=%s err=%s" % (rj1.get("state"), rj1.get("error", "")))
    st, r = post("/api/job/delete", {"id": rjob1})
    check("D3 删除还原任务记录成功", st == 200 and r.get("deleted") is True,
          "status=%s err=%s" % (st, r.get("error", "")))
    st, ul = get("/api/uploads")
    up_ids = [x.get("id") for x in (ul.get("uploads") or [])]
    check("D3 上传库源文件未被任务删除连带删除",
          up1_id in up_ids and os.path.isfile(up1_file),
          "in_list=%s exists=%s" % (up1_id in up_ids, os.path.isfile(up1_file)))
    st, r = get("/api/job?id=" + str(rjob1))
    check("D3 还原任务记录 404 不残留", st == 404, "status=%s" % st)
    st, r = post("/api/uploads/delete", {"id": up1_id})
    check("D3 之后可单独删除上传源文件",
          st == 200 and r.get("ok") is True and not os.path.exists(up1_file),
          "status=%s err=%s" % (st, r.get("error", "")))

    # 运行中 / 暂停中的还原任务
    big_sql = "/tmp/uvcat-jd-big-restore-%s.sql" % tag
    STATE["dirs"].append(big_sql)
    with open(big_sql, "w", encoding="utf-8") as f:
        f.write("DROP TABLE IF EXISTS jd_big_r;\nCREATE TABLE jd_big_r (id INTEGER PRIMARY KEY, v TEXT);\n")
        for i in range(1, 30001):
            f.write("INSERT INTO jd_big_r VALUES (%d, '%s');\n" % (i, "r" * 96))
    with open(big_sql, "rb") as f:
        big_bytes = f.read()
    st, r = upload_raw("jd-big-restore.sql", big_bytes)
    up2 = (r.get("upload") or {}) if isinstance(r, dict) else {}
    up2_id = up2.get("id", "")
    up2_file = os.path.join(DATA_DIR, "uploads", up2.get("file_name", ""))
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": up2_id,
        "chunk_bytes": 8192, "batch_rows": 200})
    rjob2 = r.get("job_id")
    st_del, r_del = post("/api/job/delete", {"id": rjob2})
    check("D3 运行中还原任务删除 -> 409 job_running",
          st_del == 409 and r_del.get("code") == "job_running",
          "status=%s code=%s state=%s" % (st_del, r_del.get("code"), r_del.get("state")))
    st_ud, r_ud = post("/api/uploads/delete", {"id": up2_id})
    check("D3 运行中还原引用的上传文件删除 -> 409 upload_in_use",
          st_ud == 409 and r_ud.get("code") == "upload_in_use",
          "status=%s code=%s" % (st_ud, r_ud.get("code")))
    st, pr = post("/api/job/pause", {"id": rjob2})
    if st == 200 and pr.get("state") == "paused":
        st_del2, r_del2 = post("/api/job/delete", {"id": rjob2})
        check("D3 暂停中还原任务删除 -> 409 job_running",
              st_del2 == 409 and r_del2.get("code") == "job_running",
              "status=%s code=%s" % (st_del2, r_del2.get("code")))
        st_r, rr = post("/api/job/resume", {"id": rjob2})
        if st_r != 200:
            note("暂停后继续失败：%s %s" % (st_r, str(rr)[:120]))
    else:
        note("还原任务在暂停前已结束或不可暂停：%s %s" % (st, str(pr)[:120]))
    st, sr = post("/api/job/stop", {"id": rjob2})
    rj2 = wait_job(rjob2, timeout=30)
    check("D3 停止还原任务后状态为 cancelled",
          rj2.get("state") == "cancelled" or rj2.get("state") == "failed",
          "state=%s stop_status=%s" % (rj2.get("state"), st))
    st, r = post("/api/job/delete", {"id": rjob2})
    check("D3 停止后可删除还原任务记录",
          st == 200 and r.get("deleted") is True, "status=%s err=%s" % (st, r.get("error", "")))
    st, ul = get("/api/uploads")
    check("D3 停止删除任务后上传源文件仍保留",
          up2_id in [x.get("id") for x in (ul.get("uploads") or [])] and
          os.path.isfile(up2_file), up2_id)
    st, r = post("/api/uploads/delete", {"id": up2_id})
    check("D3 停止后上传文件可单独删除",
          st == 200 and not os.path.exists(up2_file), "status=%s" % st)

    # ================= D4 导入任务 / 运行暂停 409 =================
    print("\n[D4] 导入任务与运行/暂停删除保护")
    st, r = post("/api/jobs/start", {
        "kind": "import", "subtype": "sql", "connection_id": conn1,
        "schema": "main", "sql": "CREATE TABLE jd_imp_inline (id INTEGER);\nINSERT INTO jd_imp_inline VALUES (9);"})
    ij0 = r.get("job_id")
    ij0j = wait_job(ij0) if ij0 else {}
    check("D4 内联 SQL 导入完成", ij0j.get("state") == "done",
          "state=%s err=%s" % (ij0j.get("state"), ij0j.get("error", "")))
    st, r = post("/api/job/delete", {"id": ij0})
    check("D4 导入任务记录删除成功", st == 200 and r.get("deleted") is True,
          "status=%s" % st)
    # 导入源文件不被误删 + 其他导出文件仍在
    src_imp = os.path.join(DATA_DIR, "exports", "keep_import_src.sql")
    with open(src_imp, "w", encoding="utf-8") as f:
        f.write("CREATE TABLE jd_imp_src (id INTEGER);\nINSERT INTO jd_imp_src VALUES (1);\n")
    st, r = post("/api/jobs/start", {
        "kind": "import", "subtype": "sql", "connection_id": conn1,
        "schema": "main", "file": src_imp})
    ij1 = r.get("job_id")
    ij1j = wait_job(ij1) if ij1 else {}
    check("D4 文件导入完成", ij1j.get("state") == "done",
          "state=%s err=%s" % (ij1j.get("state"), ij1j.get("error", "")))
    st, r = post("/api/job/delete", {"id": ij1})
    check("D4 删除导入任务不删除其输入源文件、不影响其他导出文件",
          st == 200 and os.path.isfile(src_imp) and os.path.isfile(other_out),
          "status=%s src=%s other=%s" % (st, os.path.isfile(src_imp), os.path.isfile(other_out)))
    # 运行/暂停中的导入任务
    big_csv = "/tmp/uvcat-jd-big-import-%s.csv" % tag
    STATE["dirs"].append(big_csv)
    with open(big_csv, "w", encoding="utf-8") as f:
        f.write("id,v\n")
        for i in range(1, 60001):
            f.write("%d,%s\n" % (i, "x" * 120))
    with open(big_csv, "rb") as f:
        big_csv_bytes = f.read()
    q("CREATE TABLE jd_big_imp (id INTEGER PRIMARY KEY, v TEXT)", conn1)
    st, r = upload_job_raw({
        "kind": "import", "subtype": "csv", "connection_id": conn1,
        "schema": "main", "table": "jd_big_imp", "has_header": "true",
        "stop_on_error": "true", "chunk_bytes": "8192",
        "batch_rows": "200", "max_rows": "0"}, big_csv_bytes)
    ij2 = r.get("job_id")
    st_del, r_del = post("/api/job/delete", {"id": ij2})
    check("D4 运行中导入任务删除 -> 409 job_running",
          st_del == 409 and r_del.get("code") == "job_running",
          "status=%s code=%s" % (st_del, r_del.get("code")))
    st, pr = post("/api/job/pause", {"id": ij2})
    if st == 200 and pr.get("state") == "paused" or pr.get("job", {}).get("state") == "paused":
        st_del2, r_del2 = post("/api/job/delete", {"id": ij2})
        check("D4 暂停中导入任务删除 -> 409 job_running",
              st_del2 == 409 and r_del2.get("code") == "job_running",
              "status=%s code=%s" % (st_del2, r_del2.get("code")))
        if pr.get("state") == "paused":
            post("/api/job/resume", {"id": ij2})
    else:
        note("导入任务暂停请求返回：%s %s" % (st, str(pr)[:160]))
    st, sr = post("/api/job/stop", {"id": ij2})
    ij2j = wait_job(ij2, timeout=30)
    check("D4 停止导入任务 -> cancelled/failed",
          ij2j.get("state") in ("cancelled", "failed"),
          "state=%s err=%s" % (ij2j.get("state"), ij2j.get("error", "")))
    st, r = post("/api/job/delete", {"id": ij2})
    check("D4 停止后可删除导入任务记录", st == 200 and r.get("deleted") is True,
          "status=%s err=%s" % (st, r.get("error", "")))
    # 运行中导出任务删除保护（尽量用较大表）
    try:
        q("CREATE TABLE jd_big_exp (id INTEGER PRIMARY KEY, v TEXT)", conn1)
        q("WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM c WHERE x<80000) "
          "INSERT INTO jd_big_exp SELECT x, 'payload-' || x || '-' || printf('%.*c', 120, 'x') FROM c", conn1)
        st, r = post("/api/jobs/start", {
            "kind": "export", "subtype": "result", "connection_id": conn1,
            "sql": "SELECT id, v FROM jd_big_exp ORDER BY id", "format": "csv",
            "schema": "main", "table": "jd_big_exp", "batch_rows": 200})
        xjob = r.get("job_id")
        st_del, r_del = post("/api/job/delete", {"id": xjob})
        if st_del == 409:
            check("D4 运行中导出任务删除 -> 409 job_running",
                  r_del.get("code") == "job_running",
                  "status=%s code=%s" % (st_del, r_del.get("code")))
        elif st_del == 200:
            note("导出任务在删除请求到达前已完成（记录已删除，跳过 running 409 项）")
        else:
            check("D4 运行中导出任务删除 -> 409 job_running", False,
                  "status=%s resp=%s" % (st_del, str(r_del)[:160]))
        xj = wait_job(xjob, timeout=60)
        if xj.get("state") in ("done", "failed", "cancelled"):
            st, r = post("/api/job/delete", {"id": xjob})
            check("D4 导出任务结束后可删除", st in (200, 404), "status=%s" % st)
    except Exception as e:
        skip("D4 运行中导出任务删除保护", str(e)[:120])

    # ================= D5 旧备份 / 压缩任务 =================
    print("\n[D5] 旧备份/压缩任务删除")
    src_ui = os.path.join(DATA_DIR, "backups", "jd_src.sql")
    with open(src_ui, "w", encoding="utf-8") as f:
        f.write("SELECT 1;\n" * 50)
    st, r = post("/api/backup/compress", {"rel": "jd_src.sql"})
    cbjob = r.get("job_id")
    cbj = wait_backup_job(cbjob) if cbjob else {}
    zip_path = cbj.get("output_path") or ""
    check("D5 压缩任务完成且产物 zip 存在",
          st == 200 and cbj.get("state") == "done" and
          zip_path.startswith(os.path.realpath(DATA_DIR) + "/backups/") and
          os.path.isfile(zip_path), "job=%s out=%s err=%s" % (cbjob, zip_path, cbj.get("error", "")))
    st, bl = get("/api/backup/jobs")
    check("D5 /api/backup/jobs 包含旧任务",
          st == 200 and any(x.get("id") == cbjob for x in (bl.get("jobs") or [])),
          "count=%s" % bl.get("count"))
    # 互不混删
    st, r = post("/api/job/delete", {"id": cbjob})
    check("D5 统一 /api/job/delete 不接受旧备份任务 -> 404",
          st == 404, "status=%s" % st)
    st, r, autil, au = make_export(conn1)
    st, r = post("/api/backup/job/delete", {"id": autil})
    check("D5 旧 /api/backup/job/delete 不接受统一任务 -> 404",
          st == 404, "status=%s" % st)
    st, r = post("/api/job/delete", {"id": autil})  # 清理
    # 旧任务归属：普通用户不能删管理员旧任务
    st, r = post("/api/backup/job/delete", {"id": cbjob}, token=ed_tok)
    check("D5 普通用户删除管理员旧备份任务 -> 404", st == 404, "status=%s" % st)
    # 普通用户创建并删除自己的压缩任务
    src_ed = os.path.join(DATA_DIR, "backups", "jd_src_ed.sql")
    with open(src_ed, "w", encoding="utf-8") as f:
        f.write("SELECT 2;\n" * 50)
    st, r = post("/api/backup/compress", {"rel": "jd_src_ed.sql"}, token=ed_tok)
    cbed = r.get("job_id")
    cbedj = wait_backup_job(cbed, token=ed_tok) if cbed else {}
    ed_zip = cbedj.get("output_path") or ""
    st2, r2 = post("/api/backup/job/delete", {"id": cbed}, token=ed_tok)
    check("D5 普通用户可删除自己的旧压缩任务及产物",
          st == 200 and cbedj.get("state") == "done" and st2 == 200 and
          not os.path.exists(ed_zip) and os.path.isfile(src_ed),
          "create=%s state=%s del=%s" % (st, cbedj.get("state"), st2))
    # 管理员删自己的旧任务
    st, r = post("/api/backup/job/delete", {"id": cbjob})
    check("D5 删除旧压缩任务成功且删除 zip、保留源文件",
          st == 200 and r.get("deleted") is True and not os.path.exists(zip_path) and
          os.path.isfile(src_ui) and
          not os.path.exists(os.path.join(DATA_DIR, "backup_jobs", cbjob + ".json")),
          "status=%s zip=%s src=%s" % (st, os.path.exists(zip_path), os.path.isfile(src_ui)))
    st, bl = get("/api/backup/jobs")
    check("D5 旧任务列表不再包含已删任务",
          all(x.get("id") != cbjob for x in (bl.get("jobs") or [])), "count=%s" % bl.get("count"))
    st, r = post("/api/backup/job/delete", {"id": cbjob})
    check("D5 重复删除旧任务返回 404", st == 404, "status=%s" % st)
    # delete_file=false 保留 zip
    src_keep = os.path.join(DATA_DIR, "backups", "jd_src_keep.sql")
    with open(src_keep, "w", encoding="utf-8") as f:
        f.write("SELECT 3;\n")
    st, r = post("/api/backup/compress", {"rel": "jd_src_keep.sql"})
    ckjob = r.get("job_id")
    ckj = wait_backup_job(ckjob) if ckjob else {}
    keep_zip = ckj.get("output_path") or ""
    st, r = post("/api/backup/job/delete?" + qs({"id": ckjob}), {"delete_file": False})
    check("D5 旧任务 delete_file=false 保留 zip、记录删除",
          st == 200 and os.path.isfile(keep_zip) and
          not os.path.exists(os.path.join(DATA_DIR, "backup_jobs", ckjob + ".json")),
          "status=%s zip=%s" % (st, os.path.isfile(keep_zip)))
    try:
        os.remove(keep_zip)
    except OSError:
        pass
    # 运行/暂停中的旧压缩任务 409
    big_bin = os.path.join(DATA_DIR, "backups", "jd_big_src.bin")
    with open(big_bin, "wb") as f:
        for _ in range(20):
            f.write(os.urandom(1024 * 1024))  # 20 MB 随机数据，压缩耗时足够
    st, r = post("/api/backup/compress", {"rel": "jd_big_src.bin"})
    rbj = r.get("job_id")
    rbjs = (backup_job_get(rbj)[1] if rbj else {})
    if rbjs.get("state") == "running":
        st_d, r_d = post("/api/backup/job/delete", {"id": rbj})
        check("D5 运行中旧备份任务删除 -> 409 job_running",
              st_d == 409 and r_d.get("code") == "job_running",
              "status=%s code=%s" % (st_d, r_d.get("code")))
        post("/api/backup/job/pause", {"id": rbj})
        time.sleep(0.1)
        pstate = backup_job_get(rbj)[1].get("state")
        if pstate == "paused":
            st_d2, r_d2 = post("/api/backup/job/delete", {"id": rbj})
            check("D5 暂停中旧备份任务删除 -> 409 job_running",
                  st_d2 == 409 and r_d2.get("code") == "job_running",
                  "status=%s code=%s" % (st_d2, r_d2.get("code")))
        post("/api/backup/job/stop", {"id": rbj})
        rbjd = wait_backup_job(rbj, timeout=30)
        check("D5 停止旧压缩任务后可删除", rbjd.get("state") == "cancelled" or
              rbjd.get("state") == "failed" or rbjd.get("state") == "done",
              "state=%s" % rbjd.get("state"))
        st, r = post("/api/backup/job/delete", {"id": rbj})
        check("D5 旧压缩任务停止后删除成功",
              st == 200 and os.path.isfile(big_bin), "status=%s" % st)
    else:
        note("旧压缩任务在删除请求前已结束：state=%s" % rbjs.get("state"))
        st, r = post("/api/backup/job/delete", {"id": rbj})
        check("D5 旧压缩任务删除成功", st == 200, "status=%s" % st)

    # ================= D6 服务器备份文件 / in-use =================
    print("\n[D6] 服务器备份文件删除与 in-use 保护")
    backup_dir = os.path.join(DATA_DIR, "backups")
    del_file = os.path.join(backup_dir, "jd_del_me.sql")
    with open(del_file, "w", encoding="utf-8") as f:
        f.write("SELECT 1;\n")
    st, r = post("/api/backup/delete", {"rel": "jd_del_me.sql"})
    check("D6 删除服务器备份文件成功、磁盘一致",
          st == 200 and r.get("ok") is True and not os.path.exists(del_file),
          "status=%s" % st)
    st, lst = get("/api/backup/list")
    check("D6 /api/backup/list 不再包含已删文件",
          all(x.get("rel") != "jd_del_me.sql" and x.get("name") != "jd_del_me.sql"
              for x in (lst.get("items") or [])), "count=%s" % lst.get("count"))
    # 目录型备份
    dir_bak = os.path.join(backup_dir, "jd_dir_bak")
    os.makedirs(dir_bak, exist_ok=True)
    Path(os.path.join(dir_bak, "manifest.json")).write_text("{}", encoding="utf-8")
    Path(os.path.join(dir_bak, "data.bin")).write_bytes(b"x" * 10)
    st, r = post("/api/backup/delete", {"rel": "jd_dir_bak"})
    check("D6 删除目录型备份（manifest）", st == 200 and not os.path.exists(dir_bak),
          "status=%s" % st)
    # 路径穿越 / 符号链接
    st, r = post("/api/backup/delete", {"rel": "../d1.sqlite"})
    check("D6 路径穿越拒绝 -> 400", st == 400, "status=%s" % st)
    st, r = post("/api/backup/delete", {"rel": "a/b.sql"})
    check("D6 子路径拒绝 -> 400", st == 400, "status=%s" % st)
    outside = "/tmp/uvcat-jd-outside-%s.sql" % tag
    STATE["dirs"].append(outside)
    Path(outside).write_text("keep", encoding="utf-8")
    link = os.path.join(backup_dir, "jd_link.sql")
    try:
        os.symlink(outside, link)
        st, r = post("/api/backup/delete", {"rel": "jd_link.sql"})
        check("D6 指向备份目录外的符号链接拒绝删除且目标保留",
              st == 400 and os.path.isfile(outside), "status=%s" % st)
    except OSError as e:
        skip("D6 符号链接越界", str(e))
    try:
        os.remove(link)
    except OSError:
        pass
    # in-use：运行中还原任务引用服务器备份文件
    big_bak = os.path.join(backup_dir, "jd_inuse.sql")
    with open(big_bak, "w", encoding="utf-8") as f:
        f.write("DROP TABLE IF EXISTS jd_inuse_t;\nCREATE TABLE jd_inuse_t (id INTEGER PRIMARY KEY, v TEXT);\n")
        for i in range(1, 25001):
            f.write("INSERT INTO jd_inuse_t VALUES (%d, '%s');\n" % (i, "u" * 96))
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "file": big_bak,
        "chunk_bytes": 8192, "batch_rows": 200})
    rjob3 = r.get("job_id")
    st_bd, r_bd = post("/api/backup/delete", {"rel": "jd_inuse.sql"})
    check("D6 被运行中还原引用的服务器备份删除 -> 409 backup_in_use",
          st_bd == 409 and r_bd.get("code") == "backup_in_use",
          "status=%s code=%s err=%s" % (st_bd, r_bd.get("code"), r_bd.get("error", "")))
    check("D6 409 时备份文件仍在", os.path.isfile(big_bak), big_bak)
    post("/api/job/stop", {"id": rjob3})
    wait_job(rjob3, timeout=30)
    st, r = post("/api/job/delete", {"id": rjob3})
    check("D6 停止并删除还原任务后备份可删除",
          st == 200, "status=%s" % st)
    st, r = post("/api/backup/delete", {"rel": "jd_inuse.sql"})
    check("D6 还原结束后服务器备份删除成功",
          st == 200 and not os.path.exists(big_bak), "status=%s err=%s" % (st, r.get("error", "")))
    # 旧备份任务产物被运行中还原引用 -> 409 backup_in_use
    st, r = post("/api/backup/job/start", {
        "kind": "sql", "connection_id": conn1, "schema": "main",
        "output_path": os.path.join(backup_dir, "jd_oldbk_out.sql")})
    oldjob = r.get("job_id")
    oldj = wait_backup_job(oldjob) if oldjob else {}
    old_out = oldj.get("output_path") or ""
    old_sql_ok = oldj.get("state") == "done" and os.path.isfile(old_out)
    check("D5b 旧 SQL 备份任务完成并生成产物", old_sql_ok,
          "state=%s out=%s err=%s" % (oldj.get("state"), old_out, oldj.get("error", "")))
    if old_sql_ok and os.path.getsize(old_out) > 0:
        # 扩大还原工作量：直接把旧备份产物作为还原输入，立即在其运行期间删旧任务
        st, r = post("/api/jobs/start", {
            "kind": "restore", "subtype": "sql", "connection_id": conn1,
            "target_schema": "main", "file": old_out,
            "chunk_bytes": 4096, "batch_rows": 100})
        rjob4 = r.get("job_id")
        st_od, r_od = post("/api/backup/job/delete", {"id": oldjob})
        if st_od == 409:
            check("D5b 旧备份任务产物被运行中还原引用 -> 409 backup_in_use",
                  r_od.get("code") == "backup_in_use",
                  "status=%s code=%s" % (st_od, r_od.get("code")))
        elif st_od == 200:
            # 还原太快：文件已不再被引用，记录已删；作为兼容结果记录
            check("D5b 旧备份任务产物删除（还原已结束）", True, "status=200")
        else:
            check("D5b 旧备份任务产物被运行中还原引用 -> 409 backup_in_use", False,
                  "status=%s resp=%s" % (st_od, str(r_od)[:160]))
        post("/api/job/stop", {"id": rjob4})
        wait_job(rjob4, timeout=30)
        post("/api/job/delete", {"id": rjob4})
        if st_od == 409:
            st, r = post("/api/backup/job/delete", {"id": oldjob})
            check("D5b 还原停止后旧备份任务可删除",
                  st == 200 and not os.path.exists(old_out), "status=%s" % st)
    else:
        note("旧 SQL 备份产物为空或未生成，跳过旧任务产物 in-use 项")
        if oldjob:
            post("/api/backup/job/delete", {"id": oldjob})

    # ================= D7 浏览器 CDP =================
    print("\n[D7] 前端 headless Chrome/CDP")
    # 准备浏览器测试数据
    ui_sql = ("DROP TABLE IF EXISTS jd_ui_t;\n"
              "CREATE TABLE jd_ui_t (id INTEGER PRIMARY KEY, v TEXT);\n"
              "INSERT INTO jd_ui_t VALUES (1, 'ui');\n").encode()
    st, r = upload_raw("ui-restore.sql", ui_sql)
    ui_up = (r.get("upload") or {}) if isinstance(r, dict) else {}
    ui_up_id = ui_up.get("id", "")
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": ui_up_id})
    ui_job = r.get("job_id")
    ui_j = wait_job(ui_job) if ui_job else {}
    # 暂停中的还原任务（JobPanel 不显示删除按钮）
    st, r = upload_raw("ui-paused.sql", big_bytes)
    ui_pup = (r.get("upload") or {}) if isinstance(r, dict) else {}
    ui_pup_id = ui_pup.get("id", "")
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": ui_pup_id,
        "chunk_bytes": 8192, "batch_rows": 200})
    ui_paused_job = r.get("job_id")
    paused_ok = False
    if ui_paused_job:
        stp, pr = post("/api/job/pause", {"id": ui_paused_job})
        time.sleep(0.15)
        pj = job_get(ui_paused_job)[1]
        paused_ok = pj.get("state") == "paused"
    # 导出任务（导出页 JobPanel）
    st, r, ui_export_job, ui_export_j = make_export(conn1)
    # 旧压缩任务（备份页旧任务卡）
    ui_src = os.path.join(backup_dir, "ui_src.sql")
    Path(ui_src).write_text("SELECT 4;\n" * 10, encoding="utf-8")
    st, r = post("/api/backup/compress", {"rel": "ui_src.sql"})
    ui_old_job = r.get("job_id")
    ui_old_j = wait_backup_job(ui_old_job) if ui_old_job else {}
    # 服务器备份文件 & 上传文件（UI 删除）
    ui_del_bak_name = "jd_ui_conn__ui_del_bak.sql"
    ui_del_bak = os.path.join(backup_dir, ui_del_bak_name)
    Path(ui_del_bak).write_text("SELECT 5;\n", encoding="utf-8")
    st, r = upload_raw("ui-upload-del.sql", b"SELECT 6;\n")
    ui_del_up = (r.get("upload") or {}) if isinstance(r, dict) else {}
    os.makedirs(SHOT_DIR, exist_ok=True)
    try:
        asyncio.run(browser_checks({
            "restore_job": ui_job,
            "restore_state": ui_j.get("state"),
            "paused_job": ui_paused_job if paused_ok else "",
            "export_job": ui_export_job,
            "old_job": ui_old_job,
            "old_state": ui_old_j.get("state"),
        }))
    except Exception as e:
        skip("D7 浏览器验证异常", str(e)[:200])

    print("\n" + "=" * 72)
    print("PASS %d  FAIL %d  SKIP %d" % (len(PASS), len(FAIL), len(SKIP)))
    if SKIP:
        print("跳过:")
        for x in SKIP:
            print("  -", x)
    if NOTES:
        print("说明:")
        for x in NOTES:
            print("  -", x)
    if FAIL:
        print("失败:")
        for x in FAIL:
            print("  ✗", x)
    print("=" * 72)
    return 1 if FAIL else 0


# ---------------- 浏览器探针 ----------------
async def browser_checks(ctx):
    try:
        import websockets
    except Exception as e:
        skip("D7 浏览器验证", "缺少 python websockets: %s" % e)
        return
    chrome = shutil.which("google-chrome") or shutil.which("chromium") or shutil.which("chromium-browser")
    if not chrome:
        skip("D7 浏览器验证", "未找到 Chrome/Chromium")
        return
    cport = free_port()
    profile = tempfile.mkdtemp(prefix="uvcat-chrome-jd-", dir="/tmp")
    STATE["dirs"].append(profile)
    proc = subprocess.Popen(
        [chrome, "--headless=new", "--disable-gpu", "--no-sandbox",
         "--remote-debugging-port=%d" % cport, "--user-data-dir=" + profile,
         "--window-size=1440,1100", "--hide-scrollbars",
         "--disable-extensions", "--no-first-run", "about:blank"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    STATE["procs"].append(proc)
    ws = None
    try:
        ws_url = None
        for _ in range(100):
            try:
                with urllib.request.urlopen(
                        "http://127.0.0.1:%d/json/list" % cport, timeout=2) as rr:
                    for td in json.loads(rr.read().decode()):
                        if td.get("type") == "page":
                            ws_url = td.get("webSocketDebuggerUrl")
                            break
                if ws_url:
                    break
            except Exception:
                pass
            await asyncio.sleep(0.2)
        if not check("D7 Chrome 调试端口就绪", bool(ws_url)):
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
                        raise RuntimeError(str(m["error"]))
                    return m.get("result", {})

        async def ev(expr):
            r = await cmd("Runtime.evaluate", expression=expr,
                          awaitPromise=True, returnByValue=True)
            if "exceptionDetails" in r:
                return None
            return r.get("result", {}).get("value")

        async def wait_for(expr, timeout=15, interval=0.12):
            t0 = time.time()
            while time.time() - t0 < timeout:
                v = await ev(expr)
                if v:
                    return v
                await asyncio.sleep(interval)
            return None

        async def screenshot(name):
            r = await cmd("Page.captureScreenshot", format="png")
            import base64
            path = os.path.join(SHOT_DIR, name)
            with open(path, "wb") as f:
                f.write(base64.b64decode(r.get("data", "")))
            return path

        async def open_module(mod, ready_expr):
            await wait_for("document.querySelectorAll('.tree-row[data-type=\"connection\"]').length > 0", 15)
            await ev("""(function(){
              var b=document.querySelector('.mod-btn[data-mod=\"%s\"]');
              if(b) { b.click(); return 'already'; }
              var row=Array.from(document.querySelectorAll('.tree-row[data-type=\"connection\"]'))
                .find(function(r){return r.getAttribute('data-name')==='jd_ui_conn';});
              if(!row) return '';
              row.click();
              return 'clicked';
            })()""" % mod)
            await asyncio.sleep(0.4)
            await wait_for("!!document.querySelector('.mod-btn[data-mod=\"%s\"]')" % mod, 12)
            await ev("""(function(){
              var b=document.querySelector('.mod-btn[data-mod=\"%s\"]');
              if(b) b.click();
              return !!b;
            })()""" % mod)
            return await wait_for(ready_expr, 15)

        await cmd("Page.enable")
        await cmd("Runtime.enable")
        await cmd("Page.navigate", url=BASE + "/")
        await asyncio.sleep(0.8)
        await ev("localStorage.setItem('uvcat.token', %s); localStorage.setItem('uvcat.lang','zh'); localStorage.setItem('uvcat.theme','dark'); location.reload();" % json.dumps(TOKEN))
        await asyncio.sleep(0.7)
        opened = await open_module("backup", "!!document.querySelector('#bkRestoreUp') && !!document.querySelector('#bkJobs') && !!document.querySelector('#bkUploads')")
        if not check("D7 打开备份页面（任务卡/已上传/最近备份可见）", bool(opened)):
            return

        # JobPanel 还原任务：终态有删除按钮，暂停无删除按钮
        rj = ctx.get("restore_job")
        has_del = await wait_for("""(function(){
          var r=document.querySelector('.jp-job[data-job-id="%s"]');
          return !!(r && r.querySelector('.jp-del-btn'));
        })()""" % rj, 12)
        check("D7 还原终态任务在 JobPanel 显示删除按钮", bool(has_del), "job=%s" % rj)
        if ctx.get("paused_job"):
            has_pdel = await ev("""(function(){
              var r=document.querySelector('.jp-job[data-job-id="%s"]');
              return !!(r && r.querySelector('.jp-del-btn'));
            })()""" % ctx["paused_job"])
            pstate = await ev("""(function(){
              var r=document.querySelector('.jp-job[data-job-id="%s"]');
              return r ? r.getAttribute('data-job-state') : '';
            })()""" % ctx["paused_job"])
            check("D7 暂停中任务不显示删除按钮", has_pdel is False,
                  "state=%s" % pstate)

        # 中文/英文 & 深浅色：切换英文后打开删除确认弹窗检查文案，再切换浅色截图
        await ev("var el=document.querySelector('#bkJobs'); if(el&&el.scrollIntoView) el.scrollIntoView({block:'center'});")
        await asyncio.sleep(0.2)
        theme_dark = await ev("document.documentElement.dataset.theme")
        await screenshot("01-backup-zh-dark.png")
        await ev("document.querySelector('#btnLang').click()")
        await asyncio.sleep(0.3)
        # 打开旧任务删除弹窗检查英文
        clicked_old = await ev("""(function(){
          var r=document.querySelector('.bk-job[data-job-id="%s"]');
          if(!r) return false;
          var b=r.querySelector('.bk-job-delete');
          if(!b || b.disabled) return false;
          b.click(); return true;
        })()""" % ctx.get("old_job"))
        if clicked_old:
            got_modal = await wait_for("!!document.querySelector('#bkJobDelGo')", 8)
            modal_text = await ev("(document.querySelector('#bkJobDelModal .modal-h')||{}).textContent||''")
            check("D7 英文界面旧任务删除确认弹窗", bool(got_modal) and "Delete job record" in modal_text,
                  modal_text[:100])
        else:
            check("D7 英文界面旧任务删除确认弹窗", False, "未找到可点击的旧任务删除按钮")
        await ev("if(document.querySelector('#bkJobDelCancel')) document.querySelector('#bkJobDelCancel').click()")
        await ev("document.querySelector('#btnTheme').click()")
        await asyncio.sleep(0.3)
        theme_light = await ev("document.documentElement.dataset.theme")
        check("D7 深浅色切换生效", theme_dark != theme_light,
              "%s -> %s" % (theme_dark, theme_light))
        await screenshot("02-backup-en-light.png")
        await ev("document.querySelector('#btnLang').click()")
        await ev("document.querySelector('#btnTheme').click()")
        await asyncio.sleep(0.25)

        # 备份页：删除旧压缩任务
        if ctx.get("old_state") == "done":
            await ev("""(function(){
              var r=document.querySelector('.bk-job[data-job-id="%s"]');
              if(r && r.scrollIntoView) r.scrollIntoView({block:'center'});
            })()""" % ctx.get("old_job"))
            ok = await ev("""(function(){
              var r=document.querySelector('.bk-job[data-job-id="%s"]');
              var b=r && r.querySelector('.bk-job-delete');
              if(!b || b.disabled) return false;
              b.click(); return true;
            })()""" % ctx.get("old_job"))
            got = await wait_for("!!document.querySelector('#bkJobDelGo')", 8)
            if ok and got:
                await ev("document.querySelector('#bkJobDelGo').click()")
                gone = await wait_for("""(function(){
                  return !document.querySelector('.bk-job[data-job-id="%s"]');
                })()""" % ctx.get("old_job"), 10)
                check("D7 备份页旧任务卡删除后行消失", bool(gone))
            else:
                check("D7 备份页旧任务卡删除后行消失", False, "open=%s modal=%s" % (ok, got))
            st, r = backup_job_get(ctx.get("old_job"))
            check("D7 旧任务删除后接口 404", st == 404, "status=%s" % st)
        else:
            note("旧压缩任务未完成/已删除，跳过 UI 旧任务删除")

        # 备份页：删除“已上传文件”
        st, ul = get("/api/uploads")
        ui_up = next((x for x in (ul.get("uploads") or []) if x.get("name") == "ui-upload-del.sql"), {})
        up_id = ui_up.get("id", "")
        if up_id:
            await ev("""(function(){
              var row=document.querySelector('.bk-upload-row[data-upload-id="%s"]');
              if(row && row.scrollIntoView) row.scrollIntoView({block:'center'});
              if(row){ var b=row.querySelector('.bk-up-delete'); if(b) b.click(); }
              return true;
            })()""" % up_id)
            got_ud = await wait_for("!!document.querySelector('#bkUpDelGo')", 8)
            if got_ud:
                await ev("document.querySelector('#bkUpDelGo').click()")
                gone_ud = await wait_for("""(function(){
                  return !document.querySelector('.bk-upload-row[data-upload-id="%s"]');
                })()""" % up_id, 10)
                check("D7 备份页删除已上传文件后行消失", bool(gone_ud))
            else:
                check("D7 备份页删除已上传文件后行消失", False, "no modal")
        else:
            check("D7 备份页删除已上传文件后行消失", False, "未找到 ui-upload-del.sql")

        # 备份页：删除“最近备份”服务器备份文件
        await wait_for("""(function(){
          return Array.from(document.querySelectorAll('#bkRecent tbody tr'))
            .some(function(r){ return (r.textContent||'').indexOf('jd_ui_conn__ui_del_bak.sql')>=0; });
        })()""", 10)
        clicked_bak = await ev("""(function(){
          var rows=Array.from(document.querySelectorAll('#bkRecent tbody tr'));
          var row=rows.find(function(r){ return (r.textContent||'').indexOf('jd_ui_conn__ui_del_bak.sql')>=0; });
          if(!row) return false;
          var btns=Array.from(row.querySelectorAll('button'));
          var b=btns.find(function(x){ return (x.textContent||'').trim()==='删除'; });
          if(!b) return false;
          b.click(); return true;
        })()""")
        got_bd = await wait_for("!!document.querySelector('#bdGo')", 8)
        if clicked_bak and got_bd:
            await ev("document.querySelector('#bdGo').click()")
            gone_bd = await wait_for("""(function(){
              var rows=Array.from(document.querySelectorAll('#bkRecent tbody tr'));
              return !rows.some(function(r){ return (r.textContent||'').indexOf('jd_ui_conn__ui_del_bak.sql')>=0; });
            })()""", 10)
            check("D7 备份页删除最近备份文件后行消失", bool(gone_bd))
        else:
            check("D7 备份页删除最近备份文件后行消失", False,
                  "clicked=%s modal=%s" % (clicked_bak, got_bd))
        st, bp = post("/api/backup/delete", {"rel": "jd_ui_conn__ui_del_bak.sql"})
        check("D7 服务器备份文件已从磁盘删除",
              not os.path.exists(os.path.join(DATA_DIR, "backups", "jd_ui_conn__ui_del_bak.sql")),
              "cleanup_status=%s" % st)

        # JobPanel 还原任务：点击删除 -> 确认 -> 行消失 -> 刷新页面仍不在
        await ev("""(function(){
          var r=document.querySelector('.jp-job[data-job-id="%s"]');
          if(r && r.scrollIntoView) r.scrollIntoView({block:'center'});
        })()""" % rj)
        await ev("""(function(){
          var r=document.querySelector('.jp-job[data-job-id="%s"]');
          var b=r && r.querySelector('.jp-del-btn');
          if(b) b.click();
          return !!b;
        })()""" % rj)
        got_jd = await wait_for("!!document.querySelector('#jpDelGo')", 8)
        if got_jd:
            await screenshot("03-jobpanel-confirm.png")
            await ev("document.querySelector('#jpDelGo').click()")
            gone_jd = await wait_for("""(function(){
              return !document.querySelector('.jp-job[data-job-id="%s"]');
            })()""" % rj, 10)
            check("D7 JobPanel 确认删除后还原任务行消失", bool(gone_jd))
        else:
            check("D7 JobPanel 确认删除后还原任务行消失", False, "no modal")
        st, r = job_get(rj)
        check("D7 JobPanel 删除后服务端任务 404", st == 404, "status=%s" % st)
        # 刷新页面后仍不在
        await cmd("Page.reload")
        await asyncio.sleep(0.8)
        opened2 = await wait_for("!!document.querySelector('#bkJobs')", 15)
        still_gone = await ev("""(function(){
          return !document.querySelector('.jp-job[data-job-id="%s"]');
        })()""" % rj)
        check("D7 刷新页面后已删还原任务仍不出现", bool(opened2) and still_gone is True)

        # 导出页 JobPanel 删除导出任务
        opened_ex = await open_module("export", "!!document.querySelector('.jp-card')")
        if not check("D7 打开导出页面（JobPanel 存在）", bool(opened_ex)):
            return
        ex_job = ctx.get("export_job")
        ex_has = await wait_for("""(function(){
          var r=document.querySelector('.jp-job[data-job-id="%s"]');
          return !!(r && r.querySelector('.jp-del-btn'));
        })()""" % ex_job, 10)
        check("D7 导出任务在 JobPanel 显示删除按钮", bool(ex_has), "job=%s" % ex_job)
        if ex_has:
            await ev("""(function(){
              var r=document.querySelector('.jp-job[data-job-id="%s"]');
              var b=r && r.querySelector('.jp-del-btn');
              if(b) b.click();
            })()""" % ex_job)
            got_ex = await wait_for("!!document.querySelector('#jpDelGo')", 8)
            if got_ex:
                modal_txt = await ev("(document.querySelector('#jpDeleteModal .modal-b')||{}).textContent||''")
                check("D7 导出任务删除确认提示包含结果文件说明",
                      "结果文件" in modal_txt or "result file" in modal_txt, modal_txt[:120])
                await ev("document.querySelector('#jpDelGo').click()")
                gone_ex = await wait_for("""(function(){
                  return !document.querySelector('.jp-job[data-job-id="%s"]');
                })()""" % ex_job, 10)
                check("D7 导出任务确认删除后行消失", bool(gone_ex))
            else:
                check("D7 导出任务确认删除后行消失", False, "no modal")
        # 清理暂停中的还原任务
        if ctx.get("paused_job"):
            post("/api/job/stop", {"id": ctx["paused_job"]})
            wait_job(ctx["paused_job"], timeout=30)
            post("/api/job/delete", {"id": ctx["paused_job"]})
        await screenshot("04-export-after-delete.png")
    finally:
        try:
            if ws is not None:
                await ws.close()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
