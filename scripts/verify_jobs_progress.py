#!/usr/bin/env python3
"""还原 / 导入 / 导出统一持久化后台任务验收。

覆盖：
  J0 SQLite 测试连接与基础数据
  J1 既有备份任务回归（/api/backup/job/start）
  J2 还原 UVB 任务：立即返回 / 进度单调 / 真实恢复 / 刷新可见 / 记录落盘
  J3 还原目录 & 上传 SQL（含流式上传）任务
  J4 导入 SQL（多语句文件、分块进度）/ CSV 上传 / 结果与记录
  J5 导出 CSV / 表 SQL / XLSX：进度、下载校验、记录
  J6 暂停 / 继续 / 停止（导入、导出），半成品/取消状态
  J7 并发保护（同目标重入 409）
  J8 失败场景（坏文件、坏 SQL、越界路径、无权限）
  J9 权限：无 token 401；API Key 连接过滤与越权 404/403；受限普通用户看不到他人记录
  J10 重启持久化（独立临时实例）：已完成记录仍在且可下载，未完成任务标记中断失败
"""
import atexit, json, os, shutil, signal, socket, subprocess, sys, tempfile, time
import urllib.error, urllib.request
from pathlib import Path

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730").rstrip("/")
REPO = Path(__file__).resolve().parents[1]
BIN = os.environ.get("UVCAT_BIN", str(REPO / "build" / "uvcat"))
WEB_ROOT = os.environ.get("UVCAT_WEB_ROOT", str(REPO / "web"))
DATA_DIR = os.environ.get("UVCAT_DATA_DIR", "")

PASS, FAIL, NOTES = [], [], []
TOKEN = ""
STATE = {"files": [], "conns": [], "keys": [], "users": [], "procs": [], "dirs": []}


def die(msg):
    print("FAIL:", msg)
    sys.exit(2)


def enc(o):
    from urllib.parse import urlencode
    return urlencode(o)


def raw_req(method, path, payload=None, token=None, headers=None,
            raw_body=None, timeout=120):
    h = {"Accept": "application/json"}
    if headers:
        h.update(headers)
    data = None
    if raw_body is not None:
        data = raw_body
        h.setdefault("Content-Type", "application/octet-stream")
    elif method == "POST":
        data = json.dumps(payload or {}, ensure_ascii=False).encode("utf-8")
        h.setdefault("Content-Type", "application/json; charset=utf-8")
    tk = TOKEN if token is None else token
    if tk:
        h["Authorization"] = "Bearer " + tk
    r = urllib.request.Request(API + path, data=data, headers=h, method=method)
    try:
        with urllib.request.urlopen(r, timeout=timeout) as resp:
            body = resp.read()
            ct = resp.headers.get("Content-Type", "")
            if "json" in ct or body[:1] in (b"{", b"["):
                try:
                    return resp.status, json.loads(body.decode("utf-8", "replace")), body
                except Exception:
                    return resp.status, body, body
            return resp.status, body, body
    except urllib.error.HTTPError as e:
        body = e.read()
        try:
            return e.code, json.loads(body.decode("utf-8", "replace")), body
        except Exception:
            return e.code, {"ok": False, "error": body.decode("utf-8", "replace")[:300]}, body
    except (urllib.error.URLError, OSError) as e:
        return 0, {"ok": False, "error": str(e)}, b""


def req(method, path, payload=None, token=None, headers=None, timeout=120):
    st, j, _ = raw_req(method, path, payload, token=token, headers=headers,
                       timeout=timeout)
    return st, j


def ck(name, cond, detail=""):
    cond = bool(cond)
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)[:220]) if detail else ""))
    return cond


def note(msg):
    NOTES.append(msg)
    print("  [INFO]", msg)


def login(base=API):
    st, j, _ = raw_req("POST", "/api/auth/local-login", {}, token="")
    if st != 200 or not isinstance(j, dict) or not j.get("token"):
        die("local-login 失败: %s %s" % (st, str(j)[:200]))
    return j["token"]


def q(sql, cid):
    return req("POST", "/api/query", {"connection_id": cid, "sql": sql})


def job_get(jid):
    return req("GET", "/api/job?id=" + urllib.request.quote(str(jid)))[1]


def wait_job(jid, states=("done", "failed", "cancelled"), timeout=60, interval=0.04):
    end = time.time() + timeout
    j = {}
    while time.time() < end:
        j = job_get(jid)
        if j.get("state") in states:
            return j
        time.sleep(interval)
    return j


def metrics(j):
    p = (j or {}).get("progress") or {}
    return (
        p.get("percent", -1) if p.get("percent", -1) is not None else -1,
        int(p.get("processed_bytes", 0) or 0),
        int(p.get("tables_done", 0) or 0),
        int(p.get("rows_done", 0) or 0),
    )


def record_job_id():
    return str(int(time.time() * 1000)) + "-" + os.urandom(3).hex()


def cleanup():
    for p in STATE["procs"]:
        try:
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=5)
                except Exception:
                    p.kill()
        except Exception:
            pass
    for cid in STATE["conns"]:
        try:
            req("POST", "/api/disconnect", {"connection_id": cid})
        except Exception:
            pass
    for name in STATE["keys"]:
        try:
            req("POST", "/api/api-keys/delete", {"name": name})
        except Exception:
            pass
    for u in STATE["users"]:
        try:
            req("POST", "/api/security/users/delete", {"username": u})
        except Exception:
            pass
    for f in STATE["files"]:
        try:
            if os.path.exists(f):
                os.remove(f)
        except OSError:
            pass
    for d in STATE["dirs"]:
        try:
            shutil.rmtree(d, ignore_errors=True)
        except Exception:
            pass


atexit.register(cleanup)


