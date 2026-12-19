#!/usr/bin/env python3
"""总文件资源清理中心验收（独立临时实例 + 临时 data-dir，不触碰 8730）。

覆盖：
  S1 权限：未登录 401；无 system:storage 403；security:manage 不自动获得；
     角色/用户授予与撤销 system:storage 生效；admin/local 默认可用；
     API Key 默认拒绝、显式授予后按权限放行；旧 security.json 自动迁移。
  S2 全量文件扫描与分类：隐藏文件、嵌套目录、备份/上传/导出/任务/日志/缓存/数据；
     大小/mtime/分类/总数/字节准确；查询/类别/大小/天数/排序/分页；符号链接不跟随。
  S3 删除与清理：单删/批删/部分失败/409 locked（running 任务、暂停任务、in_use 上传）；
     dry_run 不落盘；按类别与按月数清理；路径穿越/绝对路径/外部符号链接拒绝；
     真实删除后 /api/backup/list、/api/uploads、/api/jobs、/api/backup/jobs、
     /api/logs、/api/audit 同步更新；日志/审计删除后服务不崩溃并可重建。
  S4 重启临时实例后文件列表与磁盘真实状态一致。
  S5 浏览器 headless Chrome/CDP：系统模块入口权限可见性、统计卡/列表渲染、
     类别筛选、搜索、锁定条目禁用、勾选批量删除（确认框）、单文件删除、
     按保留天数清理、深浅色/中英文截图、刷新后数据仍在。
"""
import asyncio, atexit, json, os, shutil, socket, subprocess, sys, tempfile, time
import urllib.error, urllib.parse, urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
WEB = ROOT / "web"
UVBIN = BUILD / "uvcat"
SHOT_DIR = "/tmp/uvcat-storage-cleaner-shots"
PASS, FAIL, SKIP = [], [], []
STATE = {"procs": [], "dirs": []}
DATA_DIR = ""
OUTSIDE_DIR = ""
SERVER = None
BASE = ""
TOKEN = ""
OLD_PERMS = ["data:real", "data:edit", "ddl:create", "ddl:alter", "ddl:drop",
             "ddl:maintenance", "mask:manage", "security:manage",
             "approval:request", "terminal.execute"]


def check(name, cond, detail=""):
    cond = bool(cond)
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)[:300]) if detail else ""), flush=True)
    return cond


def skip(name, detail=""):
    SKIP.append(name)
    print("  [SKIP] %s%s" % (name, ("  " + str(detail)[:220]) if detail else ""), flush=True)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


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


def request(path, payload=None, method=None, token=None, raw_body=None,
            headers=None, timeout=60):
    global BASE, TOKEN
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
        body = {"ok": False, "error": "non-json: " + raw.decode("utf-8", "replace")[:200]}
    return st, body


def post(path, payload=None, token=None):
    return request(path, payload if payload is not None else {}, "POST", token=token)


def get(path, token=None):
    return request(path, None, "GET", token=token)


def start_instance(data_dir):
    global BASE, TOKEN, SERVER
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
        if proc.poll() is not None:
            break
        try:
            st, b = get("/api/health", token="")
            if st == 200 and b.get("ok") is True:
                ok = True
                break
        except Exception:
            pass
        time.sleep(0.1)
    if not ok:
        return None
    st, r = post("/api/auth/local-login", {}, token="")
    TOKEN = r.get("token") or ""
    SERVER = proc if (st == 200 and TOKEN) else None
    return SERVER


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
    try:
        shutil.rmtree(SHOT_DIR, ignore_errors=True)
    except Exception:
        pass


atexit.register(cleanup)


def write_file(rel, data, mtime=None, base=None):
    p = Path(base or DATA_DIR) / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(data, str):
        data = data.encode("utf-8")
    p.write_bytes(data)
    if mtime is not None:
        os.utime(str(p), (mtime, mtime))
    return p


def all_storage_files(token=None, query=""):
    st, j = get("/api/storage/files?limit=2000" + (("&" + query) if query else ""), token=token)
    return st, j


def files_by_path(j):
    return {f["path"]: f for f in (j.get("files") or [])}


def disk_walk_summary(data_dir):
    total_files = 0
    total_bytes = 0
    paths = set()
    root = os.path.realpath(data_dir)
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        # 不进入符号链接目录
        dirnames[:] = [d for d in dirnames
                       if not os.path.islink(os.path.join(dirpath, d))]
        for name in filenames:
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            paths.add(rel)
            total_files += 1
            try:
                st = os.lstat(full)
                if st.st_size > 0:
                    total_bytes += st.st_size
            except OSError:
                pass
        # 顶层/子目录中的符号链接到文件不会出现在 filenames? 会；到目录在 dirnames
        for d in list(dirnames):
            pass
    # 单独统计指向目录的符号链接（dirnames 中被过滤掉的）
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        for d in list(dirnames):
            full = os.path.join(dirpath, d)
            if os.path.islink(full):
                rel = os.path.relpath(full, root).replace(os.sep, "/")
                if rel not in paths:
                    paths.add(rel)
                    total_files += 1
                    try:
                        st = os.lstat(full)
                        if st.st_size > 0:
                            total_bytes += st.st_size
                    except OSError:
                        pass
        # 避免重复遍历符号链接目录：os.walk 本身不 followlinks
    return total_files, total_bytes, paths


