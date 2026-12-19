#!/usr/bin/env python3
"""上传与还原分两步验收（独立临时实例 + 临时 data-dir，不触碰 8730）。

覆盖：
  U1 未登录上传/列表/删除/启动还原 401；无权限用户 403；上传/删除/还原权限校验
  U2 仅上传 .sql：返回 upload 对象；不新增任务；落盘文件/大小一致；扩展名/路径穿越/
     空文件/超大上限拒绝；列表倒序与刷新语义
  U3 用 upload_id 调 /api/jobs/start 还原：立即返回 job_id、完成、SQLite 数据正确、
     任务记录落盘、dry-run 不写入、进度/暂停/继续/停止/刷新可见
  U4 删除上传文件：成功并删磁盘；还原中引用返回 409 拒绝；历史还原记录仍保留；
     API Key / 普通用户越权（他人文件不可见/不可删/不可还原、allowed_connections 限制）
  U5 重启临时实例：已上传文件列表/文件仍在，可再次用 upload_id 还原，历史任务记录仍在
  U6 前端构建产物与 headless Chrome 验证（上传只保存不启动任务、刷新列表仍在、
     选择文件还原并出现任务卡、删除确认、深浅色与中英文），可选截图

只依赖 Python 标准库；浏览器部分需要本机 google-chrome 与 python websockets。
"""
import asyncio, atexit, json, os, shutil, socket, subprocess, sys, tempfile, time
import urllib.error, urllib.parse, urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
WEB = ROOT / "web"
UVBIN = BUILD / "uvcat"
PASS, FAIL, SKIP = [], [], []
DATA_DIR = ""
SERVER = None
BASE = ""
TOKEN = ""
UPLOAD_LIMIT = 8 * 1024 * 1024
SHOT_DIR = "/tmp/uvcat-upload-first-shots"

STATE = {"procs": [], "dirs": []}


def check(name, cond, detail=""):
    cond = bool(cond)
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)[:260]) if detail else ""), flush=True)
    return cond


def skip(name, detail=""):
    SKIP.append(name)
    print("  [SKIP] %s%s" % (name, ("  " + str(detail)[:220]) if detail else ""), flush=True)