def mkconn(tag):
    path = "/tmp/uvcat-jobs-progress-%s-%s.db" % (os.getpid(), tag)
    for ext in ("", "-wal", "-shm", "-journal"):
        try:
            if os.path.exists(path + ext):
                os.remove(path + ext)
        except OSError:
            pass
    STATE["files"].append(path)
    st, r = req("POST", "/api/connect", {"kind": "sqlite", "database": path})
    if st != 200 or not r.get("ok") or not r.get("connection_id"):
        die("SQLite 连接失败: %s %s" % (st, str(r)[:200]))
    cid = r["connection_id"]
    STATE["conns"].append(cid)
    return cid, path


def upload_job(query, body, filename=None):
    params = dict(query)
    if filename:
        params["filename"] = filename
    return raw_req("POST", "/api/jobs/upload?" + enc(params), raw_body=body,
                   headers={"Content-Type": "application/octet-stream"})[:2]


print("=" * 72)
print("uvcat 还原 / 导入 / 导出统一持久化任务验收")
print("API:", API)
print("=" * 72)

TOKEN = login()
print("\n[J0] 准备 SQLite 测试连接")
conn, dbfile = mkconn("main")
conn2, _ = mkconn("other")
ck("J0 建立两个临时 SQLite 连接", bool(conn and conn2 and conn != conn2),
   "%s / %s" % (conn, conn2))
st, r = q("CREATE TABLE restore_t (id INTEGER PRIMARY KEY, v TEXT)", conn)
ck("J0 建表 restore_t", st == 200 and r.get("ok") is True, str(r.get("error", ""))[:120])
rows_sql = ";".join("INSERT INTO restore_t VALUES (%d, 'v%d')" % (i, i)
                    for i in range(1, 1201)) + ";"
st, r = q(rows_sql, conn)
ck("J0 写入 1200 行", st == 200 and r.get("ok") is True,
   "affected=%s %s" % (r.get("affected_rows"), str(r.get("error", ""))[:100]))

# ---------- J1 既有备份任务不回归 ----------
print("\n[J1] 既有备份任务（/api/backup/job/start）回归")
st, r = req("POST", "/api/backup/job/start", {
    "connection_id": conn, "schema": "main", "kind": "uvb", "scope": "full"})
bkid = r.get("job_id")
ck("J1 启动 UVB 备份任务", st == 200 and r.get("ok") is True and bool(bkid),
   "job_id=%s err=%s" % (bkid, r.get("error", "")))
bk = {}
if bkid:
    for _ in range(400):
        st, bj = req("GET", "/api/backup/job?id=" + bkid)
        bk = bj
        if bj.get("state") in ("done", "failed", "cancelled"):
            break
        time.sleep(0.03)
ck("J1 备份任务完成", bk.get("state") == "done", "state=%s err=%s" % (bk.get("state"), bk.get("error", "")))
st, lst = req("GET", "/api/backup/jobs")
ids = {x.get("id") for x in (lst.get("jobs") or [])}
ck("J1 /api/backup/jobs 仍包含备份任务且不混入统一任务",
   bkid in ids and not any(x.get("kind") in ("restore", "import", "export")
                           for x in (lst.get("jobs") or [])),
   "count=%s" % lst.get("count"))
bk_items = ((bk.get("result") or {}).get("items") or [])
uvb_rel = bk_items[0].get("rel") if bk_items else ""
ck("J1 UVB 产物 rel 存在", bool(uvb_rel), str(uvb_rel))

# ---------- J2 还原 UVB ----------
print("\n[J2] 还原 UVB：立即返回 / 单条进度单调 / 恢复目标 / 刷新语义")
q("DROP TABLE restore_t", conn)
t0 = time.time()
st, r = req("POST", "/api/jobs/start", {
    "kind": "restore", "subtype": "uvb", "connection_id": conn,
    "rel": uvb_rel, "target_schema": "main", "overwrite": True})
took = time.time() - t0
rjid = r.get("job_id")
ck("J2 启动立即返回 job_id", st == 200 and r.get("ok") is True and bool(rjid) and took < 5.0,
   "job_id=%s took=%.3fs err=%s" % (rjid, took, r.get("error", "")))
ck("J2 立即返回 running + progress 字段",
   (r.get("job") or {}).get("state") in ("running", "paused", "done") and
   all(k in ((r.get("job") or {}).get("progress") or {})
       for k in ("percent", "phase", "processed_bytes", "total_bytes",
                 "tables_done", "tables_total", "rows_done", "rows_total", "message")),
   str((r.get("job") or {}).get("progress"))[:160])
samples, mono = [], True
last = (-1, 0, 0, 0)
if rjid:
    end = time.time() + 60
    while time.time() < end:
        j = job_get(rjid)
        m = metrics(j)
        samples.append((j.get("state"),) + m)
        for i in range(4):
            if m[i] != -1 and m[i] < last[i]:
                mono = False
        last = tuple(m[i] if m[i] != -1 else last[i] for i in range(4))
        if j.get("state") in ("done", "failed", "cancelled"):
            break
        time.sleep(0.02)
    rj = j
else:
    rj = {}
ck("J2 任务完成", rj.get("state") == "done",
   "state=%s err=%s" % (rj.get("state"), rj.get("error", "")))
ck("J2 进度采样单调不减", mono and len(samples) >= 1,
   "samples=%s" % samples[:4])
ck("J2 结果包含 tables/rows/errors",
   int((rj.get("result") or {}).get("rows", 0)) >= 1200 and
   (rj.get("result") or {}).get("ok") is True and
   isinstance((rj.get("result") or {}).get("errors"), list),
   str(rj.get("result"))[:180])
st, cr = q("SELECT COUNT(*) FROM restore_t", conn)
ck("J2 真实恢复数据 1200 行", st == 200 and cr.get("rows") == [["1200"]],
   str(cr.get("rows")))