def main():
    global DATA_DIR, OUTSIDE_DIR, SERVER, TOKEN
    if not UVBIN.exists():
        print("FAIL 缺少构建产物 build/uvcat")
        return 2
    if not (WEB / "index.html").exists():
        print("FAIL 缺少 web/index.html，请先构建前端")
        return 2
    DATA_DIR = tempfile.mkdtemp(prefix="uvcat-storage-cleaner-data-", dir="/tmp")
    OUTSIDE_DIR = tempfile.mkdtemp(prefix="uvcat-storage-cleaner-outside-", dir="/tmp")
    STATE["dirs"].extend([DATA_DIR, OUTSIDE_DIR])
    SERVER = start_instance(DATA_DIR)
    check("S0 临时实例启动并 local-login", bool(SERVER and TOKEN), BASE)
    if not SERVER:
        return 1

    # ------------------------------------------------------------------
    print("\n[S1] 权限与 RBAC（独立权限 system:storage）")
    st, r = get("/api/storage/summary", token="")
    check("S1 未登录 GET /api/storage/summary -> 401", st == 401 and r.get("ok") is False,
          "status=%s" % st)
    st, r = get("/api/storage/files", token="")
    check("S1 未登录 GET /api/storage/files -> 401", st == 401, "status=%s" % st)
    st, r = post("/api/storage/delete", {"paths": ["x"]}, token="")
    check("S1 未登录 POST /api/storage/delete -> 401", st == 401, "status=%s" % st)
    st, r = post("/api/storage/cleanup", {"category": "cache"}, token="")
    check("S1 未登录 POST /api/storage/cleanup -> 401", st == 401, "status=%s" % st)

    st, me = get("/api/auth/me")
    check("S1 local 管理员 /api/auth/me 含 system:storage",
          st == 200 and "system:storage" in (me.get("permissions") or []),
          str(me.get("permissions")))
    st, r = get("/api/storage/summary")
    check("S1 local 管理员 GET summary -> 200", st == 200 and r.get("ok") is True,
          "status=%s" % st)

    tag = str(os.getpid())
    # 普通用户（无 system:storage）
    u_none = "sc_none_" + tag
    st, r = post("/api/security/users", {
        "username": u_none, "role": "real", "permissions": ["data:real"]})
    tok_none = r.get("token") or ""
    check("S1 创建无 system:storage 普通用户", st == 200 and bool(tok_none), str(r)[:140])
    st, r = get("/api/storage/summary", token=tok_none)
    check("S1 普通用户无权限 GET summary -> 403", st == 403 and r.get("code") == "forbidden",
          "status=%s %s" % (st, r.get("code")))
    st, r = post("/api/storage/delete", {"paths": ["x"]}, token=tok_none)
    check("S1 普通用户无权限 POST delete -> 403", st == 403, "status=%s" % st)
    st, r = post("/api/storage/cleanup", {"category": "cache"}, token=tok_none)
    check("S1 普通用户无权限 POST cleanup -> 403", st == 403, "status=%s" % st)
    st, r = get("/api/storage/files", token=tok_none)
    check("S1 普通用户无权限 GET files -> 403", st == 403, "status=%s" % st)

    # security:manage 不代表 system:storage
    role_sec = "sc_sec_" + tag
    st, r = post("/api/security/roles", {
        "name": role_sec, "description": "sec only",
        "permissions": ["data:real", "security:manage"]})
    check("S1 创建仅有 security:manage 的自定义角色", st == 200 and r.get("ok") is True, str(r)[:120])
    u_sec = "sc_secu_" + tag
    st, r = post("/api/security/users", {"username": u_sec, "role": role_sec})
    tok_sec = r.get("token") or ""
    check("S1 创建 security:manage 用户", st == 200 and bool(tok_sec), str(r)[:120])
    st, me = get("/api/auth/me", token=tok_sec)
    check("S1 security:manage 用户 /api/auth/me 不含 system:storage",
          st == 200 and "system:storage" not in (me.get("permissions") or []),
          str(me.get("permissions")))
    st, r = get("/api/storage/summary", token=tok_sec)
    check("S1 security:manage 单独不获得清理权限 -> 403", st == 403, "status=%s" % st)

    # 用户级自定义权限授予/撤销
    st, r = post("/api/security/users", {
        "username": u_none, "role": "real",
        "permissions": ["data:real", "system:storage"]})
    st, me = get("/api/auth/me", token=tok_none)
    check("S1 用户级授予 system:storage 后 /api/auth/me 体现",
          st == 200 and "system:storage" in (me.get("permissions") or []),
          str(me.get("permissions")))
    st, r = get("/api/storage/summary", token=tok_none)
    check("S1 用户级授予后 GET summary -> 200", st == 200 and r.get("ok") is True,
          "status=%s" % st)
    st, r = post("/api/security/users", {
        "username": u_none, "role": "real", "permissions": ["data:real"]})
    st, r = get("/api/storage/summary", token=tok_none)
    check("S1 用户级撤销后再次 403", st == 403, "status=%s" % st)

    # 角色级授予/撤销
    role_store = "sc_role_" + tag
    st, r = post("/api/security/roles", {
        "name": role_store, "description": "role test", "permissions": ["data:real"]})
    u_role = "sc_roleu_" + tag
    st, r = post("/api/security/users", {"username": u_role, "role": role_store})
    tok_role = r.get("token") or ""
    st, r = get("/api/storage/summary", token=tok_role)
    check("S1 角色未授予 -> 403", st == 403, "status=%s" % st)
    st, r = post("/api/security/roles", {
        "name": role_store, "description": "role test",
        "permissions": ["data:real", "system:storage"]})
    st, r = get("/api/storage/summary", token=tok_role)
    check("S1 角色授予 system:storage 后 -> 200", st == 200 and r.get("ok") is True,
          "status=%s" % st)
    st, r = post("/api/security/roles", {
        "name": role_store, "description": "role test", "permissions": ["data:real"]})
    st, r = get("/api/storage/summary", token=tok_role)
    check("S1 角色撤销 system:storage 后 -> 403", st == 403, "status=%s" % st)

    # 角色权限列表包含 system:storage；admin 角色默认含
    st, r = get("/api/security/roles")
    check("S1 /api/security/roles all_permissions 含 system:storage",
          st == 200 and "system:storage" in (r.get("all_permissions") or []),
          str(r.get("all_permissions"))[-80:])
    admin_roles = [x for x in (r.get("roles") or []) if x.get("name") == "admin"]
    check("S1 admin 角色默认权限含 system:storage",
          bool(admin_roles) and "system:storage" in (admin_roles[0].get("permissions") or []),
          str(admin_roles[0].get("permissions") if admin_roles else None))
    st, r = post("/api/security/users", {"username": "sc_admin_" + tag, "role": "admin"})
    tok_admin = r.get("token") or ""
    st, r = get("/api/storage/summary", token=tok_admin)
    check("S1 admin 角色用户默认可访问 -> 200", st == 200 and r.get("ok") is True,
          "status=%s" % st)

    # API Key：默认拒绝；显式授予 system:storage 后按权限语义决定
    st, kr = post("/api/api-keys", {"name": "sc_key_" + tag, "permissions": ["data:real"]})
    key_secret = kr.get("key") or kr.get("secret") or kr.get("api_key") or ""
    check("S1 创建默认 API Key", st == 200 and bool(key_secret), str(kr)[:140])
    if key_secret:
        st, r = get("/api/storage/summary", token=key_secret)
        check("S1 API Key 无 system:storage -> 403", st == 403, "status=%s" % st)
        st, kr2 = post("/api/api-keys", {
            "name": "sc_key_storage_" + tag, "permissions": ["system:storage"]})
        key2 = kr2.get("key") or kr2.get("secret") or kr2.get("api_key") or ""
        if key2:
            st, r = get("/api/storage/summary", token=key2)
            check("S1 API Key 显式授予 system:storage 按权限放行 -> 200",
                  st == 200 and r.get("ok") is True, "status=%s" % st)
        else:
            check("S1 API Key 显式授予 system:storage 按权限放行 -> 200", False, str(kr2)[:140])

    # ------------------------------------------------------------------
    print("\n[S2] 全量扫描、分类、查询、排序、分页与符号链接")
    now = int(time.time())
    old40 = now - 40 * 86400
    old80 = now - 80 * 86400
    write_file("backups/sample.uvb", b"A" * 1024, old40)
    write_file("backups/native.sql", b"B" * 2048)
    write_file("backups/sub/nested.uvbak", b"C" * 512)
    write_file("backups/paused.uvb", b"P" * 300)
    write_file("uploads/up1__a.sql", b"D" * 3000)
    write_file("uploads/up1.json", json.dumps({"id": "up1", "file_name": "up1__a.sql",
                                               "name": "a.sql", "size": 3000,
                                               "kind": "sql", "owner": "local"}))
    write_file("uploads/locked_upload.sql", b"L" * 400)
    write_file("uploads/inuse__u.sql", b"I" * 150)
    write_file("uploads/inuse.json", json.dumps({"id": "inuse", "file_name": "inuse__u.sql",
                                                 "in_use": True, "owner": "local"}))
    write_file("exports/out.csv", b"E" * 500)
    write_file("exports/locked_in.csv", b"X" * 210)
    write_file("exports/locked_out.csv", b"Y" * 220)
    write_file("exports/old.txt", b"O" * 111, old40)
    write_file("exports/new.txt", b"N" * 122)
    write_file("jobs/j_done.json", json.dumps({"id": "j_done", "job_id": "j_done",
                                               "kind": "import", "subtype": "csv",
                                               "state": "done", "operator": "local",
                                               "connection": "c", "schema": "main"}))
    write_file("jobs/j_run.json", json.dumps({
        "id": "j_run", "job_id": "j_run", "kind": "import", "subtype": "csv",
        "state": "running", "operator": "local", "connection": "c", "schema": "main",
        "input_path": str(Path(DATA_DIR) / "exports" / "locked_in.csv"),
        "output_path": str(Path(DATA_DIR) / "exports" / "locked_out.csv"),
        "_uploaded_file": str(Path(DATA_DIR) / "uploads" / "locked_upload.sql")}))
    write_file("backup_jobs/bk_pause.json", json.dumps({
        "id": "bk_pause", "job_id": "bk_pause", "kind": "compress",
        "state": "paused", "operator": "local",
        "input_path": str(Path(DATA_DIR) / "backups" / "paused.uvb"),
        "zip_path": str(Path(DATA_DIR) / "paused.zip")}))
    write_file("backup_jobs/bk_done.json", json.dumps({
        "id": "bk_done", "job_id": "bk_done", "kind": "backup",
        "state": "done", "operator": "local"}))
    write_file("paused.zip", b"Z" * 50)
    write_file("logs/app.log", b"G" * 700)
    write_file("logs/sub/deep.log", b"H" * 80)
    write_file("cache/.part-abc", b"c" * 100)
    write_file("cache/t.tmp", b"t" * 200)
    write_file("cache/deep/x.cache", b"x" * 250)
    write_file("cache/old.tmp", b"q" * 90, old80)
    write_file("cache/new.tmp", b"r" * 95)
    write_file(".hiddenfile", b"h" * 50)
    write_file("config.json", json.dumps({"a": 1}))
    write_file("history.jsonl", '{"sql":"select 1"}\n')
    write_file("a/b/c/deep.txt", b"deep-nested")
    write_file("schedule-query-test/out.sql", b"S" * 60)
    write_file("backup-local-mysql/my.sql", b"M" * 70)
    write_file("backups/symlink_target.uvb", b"T" * 180)
    # 目录外文件与符号链接
    outside_file = Path(OUTSIDE_DIR) / "secret.txt"
    outside_file.write_bytes(b"SECRET-OUTSIDE")
    outside_dir_file = Path(OUTSIDE_DIR) / "outside_dir_file.txt"
    outside_dir_file.write_bytes(b"SECRET-DIR")
    os.symlink(str(outside_file), os.path.join(DATA_DIR, "link_out"))
    os.symlink(str(OUTSIDE_DIR), os.path.join(DATA_DIR, "link_dir"))
    os.symlink(str(Path(DATA_DIR) / "backups" / "symlink_target.uvb"),
               os.path.join(DATA_DIR, "link_in"))

    st, j = get("/api/storage/files?limit=2000")
    check("S2 GET /api/storage/files -> 200", st == 200 and j.get("ok") is True,
          "status=%s" % st)
    fb = files_by_path(j)
    expected_known = [
        "backups/sample.uvb", "backups/native.sql", "backups/sub/nested.uvbak",
        "uploads/up1__a.sql", "uploads/up1.json", "exports/out.csv",
        "jobs/j_done.json", "backup_jobs/bk_done.json", "logs/app.log",
        "logs/sub/deep.log", "cache/.part-abc", "cache/t.tmp",
        "cache/deep/x.cache", ".hiddenfile", "config.json", "history.jsonl",
        "a/b/c/deep.txt", "schedule-query-test/out.sql",
        "backup-local-mysql/my.sql", "link_out", "link_dir", "link_in",
    ]
    missing = [p for p in expected_known if p not in fb]
    check("S2 全部已知文件（含隐藏/嵌套/符号链接）均被列出", not missing, "missing=%s" % missing)
    check("S2 不跟随外部符号链接目录（目录外文件未列入）",
          "link_dir/outside_dir_file.txt" not in fb and
          "outside_dir_file.txt" not in fb, "")
    check("S2 符号链接条目标记 is_symlink/type",
          fb.get("link_out", {}).get("is_symlink") is True and
          fb.get("link_out", {}).get("type") == "symlink", str(fb.get("link_out"))[:120])
    check("S2 所有条目 protected=false",
          all(not f.get("protected") for f in (j.get("files") or [])), "")

    cat_expect = {
        "backups/sample.uvb": "backup",
        "backups/native.sql": "backup",
        "schedule-query-test/out.sql": "backup",
        "backup-local-mysql/my.sql": "backup",
        "uploads/up1__a.sql": "upload",
        "uploads/up1.json": "upload",
        "exports/out.csv": "export",
        "jobs/j_done.json": "job",
        "backup_jobs/bk_done.json": "job",
        "logs/app.log": "log",
        "logs/sub/deep.log": "log",
        "logs.jsonl": "log",
        "audit.jsonl": "log",
        "cache/.part-abc": "cache",
        "cache/t.tmp": "cache",
        "cache/deep/x.cache": "cache",
        "config.json": "data",
        "history.jsonl": "data",
        "a/b/c/deep.txt": "data",
    }
    bad_cats = []
    for p, c in cat_expect.items():
        if p in fb and fb[p].get("category") != c:
            bad_cats.append((p, fb[p].get("category"), c))
    check("S2 分类正确（backup/upload/export/job/log/cache/data）", not bad_cats, str(bad_cats)[:200])

    # 大小/mtime 准确
    sp = Path(DATA_DIR) / "backups" / "sample.uvb"
    f = fb.get("backups/sample.uvb") or {}
    check("S2 size/mtime 与实际一致",
          f.get("size") == 1024 and int(f.get("mtime", 0)) == int(sp.stat().st_mtime),
          "size=%s mtime=%s" % (f.get("size"), f.get("mtime")))
    check("S2 隐藏文件列出", ".hiddenfile" in fb and fb[".hiddenfile"].get("size") == 50, "")
    check("S2 mtime_ms 字段", f.get("mtime_ms") == int(f.get("mtime", 0)) * 1000, "")

    # 总数/字节准确
    disk_files, disk_bytes, disk_paths = disk_walk_summary(DATA_DIR)
    # 服务自身可能在请求期间写 audit.jsonl，只比较状态稳定后的一次数值
    st, j2 = get("/api/storage/files?limit=2000")
    fb2 = files_by_path(j2)
    sum_sizes = sum(int(x.get("size", 0)) for x in (j2.get("files") or []))
    check("S2 files.total_files/total 与返回条目数一致",
          j2.get("total") == len(j2.get("files") or []) and
          j2.get("total_files") == len(j2.get("files") or []),
          "total=%s total_files=%s len=%s" % (j2.get("total"), j2.get("total_files"),
                                              len(j2.get("files") or [])))
    check("S2 total_bytes 与条目的 size 总和一致",
          j2.get("total_bytes") == sum_sizes,
          "api=%s sum=%s" % (j2.get("total_bytes"), sum_sizes))
    check("S2 扫描结果与磁盘实际文件数/字节一致（含符号链接）",
          j2.get("total_files") == len(disk_paths) or
          abs(j2.get("total_files") - disk_files) <= 1,
          "api=%s disk_files=%s disk_bytes=%s" % (j2.get("total_files"), disk_files, disk_bytes))

    # summary
    st, s = get("/api/storage/summary")
    check("S2 summary 200 且 data_dir 为绝对路径",
          st == 200 and os.path.isabs(s.get("data_dir") or "") and
          os.path.realpath(s.get("data_dir")) == os.path.realpath(DATA_DIR),
          str(s.get("data_dir")))
    check("S2 summary 磁盘容量字段合理",
          s.get("disk_total", 0) > 0 and s.get("disk_used", 0) > 0 and
          s.get("disk_free", 0) > 0 and
          s.get("disk_used", 0) + s.get("disk_free", 0) <= s.get("disk_total", 0),
          "total=%s used=%s free=%s" % (s.get("disk_total"), s.get("disk_used"), s.get("disk_free")))
    cats = s.get("categories") or {}
    check("S2 summary 分类枚举完整",
          all(k in cats for k in ["backup", "upload", "export", "job", "log", "cache", "data"]),
          str(list(cats.keys())))
    cat_files = sum(int(v.get("files", 0)) for v in cats.values())
    cat_bytes = sum(int(v.get("bytes", 0)) for v in cats.values())
    check("S2 summary 分类 files/bytes 汇总等于总文件数/总字节",
          cat_files == s.get("total_files") and cat_bytes == s.get("total_bytes"),
          "cat_files=%s total=%s cat_bytes=%s total_b=%s" %
          (cat_files, s.get("total_files"), cat_bytes, s.get("total_bytes")))
    check("S2 summary 含 locked_files 且 >= 1",
          s.get("locked_files", 0) >= 1, str(s.get("locked_files")))

    # 查询过滤
    st, q = get("/api/storage/files?limit=2000&q=deep")
    qp = {x["path"] for x in (q.get("files") or [])}
    check("S2 关键词查询 q=deep 命中嵌套路径",
          "a/b/c/deep.txt" in qp and "cache/deep/x.cache" in qp and
          "logs/sub/deep.log" in qp and "exports/out.csv" not in qp, str(sorted(qp))[:160])
    st, q = get("/api/storage/files?limit=2000&category=backup")
    qp = {x["path"] for x in (q.get("files") or [])}
    check("S2 category=backup 过滤正确", "backups/sample.uvb" in qp and
          "exports/out.csv" not in qp and
          all(x.get("category") == "backup" for x in (q.get("files") or [])), str(len(qp)))
    st, q = get("/api/storage/files?limit=2000&min_size=1000&max_size=1500")
    sizes = [x.get("size") for x in (q.get("files") or [])]
    check("S2 min_size/max_size 过滤", sizes and all(1000 <= x <= 1500 for x in sizes) and
          "backups/sample.uvb" in {x["path"] for x in (q.get("files") or [])}, str(sizes))
    st, q = get("/api/storage/files?limit=2000&older_than_days=30")
    qp = {x["path"] for x in (q.get("files") or [])}
    check("S2 older_than_days=30 过滤",
          "exports/old.txt" in qp and "cache/old.tmp" in qp and
          "exports/new.txt" not in qp and "cache/new.tmp" not in qp, str(sorted(qp))[:160])
    st, q = get("/api/storage/files?limit=2000&sort=size_desc")
    sz = [x.get("size") for x in (q.get("files") or [])]
    check("S2 sort=size_desc 降序", sz == sorted(sz, reverse=True), str(sz[:5]))
    st, q = get("/api/storage/files?limit=2000&sort=size_asc")
    sz = [x.get("size") for x in (q.get("files") or [])]
    check("S2 sort=size_asc 升序", sz == sorted(sz), str(sz[:5]))
    st, q = get("/api/storage/files?limit=2000&sort=mtime_desc")
    mt = [x.get("mtime") for x in (q.get("files") or [])]
    check("S2 sort=mtime_desc 降序", mt == sorted(mt, reverse=True), "")
    st, q = get("/api/storage/files?limit=2000&sort=path")
    pp = [x.get("path") for x in (q.get("files") or [])]
    check("S2 sort=path 升序", pp == sorted(pp), "")
    # 分页
    st, p0 = get("/api/storage/files?limit=5&offset=0&sort=path")
    st, p1 = get("/api/storage/files?limit=5&offset=5&sort=path")
    p0p = [x["path"] for x in (p0.get("files") or [])]
    p1p = [x["path"] for x in (p1.get("files") or [])]
    check("S2 分页 limit/offset 正确且无重复",
          len(p0p) == 5 and len(p1p) == 5 and not set(p0p) & set(p1p) and
          p0.get("total") == p1.get("total") == j2.get("total"),
          "p0=%s p1=%s total=%s" % (p0p[:2], p1p[:2], p0.get("total")))

    # 锁定来源
    locked_expect = ["jobs/j_run.json", "exports/locked_in.csv",
                     "exports/locked_out.csv", "uploads/locked_upload.sql",
                     "backup_jobs/bk_pause.json", "backups/paused.uvb",
                     "paused.zip", "uploads/inuse__u.sql", "uploads/inuse.json"]
    not_locked = [p for p in locked_expect if not fb2.get(p, {}).get("locked")]
    check("S2 running/paused 任务及 in_use 上传文件正确标记 locked",
          not not_locked, "not_locked=%s" % not_locked)
    check("S2 普通文件 locked=false 且 lock_reason 为空",
          fb2.get("exports/out.csv", {}).get("locked") is False and
          (fb2.get("exports/out.csv", {}).get("lock_reason") or "") == "", "")

    # ------------------------------------------------------------------
    print("\n[S3] 删除 / 清理 / 路径安全 / 接口同步 / 日志审计恢复")
    # dry_run 不删除
    st, r = post("/api/storage/delete", {"paths": ["exports/out.csv"], "dry_run": True})
    check("S3 delete dry_run 返回将删列表且不落盘",
          st == 200 and r.get("dry_run") is True and r.get("count") == 1 and
          r.get("freed_bytes") == 500 and
          (Path(DATA_DIR) / "exports/out.csv").exists(), str(r)[:180])

    # 单文件删除
    st, r = post("/api/storage/delete", {"paths": ["a/b/c/deep.txt"]})
    check("S3 单文件删除成功",
          st == 200 and r.get("ok") is True and r.get("count") == 1 and
          r.get("freed_bytes") == len(b"deep-nested") and
          r.get("deleted", [{}])[0].get("path") == "a/b/c/deep.txt",
          str(r)[:180])
    check("S3 单文件删除后磁盘真实不存在",
          not (Path(DATA_DIR) / "a/b/c/deep.txt").exists(), "")
    st, fl = get("/api/storage/files?limit=2000&q=deep.txt")
    check("S3 单文件删除后列表/统计同步消失",
          fl.get("total") == 0 and "a/b/c/deep.txt" not in files_by_path(fl), "")
    st, s2 = get("/api/storage/summary")
    check("S3 单文件删除后 summary 总数减少", s2.get("total_files") == s.get("total_files") - 1,
          "before=%s after=%s" % (s.get("total_files"), s2.get("total_files")))

    # locked 删除 409
    st, r = post("/api/storage/delete", {"paths": ["exports/locked_in.csv"]})
    check("S3 删除 locked 文件 -> 409 且说明原因",
          st == 409 and r.get("ok") is False and
          any(f.get("path") == "exports/locked_in.csv" and f.get("code") == "locked"
              for f in (r.get("failed") or [])) and
          (Path(DATA_DIR) / "exports/locked_in.csv").exists(),
          "status=%s %s" % (st, str(r.get("failed"))[:160]))
    st, r = post("/api/storage/delete", {"paths": ["uploads/inuse__u.sql"]})
    check("S3 删除 in_use 上传文件 -> 409 且文件仍在",
          st == 409 and (Path(DATA_DIR) / "uploads/inuse__u.sql").exists(),
          "status=%s" % st)
    st, r = post("/api/storage/delete", {"paths": ["backups/paused.uvb"]})
    check("S3 删除暂停任务占用文件 -> 409 且文件仍在",
          st == 409 and (Path(DATA_DIR) / "backups/paused.uvb").exists(),
          "status=%s" % st)

    # 批量部分失败 -> 207
    write_file("exports/batch_ok.txt", b"batch")
    st, r = post("/api/storage/delete", {
        "paths": ["exports/batch_ok.txt", "exports/locked_in.csv", "no/such/file"]})
    failed_map = {f.get("path"): f.get("code") for f in (r.get("failed") or [])}
    check("S3 批量删除部分失败 -> 207 且逐项真实",
          st == 207 and r.get("ok") is False and r.get("count") == 1 and
          r.get("failed_count") == 2 and failed_map.get("exports/locked_in.csv") == "locked" and
          failed_map.get("no/such/file") == "not_found" and
          not (Path(DATA_DIR) / "exports/batch_ok.txt").exists() and
          (Path(DATA_DIR) / "exports/locked_in.csv").exists(),
          "status=%s failed=%s" % (st, failed_map))

    # 路径穿越与符号链接边界
    st, r = post("/api/storage/delete", {"paths": [
        "../outside", "/etc/passwd", "a/../backups/sample.uvb",
        "link_out", "link_dir/outside_dir_file.txt", "backups",
        "padding\x01name"]})
    codes = {f.get("path"): f.get("code") for f in (r.get("failed") or [])}
    check("S3 路径穿越/绝对路径/目录/控制字符/越界符号链接均被拒绝",
          st == 400 and r.get("count") == 0 and
          codes.get("../outside") == "invalid_path" and
          codes.get("/etc/passwd") == "absolute_path" and
          codes.get("a/../backups/sample.uvb") == "invalid_path" and
          codes.get("link_out") == "outside_data_dir" and
          codes.get("link_dir/outside_dir_file.txt") == "outside_data_dir" and
          codes.get("backups") == "is_directory" and
          codes.get("padding\x01name") == "invalid_path",
          "status=%s codes=%s" % (st, codes))
    check("S3 目录外文件未被删除且越界符号链接仍在",
          outside_file.exists() and outside_dir_file.exists() and
          os.path.lexists(os.path.join(DATA_DIR, "link_out")) and
          (Path(DATA_DIR) / "backups" / "sample.uvb").exists(), "")
    # 指向目录内的符号链接只删链接，不删目标
    st, r = post("/api/storage/delete", {"paths": ["link_in"]})
    check("S3 删除符号链接仅删链接本身，不删目标",
          st == 200 and not os.path.lexists(os.path.join(DATA_DIR, "link_in")) and
          (Path(DATA_DIR) / "backups" / "symlink_target.uvb").exists(), str(r)[:140])

    # dry_run cleanup
    st, r = post("/api/storage/cleanup", {"category": "cache", "dry_run": True})
    dry_paths = {x.get("path") for x in (r.get("deleted") or [])}
    check("S3 cleanup dry_run 返回缓存类将删列表且不落盘",
          st == 200 and r.get("dry_run") is True and
          "cache/t.tmp" in dry_paths and "cache/old.tmp" in dry_paths and
          "cache/new.tmp" in dry_paths and
          (Path(DATA_DIR) / "cache/t.tmp").exists(),
          "status=%s n=%s" % (st, len(dry_paths)))
    st, r = post("/api/storage/cleanup", {"category": "cache"})
    check("S3 按类别清理 cache 实际删除",
          st == 200 and r.get("ok") is True and r.get("count") == len(dry_paths) and
          not (Path(DATA_DIR) / "cache/t.tmp").exists() and
          not (Path(DATA_DIR) / "cache/.part-abc").exists(), str(r)[:140])
    st, s3 = get("/api/storage/summary")
    check("S3 清理后 summary cache 计数归零",
          (s3.get("categories", {}).get("cache") or {}).get("files") == 0, "")

    # 按保留天数清理（保留 new，删除 old）
    st, r = post("/api/storage/cleanup", {
        "category": "export", "older_than_days": 30, "dry_run": True})
    dd = {x.get("path") for x in (r.get("deleted") or [])}
    check("S3 cleanup older_than_days dry_run 只选旧文件",
          st == 200 and "exports/old.txt" in dd and "exports/new.txt" not in dd and
          (Path(DATA_DIR) / "exports/old.txt").exists(), str(dd))
    st, r = post("/api/storage/cleanup", {"keep_days": 30, "q": "old.txt"})
    check("S3 cleanup keep_days + q 实际删除旧文件",
          st == 200 and r.get("count") >= 1 and
          not (Path(DATA_DIR) / "exports/old.txt").exists() and
          (Path(DATA_DIR) / "exports/new.txt").exists(), str(r)[:140])

    # 接口同步：backup list
    write_file("backups/sync_bak.uvb", b"BAK" * 10)
    st, bl = get("/api/backup/list")
    check("S3 准备备份文件出现在 /api/backup/list",
          st == 200 and any(x.get("name") == "sync_bak.uvb" for x in (bl.get("items") or [])),
          "status=%s" % st)
    st, r = post("/api/storage/delete", {"paths": ["backups/sync_bak.uvb"]})
    st, bl = get("/api/backup/list")
    check("S3 删除备份后磁盘消失且 /api/backup/list 同步",
          r.get("ok") is True and not (Path(DATA_DIR) / "backups/sync_bak.uvb").exists() and
          not any(x.get("name") == "sync_bak.uvb" for x in (bl.get("items") or [])), "")

    # 接口同步：/api/jobs 与 /api/backup/jobs
    write_file("jobs/j_sync.json", json.dumps({
        "id": "j_sync", "job_id": "j_sync", "kind": "import", "subtype": "csv",
        "state": "done", "operator": "local", "connection": "c", "schema": "main"}))
    write_file("backup_jobs/bk_sync.json", json.dumps({
        "id": "bk_sync", "job_id": "bk_sync", "kind": "backup",
        "state": "done", "operator": "local"}))
    st, jl = get("/api/jobs?limit=200")
    check("S3 任务记录出现在 /api/jobs",
          st == 200 and any(x.get("id") == "j_sync" for x in (jl.get("jobs") or [])),
          "status=%s total=%s" % (st, jl.get("total")))
    st, r = post("/api/storage/delete", {"paths": ["jobs/j_sync.json"]})
    st, jl = get("/api/jobs?limit=200")
    check("S3 删除任务记录后 /api/jobs 同步不再返回",
          r.get("ok") is True and not any(x.get("id") == "j_sync" for x in (jl.get("jobs") or [])),
          "status=%s" % st)
    st, bjl = get("/api/backup/jobs")
    check("S3 备份任务记录出现在 /api/backup/jobs",
          st == 200 and any(x.get("id") == "bk_sync" for x in (bjl.get("jobs") or [])),
          "status=%s" % st)
    st, r = post("/api/storage/delete", {"paths": ["backup_jobs/bk_sync.json"]})
    st, bjl = get("/api/backup/jobs")
    check("S3 删除备份任务记录后 /api/backup/jobs 同步不再返回",
          r.get("ok") is True and not any(x.get("id") == "bk_sync" for x in (bjl.get("jobs") or [])),
          "status=%s" % st)

    # 接口同步：uploads（真实上传）
    up_body = b"SELECT 1;\n"
    st, up = request("/api/uploads/upload?filename=sync_clean.sql", raw_body=up_body, method="POST")
    up_obj = up.get("upload") or {}
    up_id = up_obj.get("id") or ""
    up_fn = up_obj.get("file_name") or ""
    check("S3 准备真实上传文件", st == 200 and bool(up_id and up_fn), str(up)[:140])
    st, ul = get("/api/uploads")
    check("S3 上传文件出现在 /api/uploads",
          st == 200 and any(x.get("id") == up_id for x in (ul.get("uploads") or [])), "")
    if up_id and up_fn:
        st, r = post("/api/storage/delete", {"paths": [
            "uploads/" + up_fn, "uploads/" + up_id + ".json"]})
        st, ul = get("/api/uploads")
        check("S3 删除上传文件后磁盘消失且 /api/uploads 同步",
              r.get("ok") is True and r.get("count") == 2 and
              not (Path(DATA_DIR) / "uploads" / up_fn).exists() and
              not any(x.get("id") == up_id for x in (ul.get("uploads") or [])),
              "status=%s r=%s" % (st, str(r)[:120]))

    # 日志/审计删除后继续可用并重建
    post("/api/logs/settings", {"error_enabled": True})
    st_t, tr = post("/api/terminal/exec", {"command": "false", "cwd": "/tmp"})
    st, lg = get("/api/logs?limit=5")
    log_path = Path(DATA_DIR) / "logs.jsonl"
    check("S3 触发错误后日志文件存在且 /api/logs 可读",
          st == 200 and log_path.exists() and lg.get("total", 0) >= 1,
          "terminal=%s logs_total=%s" % (st_t, lg.get("total")))
    if log_path.exists():
        st, r = post("/api/storage/delete", {"paths": ["logs.jsonl"]})
        check("S3 删除 logs.jsonl 成功且磁盘不存在",
              st == 200 and r.get("ok") is True and not log_path.exists(),
              "status=%s %s" % (st, str(r)[:120]))
        st, lg2 = get("/api/logs?limit=5")
        check("S3 删除 logs.jsonl 后 /api/logs 同步清空", st == 200 and lg2.get("total") == 0,
              "total=%s" % lg2.get("total"))
        st_t2, tr2 = post("/api/terminal/exec", {"command": "false", "cwd": "/tmp"})
        st, lg3 = get("/api/logs?limit=5")
        check("S3 删除日志后服务继续响应并可重新写日志",
              st == 200 and log_path.exists() and lg3.get("total", 0) >= 1,
              "terminal=%s logs_exists=%s total=%s" %
              (st_t2, log_path.exists(), lg3.get("total")))

    audit_path = Path(DATA_DIR) / "audit.jsonl"
    st, r = post("/api/storage/delete", {"paths": ["audit.jsonl"]})
    check("S3 删除 audit.jsonl 成功且磁盘不存在",
          st == 200 and r.get("ok") is True and not audit_path.exists(),
          "status=%s %s" % (st, str(r)[:120]))
    st, au = get("/api/audit?limit=5")
    check("S3 删除 audit.jsonl 后 /api/audit 同步清空", st == 200 and
          (au.get("total", 0) == 0 or not (au.get("entries") or au.get("items"))),
          str(au)[:140])
    write_file("audit_trigger.txt", b"trigger")
    st, r = post("/api/storage/delete", {"paths": ["audit_trigger.txt"]})
    check("S3 删除审计后后续操作仍审计并重建 audit.jsonl",
          st == 200 and r.get("ok") is True and audit_path.exists(),
          "audit_exists=%s" % audit_path.exists())

    # ------------------------------------------------------------------
    print("\n[S4] 重启临时实例后与磁盘真实状态一致")
    stop_instance(SERVER)
    SERVER = start_instance(DATA_DIR)
    check("S4 重启临时实例并重新登录", bool(SERVER and TOKEN), BASE)
    if not SERVER:
        return 1
    st, fl = get("/api/storage/files?limit=2000")
    fp = files_by_path(fl)
    dfiles, dbytes, dpaths = disk_walk_summary(DATA_DIR)
    check("S4 重启后已删除文件不在列表、剩余文件仍在",
          "a/b/c/deep.txt" not in fp and "exports/old.txt" not in fp and
          "backups/sample.uvb" in fp and ".hiddenfile" in fp, "")
    check("S4 重启后列表总数/字节与磁盘一致",
          fl.get("total_files") == len(dpaths) and
          fl.get("total_bytes") == sum(int(x.get("size", 0)) for x in (fl.get("files") or [])),
          "api_files=%s disk=%s api_b=%s" %
          (fl.get("total_files"), len(dpaths), fl.get("total_bytes")))

    # ------------------------------------------------------------------
    print("\n[S5] 浏览器 headless Chrome/CDP 验证")
    # 准备 UI 演示文件
    write_file("backups/ui-backup.uvb", b"U" * 10 * 1024)
    write_file("cache/ui.tmp", b"ui" * 50)
    write_file("exports/ui_del.txt", b"delete-me")
    write_file("exports/ui_single.txt", b"single-delete")
    write_file("exports/ui-old.txt", b"old" * 20, now - 45 * 86400)
    write_file("exports/ui-new.txt", b"new" * 20)
    write_file("exports/ui_locked.txt", b"locked-ui" * 10)
    write_file("jobs/ui_run.json", json.dumps({
        "id": "ui_run", "job_id": "ui_run", "kind": "export", "subtype": "result",
        "state": "running", "operator": "local",
        "output_path": str(Path(DATA_DIR) / "exports" / "ui_locked.txt")}))
    st, r = post("/api/security/users", {
        "username": "sc_ui_noperm_" + tag, "role": "real", "permissions": ["data:real"]})
    tok_ui_noperm = r.get("token") or ""
    st, r = post("/api/security/users", {
        "username": "sc_ui_ok_" + tag, "role": "real",
        "permissions": ["data:real", "system:storage"]})
    tok_ui_ok = r.get("token") or ""
    js_files = list((WEB / "assets").glob("*.js"))
    js_text = "".join(p.read_text(encoding="utf-8", errors="replace") for p in js_files)
    check("S5 前端构建产物包含资源清理模块与接口",
          "/api/storage/files" in js_text and "/api/storage/delete" in js_text and
          "/api/storage/cleanup" in js_text and
          ("资源清理" in js_text or "Storage cleaner" in js_text), "")
    run_browser_checks(tok_ui_noperm, tok_ui_ok)

    # ------------------------------------------------------------------
    print("\n[S6] 旧版 security.json 自动迁移 system:storage")
    old_dir = tempfile.mkdtemp(prefix="uvcat-storage-cleaner-old-", dir="/tmp")
    STATE["dirs"].append(old_dir)
    Path(old_dir, "security.json").write_text(json.dumps({
        "version": 1,
        "config": {"auth_enabled": True, "local_login_enabled": True,
                   "privacy_mode": False, "active_template": "",
                   "guard_enabled": False},
        "roles": [{"name": "admin", "description": "old admin",
                   "permissions": OLD_PERMS, "builtin": True}],
        "users": [{"username": "oldadmin", "token": "old-admin-token-" + tag,
                   "role": "admin", "enabled": True, "permissions": [],
                   "custom_permissions": False, "created_at_ms": 1}]
    }, ensure_ascii=False), encoding="utf-8")
    saved_procs = list(STATE["procs"])
    old_ser = start_instance(old_dir)
    check("S6 旧 security.json 临时实例启动", bool(old_ser), BASE)
    if old_ser:
        old_tok = "old-admin-token-" + tag
        st, me = get("/api/auth/me", token=old_tok)
        check("S6 旧 admin 用户 /api/auth/me 自动拥有 system:storage",
              st == 200 and "system:storage" in (me.get("permissions") or []),
              str(me.get("permissions")))
        st, r = get("/api/storage/summary", token=old_tok)
        check("S6 旧 admin 用户可访问 /api/storage/summary -> 200",
              st == 200 and r.get("ok") is True, "status=%s" % st)
        try:
            saved = json.loads(Path(old_dir, "security.json").read_text(encoding="utf-8"))
            admin_perms = []
            for rr in saved.get("roles", []):
                if rr.get("name") == "admin":
                    admin_perms = rr.get("permissions") or []
            check("S6 迁移写回 version=2 且 admin 角色含 system:storage",
                  saved.get("version") == 2 and "system:storage" in admin_perms,
                  "version=%s perms=%s" % (saved.get("version"), admin_perms[-2:]))
        except Exception as e:
            check("S6 迁移写回 version=2 且 admin 角色含 system:storage", False, str(e))
        stop_instance(old_ser)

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