def server_env(extra=None):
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
    env["UVCAT_UPLOAD_MAX_BYTES"] = str(UPLOAD_LIMIT)
    if extra:
        env.update(extra)
    return env


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def request(path, payload=None, method=None, token=None, raw_body=None,
            headers=None, timeout=60):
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
    req = urllib.request.Request(BASE + path, data=data, headers=h,
                                 method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read()
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read()
        st = e.code
    except Exception as e:
        return 0, {"ok": False, "error": str(e)}
    try:
        body = json.loads(raw.decode("utf-8", "replace"))
    except Exception:
        body = {"ok": False, "error": "非 JSON: " + raw.decode("utf-8", "replace")[:200]}
    return st, body


def post(path, payload=None, token=None):
    return request(path, payload if payload is not None else {}, "POST", token=token)


def get(path, token=None):
    return request(path, None, "GET", token=token)


def qs(params):
    return urllib.parse.urlencode(params)


def upload_raw(filename, body, token=None, extra=None):
    params = {"filename": filename}
    if extra:
        params.update(extra)
    return request("/api/uploads/upload?" + qs(params), method="POST",
                   token=token, raw_body=body,
                   headers={"Content-Type": "application/octet-stream"})


def jobs_total(token=None):
    st, j = get("/api/jobs?limit=200", token=token)
    return int(j.get("total", len(j.get("jobs") or []))) if st == 200 else -1


def wait_job(jid, states=("done", "failed", "cancelled"), timeout=60,
             interval=0.03, token=None):
    end = time.time() + timeout
    j = {}
    while time.time() < end:
        st, j = get("/api/job?id=" + urllib.parse.quote(str(jid)), token=token)
        if j.get("state") in states:
            return j
        time.sleep(interval)
    return j


def q(sql, cid, token=None):
    return post("/api/query", {"connection_id": cid, "sql": sql}, token=token)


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
    for _ in range(100):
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
            shutil.rmtree(d, ignore_errors=True)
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


def main():
    global DATA_DIR, SERVER
    if not UVBIN.exists():
        print("FAIL 缺少构建产物 build/uvcat")
        return 2
    if not (WEB / "index.html").exists():
        print("FAIL 缺少 web/index.html，请先构建前端")
        return 2
    DATA_DIR = tempfile.mkdtemp(prefix="uvcat-upload-first-data-", dir="/tmp")
    STATE["dirs"].append(DATA_DIR)
    db1 = os.path.join(DATA_DIR, "u1.sqlite")
    db2 = os.path.join(DATA_DIR, "u2.sqlite")
    Path(db1).write_bytes(b"")
    Path(db2).write_bytes(b"")

    SERVER = start_instance(DATA_DIR)
    check("U0 临时实例启动并 local-login", bool(SERVER and TOKEN), BASE)
    if not SERVER:
        return 1

    # ------------------------------------------------------------------
    print("\n[U1] 认证与权限")
    st, r = get("/api/uploads", token="")
    check("U1 未登录 GET /api/uploads -> 401", st == 401 and r.get("ok") is False,
          "status=%s" % st)
    st, r = upload_raw("a.sql", b"SELECT 1;", token="")
    check("U1 未登录上传 -> 401", st == 401, "status=%s" % st)
    st, r = post("/api/uploads/delete", {"id": "nope"}, token="")
    check("U1 未登录删除 -> 401", st == 401, "status=%s" % st)
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": "x",
        "target_schema": "main", "upload_id": "nope"}, token="")
    check("U1 未登录启动还原 -> 401", st == 401, "status=%s" % st)

    # 普通 SQLite 连接（保存 + 打开，供 API 与浏览器共用）
    conn1, r = open_saved_conn("up_ui_conn", db1)
    conn2, r2 = open_saved_conn("up_ui_conn2", db2)
    check("U1 准备两个已保存 SQLite 连接", bool(conn1 and conn2 and conn1 != conn2),
          "%s / %s" % (conn1, conn2))

    tag = str(os.getpid())
    u_ro = "up_ro_" + tag
    st, r = post("/api/security/users", {
        "username": u_ro, "role": "real", "permissions": ["data:real"]})
    ro_tok = r.get("token") or ""
    check("U1 创建只读用户", st == 200 and bool(ro_tok), str(r)[:160])
    st, r = upload_raw("ro.sql", b"SELECT 1;", token=ro_tok)
    check("U1 无 data:edit/ddl 用户上传 -> 403",
          st == 403 and r.get("ok") is False, "status=%s %s" % (st, r.get("code")))
    st, r = post("/api/uploads/delete", {"id": "nope"}, token=ro_tok)
    check("U1 只读用户删除上传文件 -> 403", st == 403, "status=%s" % st)
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": "nope"}, token=ro_tok)
    check("U1 无还原权限用户启动还原 -> 403", st == 403, "status=%s" % st)
    st, r = get("/api/uploads", token=ro_tok)
    check("U1 只读用户列表可见但看不到他人文件",
          st == 200 and r.get("ok") is True and (r.get("uploads") or []) == [],
          str(r)[:120])

    u_nodll = "up_noddl_" + tag
    st, r = post("/api/security/users", {
        "username": u_nodll, "role": "real",
        "permissions": ["data:real", "data:edit"]})
    noddl_tok = r.get("token") or ""
    st, r = upload_raw("noddl.sql", b"SELECT 1;", token=noddl_tok)
    check("U1 有 data:edit 无 ddl:create 上传 -> 403",
          st == 403 and r.get("code") == "forbidden", "status=%s %s" % (st, r.get("code")))
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": "nope"}, token=noddl_tok)
    check("U1 有 data:edit 无 ddl:create 启动还原 -> 403", st == 403,
          "status=%s %s" % (st, r.get("code")))

    # ------------------------------------------------------------------
    print("\n[U2] 仅上传（流式落盘、不启动还原任务、校验与列表）")
    sql1 = ("DROP TABLE IF EXISTS up_t;\n"
            "CREATE TABLE up_t (id INTEGER PRIMARY KEY, v TEXT);\n"
            "INSERT INTO up_t VALUES (1,'a'),(2,'b'),(3,'c');\n").encode("utf-8")
    before = jobs_total()
    st, r = upload_raw("restore-1.sql", sql1)
    up1 = r.get("upload") if isinstance(r, dict) else None
    check("U2 上传 .sql 返回 upload 对象",
          st == 200 and r.get("ok") is True and isinstance(up1, dict) and
          bool(up1.get("id")) and up1.get("name") == "restore-1.sql" and
          up1.get("size") == len(sql1) and up1.get("kind") == "sql" and
          bool(up1.get("created_at")) and bool(up1.get("file_name")),
          str(r)[:220])
    after = jobs_total()
    check("U2 上传不创建任何还原/导入/导出任务", before == after and after >= 0,
          "before=%s after=%s" % (before, after))
    up_dir = Path(DATA_DIR) / "uploads"
    up1_path = up_dir / (up1.get("file_name") if up1 else "x")
    check("U2 上传目录文件存在且大小一致",
          up1_path.is_file() and up1_path.stat().st_size == len(sql1) and
          (up_dir / (str(up1.get("id")) + ".json")).is_file(),
          str(up1_path))

    st, r = upload_raw("second.sql", b"INSERT INTO up_t VALUES (4,'d');\n")
    up2 = r.get("upload") if isinstance(r, dict) else {}
    time.sleep(0.01)
    st, lst = get("/api/uploads")
    arr = lst.get("uploads") or []
    ids = [x.get("id") for x in arr]
    check("U2 GET /api/uploads 列出文件且按上传时间倒序",
          st == 200 and up1 and up2 and up1.get("id") in ids and up2.get("id") in ids and
          ids.index(up2.get("id")) < ids.index(up1.get("id")),
          str(ids[:4]))
    check("U2 列表项字段齐全", bool(arr) and all(
        k in arr[0] for k in ("id", "name", "file_name", "size", "created_at", "kind", "in_use")),
        str(sorted(arr[0].keys())) if arr else "")

    st, r = upload_raw("bad.txt", b"SELECT 1;")
    check("U2 非法扩展名 .txt -> 400", st == 400 and r.get("ok") is False and
          r.get("code") == "unsupported_file_type", "status=%s %s" % (st, r.get("code")))
    st, r = upload_raw("bad.uvb", b"not uvb")
    check("U2 不支持扩展名 .uvb -> 400 明确提示", st == 400 and
          r.get("code") == "unsupported_file_type" and "sql" in str(r.get("error", "")).lower(),
          str(r.get("error", ""))[:120])
    st, r = upload_raw("../evil.sql", b"SELECT 1;")
    check("U2 路径穿越 .. -> 400", st == 400 and r.get("code") == "forbidden_path",
          "status=%s %s" % (st, r.get("code")))
    st, r = upload_raw("a/b.sql", b"SELECT 1;")
    check("U2 路径分隔符文件名 -> 400", st == 400 and r.get("code") == "forbidden_path",
          "status=%s %s" % (st, r.get("code")))
    st, r = upload_raw("empty.sql", b"")
    check("U2 空文件 -> 400", st == 400 and r.get("code") == "empty_file",
          "status=%s %s" % (st, r.get("code")))
    big = b"-- " + b"x" * (UPLOAD_LIMIT + 32)
    st, r = upload_raw("huge.sql", big)
    check("U2 超过大小上限 -> 413", st == 413 and r.get("code") == "upload_too_large",
          "status=%s %s" % (st, r.get("code")))
    leftovers = [p.name for p in up_dir.iterdir() if p.name.startswith(".part-")]
    check("U2 失败上传未留半成品", not leftovers, str(leftovers[:5]))
    st, lst2 = get("/api/uploads")
    ids2 = {x.get("id") for x in (lst2.get("uploads") or [])}
    check("U2 失败上传未进入列表", up1.get("id") in ids2 and up2.get("id") in ids2 and
          len(ids2) == 2, "count=%s" % len(ids2))

    # ------------------------------------------------------------------
    print("\n[U3] 用 upload_id 启动还原（不再次上传）")
    t0 = time.time()
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": up1.get("id"),
        "dry_run": False, "overwrite": True, "chunk_bytes": 1024})
    took = time.time() - t0
    rjid = r.get("job_id")
    rj0 = r.get("job") or {}
    check("U3 提交立即返回 job_id（不等待完成）",
          st == 200 and r.get("ok") is True and bool(rjid) and took < 5.0,
          "job_id=%s took=%.3fs" % (rjid, took))
    check("U3 返回 job 含 kind/subtype/live progress 字段",
          rj0.get("kind") == "restore" and rj0.get("subtype") == "sql" and
          all(k in (rj0.get("progress") or {}) for k in
              ("percent", "phase", "processed_bytes", "total_bytes",
               "rows_done", "rows_total", "message")),
          str(rj0.get("progress"))[:180])
    rj = wait_job(rjid) if rjid else {}
    check("U3 还原任务完成且结果 ok",
          rj.get("state") == "done" and (rj.get("result") or {}).get("ok") is True,
          "state=%s err=%s" % (rj.get("state"), str(rj.get("error", ""))[:120]))
    st, cr = q("SELECT COUNT(*), MIN(v), MAX(v) FROM up_t", conn1)
    check("U3 SQLite 目标表与 3 行数据正确",
          st == 200 and cr.get("rows") == [["3", "a", "c"]], str(cr.get("rows")))
    check("U3 任务记录保留文件名与操作人",
          rj.get("file_name") == "restore-1.sql" and bool(rj.get("operator")) and
          rj.get("connection_id") == conn1, "file=%s op=%s" % (rj.get("file_name"), rj.get("operator")))
    st, lst = get("/api/jobs?kind=restore&limit=200")
    found = next((x for x in (lst.get("jobs") or []) if x.get("id") == rjid), None)
    st2, det = get("/api/job?id=" + urllib.parse.quote(str(rjid)))
    check("U3 刷新可见：GET /api/jobs 与 /api/job 返回同一记录",
          st == 200 and found is not None and found.get("state") == "done" and
          st2 == 200 and det.get("state") == "done",
          "list=%s detail=%s" % (bool(found), det.get("state")))
    jf = Path(DATA_DIR) / "jobs" / (str(rjid) + ".json")
    check("U3 任务记录落盘 <data_dir>/jobs/<id>.json",
          jf.is_file() and json.loads(jf.read_text(encoding="utf-8")).get("id") == rjid,
          str(jf))

    # dry-run
    q("DROP TABLE IF EXISTS up_t", conn1)
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": up1.get("id"), "dry_run": True})
    dj = wait_job(r.get("job_id")) if r.get("job_id") else {}
    st, ex = q("SELECT name FROM sqlite_master WHERE type='table' AND name='up_t'", conn1)
    check("U3 dry-run 任务完成且不写入目标表",
          dj.get("state") == "done" and (dj.get("result") or {}).get("dry_run") is True and
          ex.get("rows") == [], "state=%s rows=%s" % (dj.get("state"), ex.get("rows")))

    # 大文件：暂停 / 继续 / 停止 / 还原中禁止删除
    big_sql = ("CREATE TABLE IF NOT EXISTS big_t (id INTEGER PRIMARY KEY, v TEXT);\n" +
               "".join("INSERT INTO big_t VALUES (%d, '%s');\n" % (i, "row-%d-%s" % (i, "z" * 36))
                       for i in range(1, 45001))).encode("utf-8")
    st, r = upload_raw("big-restore.sql", big_sql)
    upbig = r.get("upload") if isinstance(r, dict) else {}
    check("U3 上传大 SQL 供暂停/停止用例", st == 200 and bool(upbig.get("id")),
          "size=%s err=%s" % (len(big_sql), str(r.get("error", ""))[:120]))
    q("DELETE FROM big_t", conn1)
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1,
        "target_schema": "main", "upload_id": upbig.get("id"),
        "chunk_bytes": 1024, "batch_rows": 50})
    pjid = r.get("job_id")
    check("U3 大 SQL 还原任务启动", st == 200 and bool(pjid), str(r.get("error", ""))[:120])
    paused_ok = False
    pj = {}
    if pjid:
        for _ in range(120):
            pj = get("/api/job?id=" + pjid)[1]
            if pj.get("state") in ("running", "paused", "done", "failed", "cancelled"):
                break
            time.sleep(0.005)
        st, pr = post("/api/job/pause", {"id": pjid})
        if st == 200 and pr.get("ok") and not pr.get("already_finished") and \
                (pr.get("job") or {}).get("state") == "paused":
            paused_ok = True
        elif pr.get("already_finished") or (pr.get("job") or {}).get("state") in ("done", "failed", "cancelled"):
            pj = wait_job(pjid)
        else:
            time.sleep(0.05)
            pj = get("/api/job?id=" + pjid)[1]
            paused_ok = pj.get("state") == "paused"
    check("U3 还原任务可暂停到 paused 状态", paused_ok,
          "state=%s" % (pj.get("state")))
    if paused_ok:
        st, dr = post("/api/uploads/delete", {"id": upbig.get("id")})
        check("U4 还原任务引用中的上传文件删除被拒绝（409 upload_in_use）",
              st == 409 and dr.get("code") == "upload_in_use", "status=%s %s" % (st, dr.get("code")))
        st, rr = post("/api/job/resume", {"id": pjid})
        check("U3 暂停后可继续", st == 200 and rr.get("ok") is True and
              (rr.get("job") or {}).get("state") in ("running", "paused", "done"),
              "state=%s" % ((rr.get("job") or {}).get("state")))
        st, sr = post("/api/job/stop", {"id": pjid})
        sj = wait_job(pjid, states=("cancelled", "done", "failed"), timeout=30)
        check("U3 还原任务可停止（cancelled，不假成功）",
              st == 200 and sj.get("state") == "cancelled",
              "state=%s err=%s" % (sj.get("state"), str(sj.get("error", ""))[:100]))
        st, dl = get("/api/job?id=" + pjid)
        check("U3 停止后的任务记录刷新可见", st == 200 and dl.get("state") == "cancelled",
              "state=%s" % dl.get("state"))
    else:
        check("U4 还原任务引用中的上传文件删除被拒绝（409 upload_in_use）", False,
              "任务在暂停前已结束 state=%s" % pj.get("state"))
        check("U3 暂停后可继续", False, "未进入 paused")
        check("U3 还原任务可停止（cancelled，不假成功）", False, "未进入 paused")
        check("U3 停止后的任务记录刷新可见", False, "未进入 paused")
    # 大文件任务结束后允许删除（清理）
    st, dr = post("/api/uploads/delete", {"id": upbig.get("id")})
    check("U4 任务结束后可删除上传文件", st == 200 and dr.get("ok") is True,
          "status=%s err=%s" % (st, str(dr.get("error", ""))[:120]))

    # ------------------------------------------------------------------
    print("\n[U4] 删除上传文件 / 历史记录保留 / API Key 与普通用户隔离")
    ids_before = {x.get("id") for x in (get("/api/uploads")[1].get("uploads") or [])}
    st, dr = post("/api/uploads/delete", {"id": up1.get("id")})
    ids_after = {x.get("id") for x in (get("/api/uploads")[1].get("uploads") or [])}
    check("U4 删除上传文件成功且列表消失、磁盘文件删除",
          st == 200 and dr.get("ok") is True and up1.get("id") in ids_before and
          up1.get("id") not in ids_after and not up1_path.exists() and
          not (up_dir / (str(up1.get("id")) + ".json")).exists(),
          "status=%s" % st)
    st, hdet = get("/api/job?id=" + urllib.parse.quote(str(rjid)))
    st2, hlist = get("/api/jobs?kind=restore&limit=200")
    check("U4 删除上传文件后历史还原记录仍保留（含文件名）",
          st == 200 and hdet.get("state") == "done" and hdet.get("file_name") == "restore-1.sql" and
          any(x.get("id") == rjid for x in (hlist.get("jobs") or [])),
          "file=%s state=%s" % (hdet.get("file_name"), hdet.get("state")))
    st, r = post("/api/uploads/delete", {"id": "not-exist-id"})
    check("U4 删除不存在文件 -> 404", st == 404, "status=%s" % st)
    st, r = post("/api/uploads/delete", {"id": "../x"})
    check("U4 删除非法 id -> 400", st == 400, "status=%s" % st)

    st, r = upload_raw("admin-only.sql", b"SELECT 1;\n")
    admin_up = r.get("upload") if isinstance(r, dict) else {}
    check("U4 管理员上传 admin-only.sql", st == 200 and bool(admin_up.get("id")),
          str(r)[:120])

    kname = "up-key-" + tag
    st, r = post("/api/api-keys", {
        "name": kname,
        "permissions": ["data:real", "data:edit", "ddl:create", "ddl:drop"],
        "allowed_connections": [conn1, "up_ui_conn"]})
    key = r.get("key") or ""
    check("U4 创建受限 API Key", st == 200 and bool(key), str(r)[:140])
    if key:
        st, kl = get("/api/uploads", token=key)
        kids = {x.get("id") for x in (kl.get("uploads") or [])}
        check("U4 API Key 列表不含管理员上传的文件",
              st == 200 and admin_up.get("id") not in kids,
              "status=%s count=%s" % (st, len(kids)))
        key_sql = b"CREATE TABLE IF NOT EXISTS key_t (id INTEGER PRIMARY KEY);\nINSERT INTO key_t VALUES (1);\n"
        st, kr = upload_raw("key-file.sql", key_sql, token=key)
        kup = kr.get("upload") if isinstance(kr, dict) else {}
        check("U4 API Key 可上传自己的 .sql", st == 200 and bool(kup.get("id")), str(kr)[:120])
        st, kl2 = get("/api/uploads", token=key)
        kids2 = {x.get("id") for x in (kl2.get("uploads") or [])}
        check("U4 API Key 只看到自己上传的文件",
              kup.get("id") in kids2 and admin_up.get("id") not in kids2,
              "ids=%s" % list(kids2)[:4])
        st, r = post("/api/uploads/delete", {"id": admin_up.get("id")}, token=key)
        check("U4 API Key 删除他人文件 -> 404", st == 404, "status=%s" % st)
        st, r = post("/api/jobs/start", {
            "kind": "restore", "subtype": "sql", "connection_id": conn1,
            "target_schema": "main", "upload_id": admin_up.get("id")}, token=key)
        check("U4 API Key 还原他人文件 -> 404/403",
              st in (403, 404), "status=%s %s" % (st, r.get("code")))
        st, r = post("/api/jobs/start", {
            "kind": "restore", "subtype": "sql", "connection_id": conn2,
            "target_schema": "main", "upload_id": kup.get("id")}, token=key)
        check("U4 API Key 越权 connection_id -> 403",
              st == 403 and r.get("code") == "api_key_forbidden",
              "status=%s %s" % (st, r.get("code")))
        st, r = post("/api/jobs/start", {
            "kind": "restore", "subtype": "sql", "connection_id": conn1,
            "target_schema": "main", "upload_id": kup.get("id")}, token=key)
        kj = wait_job(r.get("job_id"), token=key) if r.get("job_id") else {}
        st2, qr = q("SELECT COUNT(*) FROM key_t", conn1)
        check("U4 API Key 在允许连接上还原自己的文件成功",
              st == 200 and kj.get("state") == "done" and qr.get("rows") == [["1"]],
              "state=%s rows=%s" % (kj.get("state"), qr.get("rows")))
        # API Key allowed_schemas 范围也在启动还原时校验
        k2name = "up-key-schema-" + tag
        st, r2 = post("/api/api-keys", {
            "name": k2name,
            "permissions": ["data:real", "data:edit", "ddl:create", "ddl:drop"],
            "allowed_connections": ["up_ui_conn"],
            "allowed_schemas": ["other_schema"]})
        key2 = r2.get("key") or ""
        if key2:
            st, r3 = upload_raw("key2.sql", b"SELECT 1;\n", token=key2)
            kup2 = r3.get("upload") if isinstance(r3, dict) else {}
            st, r4 = post("/api/jobs/start", {
                "kind": "restore", "subtype": "sql", "connection_id": conn1,
                "target_schema": "main", "upload_id": (kup2 or {}).get("id")}, token=key2)
            check("U4 API Key allowed_schemas 不匹配启动还原 -> 403",
                  bool(kup2.get("id")) and st == 403 and
                  r4.get("code") == "api_key_forbidden",
                  "status=%s %s" % (st, r4.get("code")))
        else:
            check("U4 API Key allowed_schemas 不匹配启动还原 -> 403", False, str(r2)[:140])

    uname = "up-user-" + tag
    st, r = post("/api/security/users", {
        "username": uname, "role": "real",
        "permissions": ["data:real", "data:edit", "ddl:create", "ddl:drop"]})
    utok = r.get("token") or ""
    check("U4 创建可上传的普通用户", st == 200 and bool(utok), str(r)[:120])
    if utok:
        st, ul = get("/api/uploads", token=utok)
        uids = {x.get("id") for x in (ul.get("uploads") or [])}
        check("U4 普通用户列表不包含他人文件",
              st == 200 and admin_up.get("id") not in uids,
              "count=%s" % len(uids))
        st, r = post("/api/uploads/delete", {"id": admin_up.get("id")}, token=utok)
        check("U4 普通用户删除他人文件 -> 404", st == 404, "status=%s" % st)
        st, r = post("/api/jobs/start", {
            "kind": "restore", "subtype": "sql", "connection_id": conn1,
            "target_schema": "main", "upload_id": admin_up.get("id")}, token=utok)
        check("U4 普通用户还原他人文件 -> 404/403", st in (403, 404),
              "status=%s %s" % (st, r.get("code")))
        st, ur = upload_raw("user-file.sql", b"SELECT 1;\n", token=utok)
        uup = ur.get("upload") if isinstance(ur, dict) else {}
        check("U4 普通用户可上传自己的文件", st == 200 and bool(uup.get("id")),
              str(ur)[:120])
        st, r = post("/api/uploads/delete", {"id": uup.get("id")}, token=utok)
        check("U4 普通用户可删除自己的文件", st == 200 and r.get("ok") is True,
              "status=%s" % st)
    st, all_up = get("/api/uploads")
    all_ids = {x.get("id") for x in (all_up.get("uploads") or [])}
    check("U4 管理员列表可见所有上传文件",
          admin_up.get("id") in all_ids and
          (not kup or kup.get("id") in all_ids),
          "admin_only=%s key=%s" % (admin_up.get("id") in all_ids,
                                    (kup.get("id") in all_ids) if kup else None))

    # ------------------------------------------------------------------
    print("\n[U5] 重启临时实例后的持久化")
    persist_sql = b"INSERT INTO persist_t (id, v) VALUES (7, 'after-restart');\n"
    q("DROP TABLE IF EXISTS persist_t", conn1)
    q("CREATE TABLE persist_t (id INTEGER PRIMARY KEY, v TEXT)", conn1)
    st, r = upload_raw("persist.sql", persist_sql)
    upersist = r.get("upload") if isinstance(r, dict) else {}
    check("U5 重启前上传 persist.sql", st == 200 and bool(upersist.get("id")),
          str(r)[:120])
    # 清理其它上传，便于前端空列表初始状态验证
    for it in (get("/api/uploads")[1].get("uploads") or []):
        if it.get("id") != upersist.get("id"):
            post("/api/uploads/delete", {"id": it.get("id")})
    stop_instance(SERVER)
    SERVER = start_instance(DATA_DIR)
    check("U5 临时实例重启并重新登录", bool(SERVER and TOKEN), BASE)
    if not SERVER:
        return 1
    st, rl = get("/api/uploads")
    pids = {x.get("id"): x for x in (rl.get("uploads") or [])}
    check("U5 重启后已上传文件仍在列表且元数据一致",
          st == 200 and upersist.get("id") in pids and
          pids[upersist.get("id")].get("name") == "persist.sql" and
          pids[upersist.get("id")].get("size") == len(persist_sql),
          str(list(pids.keys()))[:160])
    st, old = get("/api/job?id=" + urllib.parse.quote(str(rjid)))
    check("U5 重启后历史还原任务记录仍在",
          st == 200 and old.get("state") == "done" and old.get("file_name") == "restore-1.sql",
          "state=%s" % old.get("state"))
    conn1b, _ = open_saved_conn("up_ui_conn", db1)
    check("U5 重启后重新打开已保存连接", bool(conn1b), conn1b)
    st, r = post("/api/jobs/start", {
        "kind": "restore", "subtype": "sql", "connection_id": conn1b,
        "target_schema": "main", "upload_id": upersist.get("id")})
    pj2 = wait_job(r.get("job_id")) if r.get("job_id") else {}
    st2, qr = q("SELECT v FROM persist_t WHERE id = 7", conn1b)
    check("U5 重启后仍可用 upload_id 还原并写入数据",
          st == 200 and pj2.get("state") == "done" and qr.get("rows") == [["after-restart"]],
          "state=%s rows=%s err=%s" % (pj2.get("state"), qr.get("rows"), str(r.get("error", ""))[:100]))
    # 删除 persist，浏览器从空列表开始
    post("/api/uploads/delete", {"id": upersist.get("id")})

    # ------------------------------------------------------------------
    print("\n[U6] 前端构建与浏览器验证")
    js_files = list((WEB / "assets").glob("*.js"))
    css_files = list((WEB / "assets").glob("*.css"))
    js_text = "".join(p.read_text(encoding="utf-8", errors="replace") for p in js_files)
    css_text = "".join(p.read_text(encoding="utf-8", errors="replace") for p in css_files)
    check("U6 构建产物包含 /api/uploads 与已上传文件文案",
          "/api/uploads/upload" in js_text and "/api/uploads/delete" in js_text and
          ("已上传文件" in js_text or "Uploaded files" in js_text) and
          "bkUploads" in js_text,
          "js=%d css=%d" % (len(js_files), len(css_files)))
    run_browser_checks(conn1b, db1)

    # ------------------------------------------------------------------
    print("\n" + "=" * 72)
    print("PASS %d  FAIL %d  SKIP %d" % (len(PASS), len(FAIL), len(SKIP)))
    if SKIP:
        print("跳过:")
        for x in SKIP:
            print("  -", x)
    if FAIL:
        print("失败:")
        for x in FAIL:
            print("  ✗", x)
    print("=" * 72)
    return 1 if FAIL else 0