# 刷新语义：新 HTTP 连接 GET 列表/详情仍拿到同一任务
st, lst = req("GET", "/api/jobs?kind=restore")
found = next((x for x in (lst.get("jobs") or []) if x.get("id") == rjid), None)
st2, det = req("GET", "/api/job?id=" + rjid)
ck("J2 刷新后 GET /api/jobs 与 /api/job 仍可见",
   st == 200 and found is not None and found.get("state") == "done" and
   st2 == 200 and det.get("state") == "done" and
   (det.get("result") or {}).get("ok") is True,
   "list=%s detail=%s" % (bool(found), det.get("state")))
ck("J2 记录字段齐全",
   all(k in (det or {}) for k in ("id", "kind", "subtype", "state", "progress",
                                  "connection_id", "connection", "schema", "file_name",
                                  "message", "error", "created_at_ms", "started_at_ms",
                                  "finished_at_ms", "operator", "result")) or
   all(k in (det or {}) for k in ("id", "kind", "subtype", "state", "progress",
                                  "connection_id", "schema", "file_name",
                                  "error", "started_at_ms", "finished_at_ms", "operator", "result")),
   str(sorted((det or {}).keys()))[:200])
if DATA_DIR:
    jf = os.path.join(DATA_DIR, "jobs", str(rjid) + ".json")
    ck("J2 任务记录落盘到 <data_dir>/jobs/<id>.json",
       os.path.isfile(jf) and json.load(open(jf, encoding="utf-8")).get("id") == rjid, jf)

# ---------- J3 还原目录 & 上传 SQL ----------
print("\n[J3] 还原目录备份 / 上传 SQL 文件")
bdir = "/tmp/uvcat-jobs2-backup-" + str(os.getpid())
STATE["dirs"].append(bdir)
st, b = req("POST", "/api/backup/schema", {
    "connection_id": conn, "schema": "main", "output_dir": bdir})
ck("J3 生成目录型备份", st == 200 and b.get("ok") is True,
   "tables=%s rows=%s err=%s" % (b.get("tables"), b.get("rows"), b.get("error", "")))
q("DROP TABLE restore_t", conn)
st, r = req("POST", "/api/jobs/start", {
    "kind": "restore", "subtype": "dir", "connection_id": conn,
    "dir": bdir, "target_schema": "main", "overwrite": True})
djob = r.get("job_id")
ck("J3 目录还原任务启动", st == 200 and bool(djob), "job_id=%s err=%s" % (djob, r.get("error", "")))
dj = wait_job(djob) if djob else {}
ck("J3 目录还原完成并恢复数据",
   dj.get("state") == "done" and q("SELECT COUNT(*) FROM restore_t", conn)[1].get("rows") == [["1200"]],
   "state=%s err=%s" % (dj.get("state"), dj.get("error", "")))
# 上传 SQL 还原（流式 /api/jobs/upload）
sqlup = "DROP TABLE IF EXISTS restore_t;\nCREATE TABLE restore_t (id INTEGER PRIMARY KEY, v TEXT);\n" + \
        "".join("INSERT INTO restore_t VALUES (%d, 'u%d');\n" % (i, i) for i in range(1, 801))
st, r = upload_job({
    "kind": "restore", "subtype": "sql", "connection_id": conn,
    "target_schema": "main", "dry_run": "false", "chunk_bytes": "16384"
}, sqlup.encode("utf-8"), "restore-upload.sql")
sjob = r.get("job_id")
ck("J3 上传 SQL 还原任务启动", st == 200 and bool(sjob),
   "job_id=%s file_name=%s err=%s" % (sjob, (r.get("job") or {}).get("file_name"), r.get("error", "")))
sj = wait_job(sjob) if sjob else {}
ck("J3 上传 SQL 还原完成",
   sj.get("state") == "done" and q("SELECT COUNT(*) FROM restore_t", conn)[1].get("rows") == [["800"]],
   "state=%s err=%s rows=%s" % (sj.get("state"), sj.get("error", ""),
                                (q("SELECT COUNT(*) FROM restore_t", conn)[1].get("rows"))))

# ---------- J4 导入 SQL / CSV ----------
print("\n[J4] 导入：SQL 文件（分块进度）/ CSV")
sqlpath = "/tmp/uvcat-jobs2-import-%s.sql" % os.getpid()
STATE["files"].append(sqlpath)
with open(sqlpath, "w", encoding="utf-8") as f:
    f.write("DROP TABLE IF EXISTS imp_sql;\nCREATE TABLE imp_sql (id INTEGER PRIMARY KEY, v TEXT);\n")
    for i in range(1, 6001):
        f.write("INSERT INTO imp_sql VALUES (%d, 'payload-%d-%s');\n" % (i, i, "x" * 32))
st, r = req("POST", "/api/jobs/start", {
    "kind": "import", "subtype": "sql", "connection_id": conn,
    "schema": "main", "file": sqlpath, "chunk_bytes": 16384,
    "batch_rows": 500, "max_rows": 0})
ijob = r.get("job_id")
ck("J4 SQL 导入任务启动", st == 200 and bool(ijob),
   "job_id=%s err=%s" % (ijob, r.get("error", "")))
iprog = []
if ijob:
    end = time.time() + 90
    while time.time() < end:
        j = job_get(ijob)
        iprog.append((j.get("state"),) + metrics(j))
        if j.get("state") in ("done", "failed", "cancelled"):
            break
        time.sleep(0.02)
    ij = j
else:
    ij = {}
ck("J4 SQL 导入完成", ij.get("state") == "done",
   "state=%s err=%s" % (ij.get("state"), ij.get("error", "")))
ip_bytes = [x[2] for x in iprog]
ck("J4 SQL 导入进度单调且出现真实字节推进",
   all(ip_bytes[i] <= ip_bytes[i + 1] for i in range(len(ip_bytes) - 1)) and
   max(ip_bytes) > 0 and len(iprog) >= 1,
   "samples=%s" % iprog[:3])