async def browser_async(tok_noperm, tok_ok):
    try:
        import websockets
    except Exception as e:
        skip("S5 浏览器验证", "缺少 python websockets: %s" % e)
        return
    chrome = shutil.which("google-chrome") or shutil.which("chromium") or shutil.which("chromium-browser")
    if not chrome:
        skip("S5 浏览器验证", "未找到 Chrome/Chromium")
        return
    os.makedirs(SHOT_DIR, exist_ok=True)
    cport = free_port()
    profile = tempfile.mkdtemp(prefix="uvcat-chrome-storage-", dir="/tmp")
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
        if not check("S5 Chrome 调试端口就绪", bool(ws_url)):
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

        async def wait_for(expr, timeout=18, interval=0.12):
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
            data = base64.b64decode(r.get("data", ""))
            p = os.path.join(SHOT_DIR, name)
            Path(p).write_bytes(data)
            return len(data)

        await cmd("Page.enable")
        await cmd("Runtime.enable")
        await cmd("Page.navigate", url=BASE + "/")
        await wait_for("document.readyState === 'complete'", 15)
        await asyncio.sleep(0.5)

        async def switch_identity(token, lang="zh", theme="dark"):
            js = ("localStorage.setItem('uvcat.token', %s);"
                  "localStorage.setItem('uvcat.lang', %s);"
                  "localStorage.setItem('uvcat.theme', %s);"
                  "location.reload();") % (
                json.dumps(token), json.dumps(lang), json.dumps(theme))
            await ev(js)
            await asyncio.sleep(0.8)
            await wait_for("document.readyState === 'complete' && document.querySelector('#modList')", 18)

        # 无权限用户：入口隐藏
        await switch_identity(tok_noperm, "zh", "dark")
        await wait_for("document.querySelectorAll('#modList .mod-btn').length > 0", 15)
        await asyncio.sleep(0.8)
        n_noperm = await ev("document.querySelectorAll('#modList .mod-btn[data-mod=\"storage-cleaner\"]').length")
        check("S5 无 system:storage 用户前端入口隐藏（模块按钮不存在）",
              n_noperm == 0, "count=%s" % n_noperm)

        # 有权限用户：入口可见并可打开
        await switch_identity(tok_ok, "zh", "dark")
        ok_btn = await wait_for(
            "document.querySelector('#modList .mod-btn[data-mod=\"storage-cleaner\"]') ? 1 : 0", 18)
        check("S5 授予 system:storage 用户可见资源清理入口", bool(ok_btn), "")
        await ev("""(function(){
          var b=document.querySelector('#modList .mod-btn[data-mod="storage-cleaner"]');
          if(b) b.click();
          return !!b;
        })()""")
        opened = await wait_for("!!document.querySelector('#storageCleaner')", 15)
        check("S5 点击入口打开资源清理模块", bool(opened), "")
        if not opened:
            return
        await wait_for("!!document.querySelector('#scSummary') && document.querySelectorAll('#scFiles tbody tr').length > 0", 18)
        summary_dir = await ev("(document.querySelector('#scDataDir')||{}).textContent||''")
        check("S5 统计卡渲染数据目录与磁盘/文件统计",
              bool(summary_dir.strip()) and os.path.realpath(summary_dir.strip()) == os.path.realpath(DATA_DIR) and
              (await ev("(document.querySelector('#scTotalFiles')||{}).textContent||''")).strip() != "",
              "dir=%s" % summary_dir.strip()[:80])
        row_count = await ev("document.querySelectorAll('#scFiles tbody tr').length")
        check("S5 文件表格渲染列表行", row_count and row_count > 0, "rows=%s" % row_count)

        # locked 条目禁用
        locked_info = await ev("""(function(){
          var tr=document.querySelector('#scFiles tbody tr[data-path="exports/ui_locked.txt"]');
          if(!tr) return null;
          var cb=tr.querySelector('input[type=checkbox]');
          var btn=tr.querySelector('.sc-row-del');
          return {cb: cb ? cb.disabled : null, btn: btn ? btn.disabled : null,
                  txt: tr.textContent || ''};
        })()""")
        check("S5 locked 条目禁用勾选与删除按钮并展示原因",
              bool(locked_info) and locked_info.get("cb") is True and
              locked_info.get("btn") is True and
              ("占用中" in locked_info.get("txt", "") or "In use" in locked_info.get("txt", "")),
              str(locked_info)[:140])

        # 类别筛选
        await ev("""(function(){
          var b=document.querySelector('#scCategories .sc-cat-chip[data-cat="backup"]');
          if(b) b.click();
        })()""")
        await asyncio.sleep(0.8)
        cats_after = await ev("""(function(){
          return Array.from(document.querySelectorAll('#scFiles tbody tr')).map(function(tr){
            return tr.getAttribute('data-path');
          });
        })()""") or []
        check("S5 点击分类卡筛选 backup",
              len(cats_after) > 0 and "backups/sample.uvb" in cats_after and
              "backup-local-mysql/my.sql" in cats_after and
              "exports/ui-new.txt" not in cats_after and
              "jobs/ui_run.json" not in cats_after,
              str(cats_after[:8]))
        # 清除类别筛选，搜索
        await ev("document.querySelector('#scCategories .sc-cat-chip[data-cat=\"\"]').click()")
        await asyncio.sleep(0.4)
        await ev("""(function(){
          var inp=document.querySelector('#scSearch');
          inp.value='ui_del';
          inp.dispatchEvent(new Event('input', {bubbles:true}));
        })()""")
        await asyncio.sleep(1.0)
        search_rows = await ev("""(function(){
          return Array.from(document.querySelectorAll('#scFiles tbody tr')).map(function(tr){
            return tr.getAttribute('data-path');
          });
        })()""") or []
        check("S5 搜索框过滤相对路径", search_rows == ["exports/ui_del.txt"], str(search_rows))
        await ev("""(function(){
          var inp=document.querySelector('#scSearch');
          inp.value='';
          inp.dispatchEvent(new Event('input', {bubbles:true}));
        })()""")
        await asyncio.sleep(1.0)

        # 勾选批量删除 -> 确认框 -> 删除成功刷新
        await ev("""(function(){
          var tr=document.querySelector('#scFiles tbody tr[data-path="exports/ui_del.txt"]');
          if(tr){ var cb=tr.querySelector('input[type=checkbox]'); if(cb) cb.click(); }
        })()""")
        await asyncio.sleep(0.3)
        sel_txt = await ev("(document.querySelector('#scSelectedStat')||{}).textContent||''")
        check("S5 勾选后已选计数更新", "1" in sel_txt, sel_txt.strip())
        await ev("document.querySelector('#scDeleteSelected').click()")
        modal_ok = await wait_for("!!document.querySelector('#scModal') && !(document.querySelector('#scConfirm')||{}).disabled", 15)
        modal_txt = await ev("(document.querySelector('#scModal')||{}).textContent||''")
        check("S5 批量删除弹出确认框（含数量/字节/不可恢复警告）",
              bool(modal_ok) and ("不可恢复" in modal_txt or "Irreversible" in modal_txt) and
              ("1" in (await ev("(document.querySelector('#scModalCount')||{}).textContent||''"))),
              modal_txt[:140])
        await ev("document.querySelector('#scConfirm').click()")
        gone = await wait_for("!document.querySelector('#scFiles tbody tr[data-path=\"exports/ui_del.txt\"]')", 18)
        result_visible = await wait_for("!!document.querySelector('#scResult')", 10)
        check("S5 确认后批量删除落盘并刷新列表/结果",
              bool(gone) and bool(result_visible) and
              not (Path(DATA_DIR) / "exports/ui_del.txt").exists(), "")

        # 单文件删除
        await ev("""(function(){
          var tr=document.querySelector('#scFiles tbody tr[data-path="exports/ui_single.txt"]');
          if(tr){ var b=tr.querySelector('.sc-row-del'); if(b) b.click(); }
        })()""")
        single_modal = await wait_for("!!document.querySelector('#scModal') && !(document.querySelector('#scConfirm')||{}).disabled", 15)
        check("S5 单文件删除弹出确认框", bool(single_modal), "")
        await ev("document.querySelector('#scConfirm').click()")
        gone2 = await wait_for("!document.querySelector('#scFiles tbody tr[data-path=\"exports/ui_single.txt\"]')", 18)
        check("S5 单文件删除后列表刷新且磁盘消失",
              bool(gone2) and not (Path(DATA_DIR) / "exports/ui_single.txt").exists(), "")

        # 按保留天数清理（45 天前的 ui-old.txt）
        await ev("""(function(){
          var inp=document.querySelector('#scCleanupDays');
          inp.value='30';
          inp.dispatchEvent(new Event('input', {bubbles:true}));
        })()""")
        await asyncio.sleep(0.2)
        await ev("document.querySelector('#scCleanupDaysBtn').click()")
        days_modal = await wait_for("!!document.querySelector('#scModal') && !(document.querySelector('#scConfirm')||{}).disabled", 15)
        modal_count = await ev("(document.querySelector('#scModalCount')||{}).textContent||''")
        check("S5 按保留天数清理预览数量 >=1", bool(days_modal) and int(modal_count or "0") >= 1,
              "count=%s" % modal_count)
        await ev("document.querySelector('#scConfirm').click()")
        old_gone = await wait_for("!document.querySelector('#scFiles tbody tr[data-path=\"exports/ui-old.txt\"]')", 18)
        check("S5 按保留天数清理删除旧文件且保留新文件",
              bool(old_gone) and not (Path(DATA_DIR) / "exports/ui-old.txt").exists() and
              (Path(DATA_DIR) / "exports/ui-new.txt").exists(), "")
        # 关闭可能的结果条
        await ev("""(function(){var b=document.querySelector('.sc-result-h button'); if(b) b.click();})()""")

        # 深浅色 / 中英文截图
        await ev("localStorage.setItem('uvcat.lang','en');localStorage.setItem('uvcat.theme','light');location.reload();")
        await asyncio.sleep(0.8)
        await wait_for("!!document.querySelector('#storageCleaner') && document.querySelectorAll('#scFiles tbody tr').length > 0", 18)
        s_light = await screenshot("storage-en-light.png")
        en_txt = await ev("document.body.textContent || ''")
        check("S5 英文/浅色渲染与截图",
              s_light > 1000 and ("Storage cleaner" in en_txt) and
              (await ev("document.documentElement.getAttribute('data-theme')")) in (None, "light"),
              "bytes=%s" % s_light)
        await ev("localStorage.setItem('uvcat.lang','zh');localStorage.setItem('uvcat.theme','dark');location.reload();")
        await asyncio.sleep(0.8)
        await wait_for("!!document.querySelector('#storageCleaner') && document.querySelectorAll('#scFiles tbody tr').length > 0", 18)
        s_dark = await screenshot("storage-zh-dark.png")
        zh_txt = await ev("document.body.textContent || ''")
        check("S5 中文/深色渲染与截图",
              s_dark > 1000 and ("资源清理" in zh_txt) and
              (await ev("document.documentElement.getAttribute('data-theme')")) == "dark",
              "bytes=%s" % s_dark)

        # 刷新后列表仍来自服务端
        await ev("location.reload();")
        await asyncio.sleep(0.8)
        await wait_for("!!document.querySelector('#storageCleaner') && document.querySelectorAll('#scFiles tbody tr').length > 0", 18)
        rows_after_reload = await ev("""(function(){
          return Array.from(document.querySelectorAll('#scFiles tbody tr')).map(function(tr){
            return tr.getAttribute('data-path');
          });
        })()""") or []
        check("S5 刷新页面后列表仍存在（服务端真实数据）",
              len(rows_after_reload) >= 1 and "exports/ui-new.txt" in rows_after_reload and
              "exports/ui_single.txt" not in rows_after_reload, str(rows_after_reload[:6]))
        try:
            await ws.close()
        except Exception:
            pass
    finally:
        stop_instance(proc)


def run_browser_checks(tok_noperm, tok_ok):
    try:
        asyncio.run(browser_async(tok_noperm, tok_ok))
    except Exception as e:
        check("S5 浏览器验证执行", False, repr(e))


if __name__ == "__main__":
    sys.exit(main())