# ---------------- 浏览器探针 ----------------
async def browser_async(conn1b):
    try:
        import websockets
    except Exception as e:
        skip("U6 浏览器验证", "缺少 python websockets: %s" % e)
        return
    chrome = shutil.which("google-chrome") or shutil.which("chromium") or shutil.which("chromium-browser")
    if not chrome:
        skip("U6 浏览器验证", "未找到 Chrome/Chromium")
        return
    os.makedirs(SHOT_DIR, exist_ok=True)
    cport = free_port()
    profile = tempfile.mkdtemp(prefix="uvcat-chrome-upload-", dir="/tmp")
    STATE["dirs"].append(profile)
    proc = subprocess.Popen(
        [chrome, "--headless=new", "--disable-gpu", "--no-sandbox",
         "--remote-debugging-port=%d" % cport, "--user-data-dir=" + profile,
         "--window-size=1440,1000", "--hide-scrollbars",
         "--disable-extensions", "--no-first-run", "about:blank"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    STATE["procs"].append(proc)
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
        if not check("U6 Chrome 调试端口就绪", bool(ws_url)):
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

        async def open_backup_page():
            # 连接树加载后点击已保存 SQLite 连接，再打开备份模块
            await wait_for("document.querySelectorAll('.tree-row[data-type=\"connection\"]').length > 0", 15)
            await ev("""(function(){
              var b=document.querySelector('.mod-btn[data-mod=\"backup\"]');
              if(b) { b.click(); return 'already'; }
              var row=Array.from(document.querySelectorAll('.tree-row[data-type=\"connection\"]'))
                .find(function(r){return r.getAttribute('data-name')==='up_ui_conn';});
              if(!row) return '';
              row.click();
              return 'clicked';
            })()""")
            await asyncio.sleep(0.4)
            await wait_for("!!document.querySelector('.mod-btn[data-mod=\"backup\"]')", 12)
            await ev("""(function(){
              var b=document.querySelector('.mod-btn[data-mod=\"backup\"]');
              if(b) b.click();
              return !!b;
            })()""")
            return await wait_for("!!document.querySelector('#bkRestoreUp') && !!document.querySelector('#bkUploads')", 12)

        async def layout_metrics():
            return await ev("""(function(){
              var card=document.querySelector('#bkUploads');
              var up=document.querySelector('#bkRestoreUp');
              var th=document.querySelector('#bkUploads th');
              var cs=card?getComputedStyle(card):null;
              return {
                theme: document.documentElement.dataset.theme,
                lang: document.documentElement.lang,
                cardBg: cs?cs.backgroundColor:'',
                cardColor: cs?cs.color:'',
                bodyBg: getComputedStyle(document.body).backgroundColor,
                btnText: up?(up.textContent||'').trim():'',
                titleText: (document.querySelector('#bkUploads .bk-ttl')||{}).textContent||'',
                thColor: th?getComputedStyle(th).color:''
              };
            })()""")

        async def screenshot(name):
            r = await cmd("Page.captureScreenshot", format="png")
            import base64
            path = os.path.join(SHOT_DIR, name)
            with open(path, "wb") as f:
                f.write(base64.b64decode(r.get("data", "")))
            return path

        await cmd("Page.enable")
        await cmd("Runtime.enable")
        await cmd("Page.navigate", url=BASE + "/")
        await asyncio.sleep(0.8)
        await ev("localStorage.setItem('uvcat.token', %s); localStorage.setItem('uvcat.lang','zh'); localStorage.setItem('uvcat.theme','dark'); location.reload();" % json.dumps(TOKEN))
        await asyncio.sleep(0.6)
        ok = await open_backup_page()
        if not check("U6 打开备份页面", bool(ok)):
            return

        empty = await ev("(document.querySelector('#bkUploadsEmpty')||{}).textContent||''")
        check("U6 无上传文件时显示两步提示",
              "请先上传备份文件到服务器" in empty and "再选择还原" in empty,
              empty[:140])
        jobs_before_ui = jobs_total()
        # 用 File + DataTransfer 触发真实 file input change -> 仅上传
        await ev("""(function(){
          var input=document.querySelector('#bkFilePicker');
          var f=new File(["CREATE TABLE IF NOT EXISTS ui_t (id INTEGER PRIMARY KEY, v TEXT);\\nINSERT INTO ui_t VALUES (1, 'ui');\\n"],
            "ui-upload.sql", {type:"text/plain"});
          var dt=new DataTransfer(); dt.items.add(f);
          input.files=dt.files;
          input.dispatchEvent(new Event('change',{bubbles:true}));
          return true;
        })()""")
        appeared = await wait_for("""(function(){
          return Array.from(document.querySelectorAll('#bkUploads .bk-upload-row'))
            .some(function(r){ return (r.textContent||'').indexOf('ui-upload.sql')>=0; });
        })()""", 15)
        check("U6 点击上传后文件出现在「已上传文件」列表", bool(appeared))
        check("U6 上传过程不弹出还原弹窗", await ev("!document.querySelector('#bkUpRsGo')") is True)
        jobs_after_ui = jobs_total()
        check("U6 上传不自动生成还原任务",
              jobs_after_ui == jobs_before_ui, "before=%s after=%s" % (jobs_before_ui, jobs_after_ui))
        st, ul = get("/api/uploads")
        up_ui = next((x for x in (ul.get("uploads") or []) if x.get("name") == "ui-upload.sql"), {})
        check("U6 上传文件已落盘在服务器上传目录",
              bool(up_ui.get("id")) and (Path(DATA_DIR) / "uploads" / up_ui.get("file_name", "x")).is_file(),
              str(up_ui.get("id")))

        # 中英文 & 深浅色（先滚到已上传文件卡片）
        await ev("var el=document.querySelector('#bkUploads'); if(el&&el.scrollIntoView) el.scrollIntoView({block:'center'});")
        await asyncio.sleep(0.25)
        m_zh = await layout_metrics()
        s1 = await screenshot("upload-zh-dark.png")
        check("U6 中文文案正常（按钮/列表标题）",
              "上传备份/SQL 文件" in m_zh.get("btnText", "") and
              m_zh.get("titleText", "").strip() == "已上传文件",
              json.dumps(m_zh, ensure_ascii=False)[:180])
        await ev("document.querySelector('#btnLang').click()")
        await asyncio.sleep(0.35)
        m_en = await layout_metrics()
        row_en = await ev("""(function(){
          var r=Array.from(document.querySelectorAll('#bkUploads .bk-upload-row'))
            .find(function(x){return (x.textContent||'').indexOf('ui-upload.sql')>=0;});
          if(!r) return null;
          return {
            restore: (r.querySelector('.bk-up-restore')||{}).textContent||'',
            del: (r.querySelector('.bk-up-delete')||{}).textContent||''
          };
        })()""")
        check("U6 切换英文后新文案已翻译",
              "Upload backup / SQL file" in m_en.get("btnText", "") and
              m_en.get("titleText", "").strip() == "Uploaded files" and
              row_en and "Restore" in row_en.get("restore", "") and
              "Delete" in row_en.get("del", ""),
              json.dumps({"m": m_en, "row": row_en}, ensure_ascii=False)[:300])
        s2 = await screenshot("upload-en-dark.png")
        await ev("document.querySelector('#btnTheme').click()")
        await asyncio.sleep(0.25)
        m_light = await layout_metrics()
        check("U6 切换深浅色后主题与配色变化",
              m_light.get("theme") != m_zh.get("theme") and
              m_light.get("bodyBg") != m_en.get("bodyBg"),
              "theme=%s->%s bg=%s->%s" % (m_zh.get("theme"), m_light.get("theme"),
                                         m_en.get("bodyBg"), m_light.get("bodyBg")))
        s3 = await screenshot("upload-en-light.png")
        await ev("document.querySelector('#btnTheme').click(); document.querySelector('#btnLang').click();")
        await asyncio.sleep(0.3)

        # 刷新页面：已上传文件仍在
        await cmd("Page.reload", ignoreCache=True)
        await asyncio.sleep(0.8)
        ok2 = await open_backup_page()
        persisted = await wait_for("""(function(){
          return Array.from(document.querySelectorAll('#bkUploads .bk-upload-row'))
            .some(function(r){ return (r.textContent||'').indexOf('ui-upload.sql')>=0; });
        })()""", 12)
        check("U6 刷新页面后已上传文件列表仍在", bool(ok2 and persisted))
        # 刷新后历史还原记录 / 任务卡也可见（之前接口已写入过还原任务）
        jobs_panel = await ev("!!document.querySelector('.jp-card')")
        check("U6 还原任务记录面板存在（JobPanel）", bool(jobs_panel))

        # 点击列表中「还原」提交任务
        await ev("""(function(){
          var r=Array.from(document.querySelectorAll('#bkUploads .bk-upload-row'))
            .find(function(x){return (x.textContent||'').indexOf('ui-upload.sql')>=0;});
          if(!r) return false;
          r.querySelector('.bk-up-restore').click();
          return true;
        })()""")
        got_modal = await wait_for("!!document.querySelector('#bkUpRsGo')", 8)
        check("U6 点击还原打开目标连接/库选择弹窗", bool(got_modal))
        if got_modal:
            await ev("""(function(){
              var sc=document.querySelector('#bkUpRsSchema');
              if(sc && !sc.value) { sc.value='main'; sc.dispatchEvent(new Event('input',{bubbles:true})); }
              var sel=document.querySelector('#bkUpRsConn');
              if(sel && sel.options.length && !sel.value) { sel.selectedIndex=0; sel.dispatchEvent(new Event('change',{bubbles:true})); }
              document.querySelector('#bkUpRsGo').click();
              return true;
            })()""")
            submitted = await wait_for("!document.querySelector('#bkUpRsGo')", 10)
            check("U6 提交还原后弹窗关闭并提交任务", bool(submitted))
            # 等 API 任务完成
            job_done = {}
            for _ in range(200):
                st, jl = get("/api/jobs?kind=restore&limit=50")
                cand = next((x for x in (jl.get("jobs") or []) if x.get("file_name") == "ui-upload.sql"),
                            None)
                if cand and cand.get("state") in ("done", "failed", "cancelled"):
                    job_done = cand
                    break
                time.sleep(0.05)
            check("U6 浏览器提交的还原任务完成",
                  job_done.get("state") == "done" and (job_done.get("result") or {}).get("ok") is True,
                  "state=%s err=%s" % (job_done.get("state"), str(job_done.get("error", ""))[:120]))
            card_ok = await wait_for("""(function(){
              return Array.from(document.querySelectorAll('.jp-job'))
                .some(function(r){ return (r.textContent||'').indexOf('ui-upload.sql')>=0; });
            })()""", 15)
            check("U6 任务卡出现在 JobPanel 还原任务记录中", bool(card_ok))
            st, qr = q("SELECT v FROM ui_t WHERE id = 1", conn1b)
            check("U6 浏览器提交的还原真实写入 SQLite 数据", qr.get("rows") == [["ui"]],
                  str(qr.get("rows")))
            await ev("var el=document.querySelector('#bkUploads'); if(el&&el.scrollIntoView) el.scrollIntoView({block:'center'});")
            await asyncio.sleep(0.25)
            s4 = await screenshot("upload-after-restore.png")

        # 删除按钮 + 确认弹窗
        await ev("""(function(){
          var r=Array.from(document.querySelectorAll('#bkUploads .bk-upload-row'))
            .find(function(x){return (x.textContent||'').indexOf('ui-upload.sql')>=0;});
          if(!r) return false;
          r.querySelector('.bk-up-delete').click();
          return true;
        })()""")
        got_del = await wait_for("!!document.querySelector('#bkUpDelGo')", 8)
        check("U6 点击删除弹出确认框", bool(got_del))
        if got_del:
            await ev("document.querySelector('#bkUpDelGo').click()")
            gone = await wait_for("""(function(){
              return !Array.from(document.querySelectorAll('#bkUploads .bk-upload-row'))
                .some(function(r){ return (r.textContent||'').indexOf('ui-upload.sql')>=0; });
            })()""", 12)
            st, ul2 = get("/api/uploads")
            left = any(x.get("name") == "ui-upload.sql" for x in (ul2.get("uploads") or []))
            check("U6 删除确认后列表消失且服务器文件删除",
                  bool(gone) and not left and not (Path(DATA_DIR) / "uploads" / up_ui.get("file_name", "x")).exists())
        await ws.close()
        print("  截图:", s1, s2, s3, s4 if 's4' in locals() else "(无恢复后截图)")
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            pass


def run_browser_checks(conn1b, db1):
    try:
        asyncio.run(browser_async(conn1b))
    except Exception as e:
        check("U6 浏览器验证执行", False, "%s: %s" % (type(e).__name__, e))


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        cleanup()