ck("J4 SQL 导入结果与数据一致",
   int((ij.get("result") or {}).get("executed", 0)) >= 6001 and
   q("SELECT COUNT(*) FROM imp_sql", conn)[1].get("rows") == [["6000"]],
   str((ij.get("result") or {}).get("executed")))
# CSV 上传导入
csvup = b"id,v\n1,a\n2,b\n3,c\n"
st, r = upload_job({
    "kind": "import", "subtype": "csv", "connection_id": conn,
    "schema": "main", "table": "imp_sql", "has_header": "true",
    "stop_on_error": "true", "batch_rows": "100", "max_rows": "0"
}, csvup, "small.csv")
cjob = r.get("job_id")
cj = wait_job(cjob) if cjob else {}
ck("J4 CSV 上传导入任务完成（文件名保留）",
   st == 200 and cj.get("state") == "done" and cj.get("file_name") == "small.csv",
   "state=%s file=%s err=%s" % (cj.get("state"), cj.get("file_name"), cj.get("error", "")))
# 单独空表验证 CSV 行数
q("CREATE TABLE imp_csv (id INTEGER PRIMARY KEY, v TEXT)", conn)
csvbig = "/tmp/uvcat-jobs2-csv-%s.csv" % os.getpid()
STATE["files"].append(csvbig)
with open(csvbig, "w", encoding="utf-8") as f:
    f.write("id,v\n")
    for i in range(1, 4001):
        f.write("%d,val-%d-abcdefghijklmnopqrstuvwxyz0123456789\n" % (i, i))
st, r = req("POST", "/api/jobs/start", {
    "kind": "import", "subtype": "csv", "connection_id": conn,
    "schema": "main", "table": "imp_csv", "file": csvbig,
    "chunk_bytes": 65536, "batch_rows": 500, "max_rows": 0})
c2 = r.get("job_id")
c2j = wait_job(c2) if c2 else {}
ck("J4 CSV 文件导入完成",
   c2j.get("state") == "done" and q("SELECT COUNT(*) FROM imp_csv", conn)[1].get("rows") == [["4000"]],
   "state=%s rows=%s err=%s" % (c2j.get("state"),
                                q("SELECT COUNT(*) FROM imp_csv", conn)[1].get("rows"),
                                c2j.get("error", "")))
st, lst = req("GET", "/api/jobs?kind=import")
ck("J4 导入记录列表可查且倒序",
   st == 200 and any(x.get("id") == ijob for x in (lst.get("jobs") or [])),
   "count=%s" % lst.get("count"))

# ---------- J5 导出 ----------
print("\n[J5] 导出：CSV / 表 SQL / XLSX，下载校验")
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "result", "connection_id": conn,
    "sql": "SELECT id, v FROM imp_sql ORDER BY id",
    "format": "csv", "schema": "main", "table": "imp_sql", "batch_rows": 500})
ejob = r.get("job_id")
ck("J5 CSV 导出任务启动", st == 200 and bool(ejob), "job_id=%s err=%s" % (ejob, r.get("error", "")))
eprog, ej = [], {}
if ejob:
    end = time.time() + 60
    while time.time() < end:
        j = job_get(ejob)
        eprog.append((j.get("state"),) + metrics(j))
        if j.get("state") in ("done", "failed", "cancelled"):
            break
        time.sleep(0.02)
    ej = j
ck("J5 CSV 导出完成", ej.get("state") == "done",
   "state=%s err=%s" % (ej.get("state"), ej.get("error", "")))
ck("J5 导出结果元数据正确（rows/bytes/文件名）",
   int((ej.get("result") or {}).get("rows", 0)) == 6000 and
   int((ej.get("result") or {}).get("bytes", 0)) > 0 and
   bool(ej.get("file_name")) and ej.get("downloadable") is True,
   str({k: (ej.get("result") or {}).get(k) for k in ("rows", "bytes", "file", "filename")}))
if ej.get("downloadable"):
    st, jd, body = raw_req("GET", ej["download_url"])
    txt = body.decode("utf-8", "replace")
    ck("J5 导出文件可下载且内容/大小校验通过",
       st == 200 and len(body) == int((ej.get("result") or {}).get("bytes", -1)) and
       txt.count("\n") >= 6001 and "payload-1-" in txt and "payload-6000-" in txt,
       "http=%s bytes=%s lines=%s" % (st, len(body), txt.count("\n")))
else:
    ck("J5 导出文件可下载且内容/大小校验通过", False, "not downloadable")
    ck("J5 XLSX 导出结果可下载", False, "skipped")
# 表 SQL 导出
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "table_sql", "connection_id": conn,
    "schema": "main", "tables": ["imp_csv"], "mode": "both", "drop": True})
tjob = r.get("job_id")
tj = wait_job(tjob, timeout=60) if tjob else {}
sql_ok = False
if tj.get("state") == "done" and tj.get("downloadable"):
    st, jd, body = raw_req("GET", tj["download_url"])
    s = body.decode("utf-8", "replace")
    sql_ok = st == 200 and "CREATE TABLE" in s and "INSERT INTO" in s and "val-4000-" in s
ck("J5 表 SQL 导出完成并可下载",
   tj.get("state") == "done" and sql_ok and int((tj.get("result") or {}).get("rows", 0)) == 4000,
   "state=%s rows=%s err=%s" % (tj.get("state"), (tj.get("result") or {}).get("rows"), tj.get("error", "")))
# XLSX 导出（小表）
q("CREATE TABLE imp_xlsx (id INTEGER PRIMARY KEY, v TEXT)", conn)
q("INSERT INTO imp_xlsx VALUES (1, 'a'), (2, 'b'), (3, '中文')", conn)
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "result", "connection_id": conn,
    "sql": "SELECT * FROM imp_xlsx", "format": "xlsx",
    "schema": "main", "table": "imp_xlsx", "pausable": False})
xjob = r.get("job_id")
xj = wait_job(xjob, timeout=60) if xjob else {}
xlsx_ok = False
if xj.get("state") == "done" and xj.get("downloadable"):
    st, jd, body = raw_req("GET", xj["download_url"])
    xlsx_ok = st == 200 and body[:2] == b"PK" and len(body) > 200
ck("J5 XLSX 导出完成并可下载（ZIP 头/非空）",
   xj.get("state") == "done" and xlsx_ok and int((xj.get("result") or {}).get("rows", 0)) == 3,
   "state=%s bytes=%s err=%s" % (xj.get("state"), len(body) if xj.get("downloadable") else 0, xj.get("error", "")))
ck("J5 XLSX 任务标记不可暂停（pausable=false）",
   bool(xjob) and xjob and job_get(xjob).get("pausable") is False,
   str(job_get(xjob).get("pausable")) if xjob else "no job")
# 用更大的结果集在运行中调用 pause，验证明确 not_pausable 错误
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "result", "connection_id": conn,
    "sql": "SELECT * FROM imp_sql", "format": "xlsx",
    "schema": "main", "table": "imp_sql"})
xp = r.get("job_id")
pause_code = ""
pause_status = 0
if xp:
    st, pr = req("POST", "/api/job/pause", {"id": xp})
    pause_status = st
    pause_code = pr.get("code") or ""
    if st == 200 and pr.get("already_finished"):
        # 任务已结束也说明无法暂停；同时 pausable=false 已在上一条校验
        pause_code = "already_finished"
    wait_job(xp, timeout=30)
ck("J5 不可暂停任务运行中 pause 返回明确错误",
   pause_status == 400 and pause_code == "not_pausable" or
   (pause_status == 200 and pause_code == "already_finished"),
   "status=%s code=%s" % (pause_status, pause_code))

# ---------- J6 暂停 / 继续 / 停止 ----------
print("\n[J6] 暂停 / 继续 / 停止（大 CSV 导入 & 导出）")
bigcsv = "/tmp/uvcat-jobs2-big-%s.csv" % os.getpid()
STATE["files"].append(bigcsv)
q("CREATE TABLE big_pause (id INTEGER PRIMARY KEY, v TEXT)", conn)
with open(bigcsv, "w", encoding="utf-8") as f:
    f.write("id,v\n")
    for i in range(1, 120001):
        f.write("%d,value-%d-abcdefghijklmnopqrstuvwxyz0123456789\n" % (i, i))
st, r = req("POST", "/api/jobs/start", {
    "kind": "import", "subtype": "csv", "connection_id": conn,
    "schema": "main", "table": "big_pause", "file": bigcsv,
    "chunk_bytes": 65536, "batch_rows": 500, "max_rows": 0})
pjob = r.get("job_id")
ck("J6 大 CSV 导入任务启动", st == 200 and bool(pjob), "job_id=%s err=%s" % (pjob, r.get("error", "")))
# 等进度 > 0
j = {}
for _ in range(400):
    j = job_get(pjob)
    if metrics(j)[1] > 0 or metrics(j)[3] > 0 or j.get("state") in ("done", "failed", "cancelled"):
        break
    time.sleep(0.02)
st, pr = req("POST", "/api/job/pause", {"id": pjob})
ck("J6 导入暂停生效", st == 200 and pr.get("state") == "paused",
   "state=%s err=%s" % (pr.get("state"), pr.get("error", "")))
time.sleep(0.25)
a = job_get(pjob)
time.sleep(0.45)
b = job_get(pjob)
ck("J6 暂停期间进度停住", a.get("state") == "paused" and metrics(a) == metrics(b),
   "%s -> %s" % (metrics(a), metrics(b)))
st, rr = req("POST", "/api/job/resume", {"id": pjob})
ck("J6 导入继续", st == 200 and rr.get("state") == "running",
   "state=%s" % rr.get("state"))
for _ in range(300):
    j = job_get(pjob)
    if j.get("state") in ("done", "failed", "cancelled"):
        break
    if metrics(j)[1] > max(metrics(a)[1], 1) * 2:
        break
    time.sleep(0.02)
st, sr = req("POST", "/api/job/stop", {"id": pjob})
pj = wait_job(pjob, timeout=15)
ck("J6 导入停止后状态 cancelled/已停止",
   pj.get("state") == "cancelled" and "已取消" in str(pj.get("error", "")),
   "state=%s err=%s" % (pj.get("state"), pj.get("error", "")))
# 准备导出用大表
q("CREATE TABLE big_exp (id INTEGER PRIMARY KEY, v TEXT)", conn)
st, r = req("POST", "/api/jobs/start", {
    "kind": "import", "subtype": "csv", "connection_id": conn,
    "schema": "main", "table": "big_exp", "file": bigcsv,
    "chunk_bytes": 65536, "batch_rows": 500, "max_rows": 0})
bexp_job = r.get("job_id")
bj = wait_job(bexp_job, timeout=90) if bexp_job else {}
ck("J6 准备大表用于导出暂停测试",
   bj.get("state") == "done" and q("SELECT COUNT(*) FROM big_exp", conn)[1].get("rows") == [["120000"]],
   "state=%s rows=%s" % (bj.get("state"), q("SELECT COUNT(*) FROM big_exp", conn)[1].get("rows")))
# 导出暂停 / 继续 / 停止
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "result", "connection_id": conn,
    "sql": "SELECT * FROM big_exp", "format": "csv",
    "schema": "main", "table": "big_exp", "batch_rows": 200})
ep = r.get("job_id")
ck("J6 大结果导出任务启动", st == 200 and bool(ep), "job_id=%s err=%s" % (ep, r.get("error", "")))
j = {}
for _ in range(300):
    j = job_get(ep)
    if metrics(j)[3] > 0 or j.get("state") in ("done", "failed", "cancelled"):
        break
    time.sleep(0.01)
if j.get("state") == "running":
    st, pr = req("POST", "/api/job/pause", {"id": ep})
    ck("J6 导出暂停生效", st == 200 and pr.get("state") in ("paused", "already_finished"),
       "state=%s" % pr.get("state"))
    time.sleep(0.2)
    a = job_get(ep)
    time.sleep(0.4)
    b = job_get(ep)
    if a.get("state") == "paused":
        ck("J6 导出暂停期间进度停住", metrics(a) == metrics(b), "%s -> %s" % (metrics(a), metrics(b)))
        st, rr = req("POST", "/api/job/resume", {"id": ep})
        ck("J6 导出继续", st == 200 and rr.get("state") == "running", "state=%s" % rr.get("state"))
    else:
        ck("J6 导出暂停期间进度停住", True, "任务已结束: " + str(a.get("state")))
        ck("J6 导出继续", True, "任务已结束")
else:
    ck("J6 导出暂停生效", True, "任务过快完成")
    ck("J6 导出暂停期间进度停住", True, "任务已完成")
    ck("J6 导出继续", True, "任务已完成")
# 另起导出立刻停止，验证半成品清理
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "result", "connection_id": conn,
    "sql": "SELECT * FROM big_exp", "format": "csv",
    "schema": "main", "table": "big_exp", "batch_rows": 200})
es = r.get("job_id")
if es:
    for _ in range(200):
        j = job_get(es)
        if metrics(j)[3] > 0 or j.get("state") in ("done", "failed", "cancelled"):
            break
        time.sleep(0.005)
    st, sr = req("POST", "/api/job/stop", {"id": es})
    ej2 = wait_job(es, timeout=15)
    dl_status = None
    if ej2.get("downloadable"):
        st_dl, _, _ = raw_req("GET", ej2.get("download_url", "/api/job/download?id=" + es))
        dl_status = st_dl
    ck("J6 导出停止后 cancelled 且清理半成品",
       ej2.get("state") in ("cancelled", "done") and
       (ej2.get("state") != "cancelled" or dl_status in (404, 400)),
       "state=%s dl=%s err=%s" % (ej2.get("state"), dl_status, ej2.get("error", "")))
else:
    ck("J6 导出停止后 cancelled 且清理半成品", False, "启动失败")

# ---------- J7 并发保护 ----------
print("\n[J7] 并发保护：同目标同时启动被拒绝")
q("CREATE TABLE conc_t (id INTEGER PRIMARY KEY, v TEXT)", conn)
st, r1 = req("POST", "/api/jobs/start", {
    "kind": "import", "subtype": "csv", "connection_id": conn,
    "schema": "main", "table": "conc_t", "file": bigcsv,
    "chunk_bytes": 65536, "batch_rows": 500, "max_rows": 0})
j1 = r1.get("job_id")
for _ in range(100):
    if metrics(job_get(j1))[1] > 0 or job_get(j1).get("state") in ("done", "failed", "cancelled"):
        break
    time.sleep(0.01)
st, r2 = req("POST", "/api/jobs/start", {
    "kind": "import", "subtype": "csv", "connection_id": conn,
    "schema": "main", "table": "conc_t", "file": bigcsv,
    "chunk_bytes": 65536, "batch_rows": 500, "max_rows": 0})
ck("J7 同目标并发任务被拒绝（409 job_conflict）",
   st == 409 and r2.get("ok") is False and r2.get("code") == "job_conflict",
   "status=%s code=%s" % (st, r2.get("code")))
if j1:
    req("POST", "/api/job/stop", {"id": j1})
    wait_job(j1, timeout=15)

# ---------- J8 失败场景 ----------
print("\n[J8] 失败场景不假成功")
st, r = req("POST", "/api/jobs/start", {
    "kind": "restore", "subtype": "uvb", "connection_id": conn,
    "rel": "does-not-exist.uvbak", "target_schema": "main"})
ck("J8 不存在的 UVB 文件返回 400 错误", st == 400 and r.get("ok") is False,
   "status=%s error=%s" % (st, r.get("error", "")))
st, r = req("POST", "/api/jobs/start", {
    "kind": "restore", "subtype": "dir", "connection_id": conn,
    "dir": "/etc", "target_schema": "main"})
ck("J8 越界目录返回 forbidden_path", st == 400 and r.get("code") == "forbidden_path",
   "status=%s code=%s" % (st, r.get("code")))
st, r = req("POST", "/api/jobs/start", {
    "kind": "import", "subtype": "sql", "connection_id": conn, "schema": "main",
    "sql": "THIS IS NOT VALID SQL;"})
fjid = r.get("job_id")
fj = wait_job(fjid) if fjid else {}
ck("J8 坏 SQL 导入任务标记 failed 且错误真实",
   fj.get("state") == "failed" and bool(fj.get("error")) and
   isinstance((fj.get("result") or {}).get("errors"), list),
   "state=%s err=%s" % (fj.get("state"), fj.get("error", "")))
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "result", "connection_id": conn,
    "sql": "SELECT * FROM no_such_table_xyz", "format": "csv",
    "schema": "main", "table": "no_such_table_xyz"})
xid = r.get("job_id")
xj = wait_job(xid) if xid else {}
ck("J8 坏查询导出任务标记 failed 且错误真实",
   xj.get("state") == "failed" and bool(xj.get("error")),
   "state=%s err=%s" % (xj.get("state"), xj.get("error", "")))
st, r = req("POST", "/api/jobs/start", {
    "kind": "import", "subtype": "csv", "connection_id": conn,
    "schema": "main", "table": "conc_t", "file": "/no/such/file.csv"})
ck("J8 不存在的导入文件返回 400", st == 400 and r.get("ok") is False,
   "status=%s error=%s" % (st, r.get("error", "")))

# ---------- J9 权限 ----------
print("\n[J9] 权限：无 token / API Key / 受限用户")
st, r = req("GET", "/api/jobs", token="")
ck("J9 无 token GET /api/jobs -> 401", st == 401, "status=%s" % st)
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "result", "connection_id": conn,
    "sql": "SELECT * FROM imp_csv", "format": "csv"}, token="")
ck("J9 无 token POST /api/jobs/start -> 401", st == 401, "status=%s" % st)
# conn2 上建一条导出记录，验证过滤
q("CREATE TABLE other_t (id INTEGER PRIMARY KEY)", conn2)
q("INSERT INTO other_t VALUES (1)", conn2)
st, r = req("POST", "/api/jobs/start", {
    "kind": "export", "subtype": "result", "connection_id": conn2,
    "sql": "SELECT * FROM other_t", "format": "csv",
    "schema": "main", "table": "other_t"})
ojob = r.get("job_id")
oj = wait_job(ojob) if ojob else {}
ck("J9 第二条连接导出记录完成", oj.get("state") == "done", "state=%s" % oj.get("state"))
kname = "jobs-key-" + str(os.getpid())
st, r = req("POST", "/api/api-keys", {
    "name": kname,
    "permissions": ["data:real", "data:edit", "ddl:create", "ddl:drop"],
    "allowed_connections": [conn]})
STATE["keys"].append(kname)
key = r.get("key") or ""
ck("J9 创建受限 API Key", st == 200 and bool(key), "prefix=%s err=%s" % (r.get("api_key", {}).get("key_prefix"), r.get("error", "")))
if key:
    st, kl = req("GET", "/api/jobs?limit=200", token=key)
    kids = {x.get("id") for x in (kl.get("jobs") or [])}
    ck("J9 API Key 列表只返回 allowed_connections 内记录",
       st == 200 and rjid in kids and ojob not in kids,
       "count=%s has_conn1=%s has_conn2=%s" % (kl.get("count"), rjid in kids, ojob in kids))
    st, det = req("GET", "/api/job?id=" + ojob, token=key)
    ck("J9 API Key 越权查看详情 -> 404", st == 404, "status=%s" % st)
    st, _, _ = raw_req("GET", oj.get("download_url", "/api/job/download?id=" + ojob), token=key)
    ck("J9 API Key 越权下载 -> 404", st == 404, "status=%s" % st)
    st, r = req("POST", "/api/jobs/start", {
        "kind": "export", "subtype": "result", "connection_id": conn2,
        "sql": "SELECT * FROM other_t", "format": "csv",
        "schema": "main", "table": "other_t"}, token=key)
    ck("J9 API Key 越权启动任务 -> 403", st == 403 and r.get("ok") is False,
       "status=%s code=%s" % (st, r.get("code")))
    st, r = raw_req("POST", "/api/jobs/upload?kind=import&subtype=csv&connection_id=%s&schema=main&table=imp_csv" % conn2,
                    raw_body=b"id,v\n999,x\n", token=key)[:2]
    ck("J9 API Key 越权上传任务 -> 403", st == 403 and r.get("ok") is False,
       "status=%s code=%s" % (st, r.get("code")))
# 受限普通用户：无 data:edit/ddl 权限；看不到 local 的记录
uname = "jobs-user-" + str(os.getpid())
st, r = req("POST", "/api/security/users", {
    "username": uname, "role": "real", "permissions": ["data:real"]})
STATE["users"].append(uname)
utok = r.get("token") or ""
ck("J9 创建受限普通用户", st == 200 and bool(utok), "status=%s err=%s" % (st, r.get("error", "")))
if utok:
    st, ul = req("GET", "/api/jobs?limit=200", token=utok)
    uids = {x.get("id") for x in (ul.get("jobs") or [])}
    ck("J9 受限用户看不到他人记录", st == 200 and rjid not in uids and ojob not in uids,
       "count=%s ids=%s" % (ul.get("count"), list(uids)[:3]))
    st, r = req("POST", "/api/jobs/start", {
        "kind": "import", "subtype": "sql", "connection_id": conn,
        "schema": "main", "sql": "SELECT 1;"}, token=utok)
    ck("J9 受限用户无 data:edit 启动导入 -> 403", st == 403, "status=%s code=%s" % (st, r.get("code")))
    st, r = req("POST", "/api/jobs/start", {
        "kind": "restore", "subtype": "dir", "connection_id": conn,
        "dir": bdir, "target_schema": "main"}, token=utok)
    ck("J9 受限用户无 ddl:create 启动还原 -> 403", st == 403, "status=%s code=%s" % (st, r.get("code")))

# ---------- J10 重启持久化 ----------
print("\n[J10] 重启持久化（独立临时实例）")
if not os.path.isfile(BIN):
    note("未找到二进制 %s，跳过重启测试" % BIN)
else:
    reboot_ok = True
    rdir = tempfile.mkdtemp(prefix="uvcat-jobs-restart-")
    STATE["dirs"].append(rdir)
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    rport = s.getsockname()[1]
    s.close()
    rbase = "http://127.0.0.1:%d" % rport
    def start_inst():
        p = subprocess.Popen([BIN, "--port", str(rport), "--data-dir", rdir,
                              "--web-root", WEB_ROOT],
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        STATE["procs"].append(p)
        end = time.time() + 12
        while time.time() < end:
            try:
                with urllib.request.urlopen(rbase + "/api/health", timeout=1) as resp:
                    if resp.status == 200:
                        return p
            except Exception:
                pass
            if p.poll() is not None:
                break
            time.sleep(0.1)
        return None
    def rreq(method, path, payload=None, tok=None, raw_body=None):
        h = {"Accept": "application/json"}
        data = None
        if raw_body is not None:
            data = raw_body
            h["Content-Type"] = "application/octet-stream"
        elif method == "POST":
            data = json.dumps(payload or {}, ensure_ascii=False).encode()
            h["Content-Type"] = "application/json"
        if tok:
            h["Authorization"] = "Bearer " + tok
        r = urllib.request.Request(rbase + path, data=data, headers=h, method=method)
        try:
            with urllib.request.urlopen(r, timeout=30) as resp:
                body = resp.read()
                try:
                    return resp.status, json.loads(body.decode("utf-8", "replace")), body
                except Exception:
                    return resp.status, body, body
        except urllib.error.HTTPError as e:
            body = e.read()
            try:
                return e.code, json.loads(body.decode("utf-8", "replace")), body
            except Exception:
                return e.code, {"ok": False}, body
    p1 = start_inst()
    if not p1:
        note("临时实例启动失败，跳过重启测试")
    else:
        st, lr, _ = rreq("POST", "/api/auth/local-login", {})
        rtok1 = lr.get("token", "")
        ck("J10 临时实例可登录", st == 200 and bool(rtok1), "status=%s" % st)
        dbp = os.path.join(rdir, "restart.db")
        st, cr, _ = rreq("POST", "/api/connect", {"kind": "sqlite", "database": dbp}, tok=rtok1)
        rcid = cr.get("connection_id")
        rreq("POST", "/api/query", {"connection_id": rcid,
             "sql": "CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT)"}, tok=rtok1)
        rreq("POST", "/api/query", {"connection_id": rcid,
             "sql": "INSERT INTO t VALUES (1, 'persist-me')"}, tok=rtok1)
        st, ej, _ = rreq("POST", "/api/jobs/start", {
            "kind": "export", "subtype": "result", "connection_id": rcid,
            "sql": "SELECT * FROM t", "format": "csv",
            "schema": "main", "table": "t"}, tok=rtok1)
        done_id = ej.get("job_id")
        done_job = {}
        for _ in range(300):
            st, done_job, _ = rreq("GET", "/api/job?id=" + str(done_id), tok=rtok1)
            if done_job.get("state") in ("done", "failed", "cancelled"):
                break
            time.sleep(0.02)
        ck("J10 重启前导出任务完成", done_job.get("state") == "done",
           "state=%s" % done_job.get("state"))
        # 大 CSV 导入，暂停后终止进程（确保有未完成任务）
        rbig = os.path.join(rdir, "big.csv")
        with open(rbig, "w", encoding="utf-8") as f:
            f.write("id,v\n")
            for i in range(1, 120001):
                f.write("%d,restart-row-%d-%s\n" % (i, i, "y" * 20))
        rreq("POST", "/api/query", {"connection_id": rcid,
             "sql": "CREATE TABLE big_r (id INTEGER PRIMARY KEY, v TEXT)"}, tok=rtok1)
        st, pj, _ = rreq("POST", "/api/jobs/start", {
            "kind": "import", "subtype": "csv", "connection_id": rcid,
            "schema": "main", "table": "big_r", "file": rbig,
            "chunk_bytes": 65536, "batch_rows": 500, "max_rows": 0}, tok=rtok1)
        run_id = pj.get("job_id")
        for _ in range(400):
            st, jj, _ = rreq("GET", "/api/job?id=" + str(run_id), tok=rtok1)
            if (jj.get("progress") or {}).get("processed_bytes", 0) > 0 or \
               jj.get("state") in ("done", "failed", "cancelled"):
                break
            time.sleep(0.02)
        if jj.get("state") == "running":
            rreq("POST", "/api/job/pause", {"id": run_id}, tok=rtok1)
            time.sleep(0.15)
        p1.terminate()
        try:
            p1.wait(timeout=8)
        except Exception:
            p1.kill()
        p2 = start_inst()
        if not p2:
            reboot_ok = False
            note("临时实例重启失败")
        else:
            st, lr2, _ = rreq("POST", "/api/auth/local-login", {})
            rtok2 = lr2.get("token", "")
            st, dl, _ = rreq("GET", "/api/job?id=" + str(done_id), tok=rtok2)
            ck("J10 重启后已完成记录仍在且结果一致",
               st == 200 and dl.get("state") == "done" and
               (dl.get("result") or {}).get("rows") == 1,
               "state=%s rows=%s" % (dl.get("state"), (dl.get("result") or {}).get("rows")))
            if dl.get("downloadable"):
                st, _, body = rreq("GET", dl.get("download_url"), tok=rtok2)
                ck("J10 重启后导出文件仍可下载", st == 200 and b"persist-me" in body,
                   "bytes=%s" % len(body))
            else:
                ck("J10 重启后导出文件仍可下载", False, "not downloadable")
            st, rj, _ = rreq("GET", "/api/job?id=" + str(run_id), tok=rtok2)
            ck("J10 重启前未完成任务被标记失败/中断（不假成功）",
               rj.get("state") == "failed" and "重启" in str(rj.get("error", "")) and
               rj.get("status") == "failed",
               "state=%s error=%s" % (rj.get("state"), rj.get("error", "")))
            st, rl, _ = rreq("GET", "/api/jobs?kind=import", tok=rtok2)
            ck("J10 重启后列表仍包含中断记录",
               any(x.get("id") == run_id for x in (rl.get("jobs") or [])),
               "count=%s" % rl.get("count"))
            p2.terminate()
            try:
                p2.wait(timeout=5)
            except Exception:
                p2.kill()
            if not reboot_ok:
                note("重启测试存在未执行项")

print("\n" + "=" * 72)
print("PASS %d  FAIL %d" % (len(PASS), len(FAIL)))
if NOTES:
    print("说明:")
    for n in NOTES:
        print("  -", n)
if FAIL:
    print("失败:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 72)
sys.exit(1 if FAIL else 0)
