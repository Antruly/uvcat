#!/usr/bin/env python3
"""备份后台任务验收：持久化 / 实时进度 / 暂停继续停止 / ZIP 压缩。

覆盖：
  J1 启动 UVB 备份立即返回 job_id；新 HTTP 连接 GET /api/backup/jobs 看到 running 与递增进度
  J2 pause 后状态 paused、进度停住；resume 后继续并最终 done，产物文件存在且可读
  J3 原生工具备份（mysqldump）：pause/继续真实生效；stop 后 cancelled、无孤儿进程、半成品清理
  J4 SQL 导出任务 + 压缩 ZIP：running/compressing 与百分比；zip 可解压且 sha256 一致；重名安全
  J5 压缩暂停/继续/停止生效；半成品 zip 清理；路径安全校验拒绝任意路径
  J6 落盘的 <data_dir>/backup_jobs/*.json 与 API 状态一致；未知/已结束任务的边界语义
"""
from verify_creds import cred as _vc
import atexit, glob, hashlib, json, os, re, shutil, subprocess, sys, time
import urllib.error, urllib.request, zipfile
from pathlib import Path

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL_ROOT_PW = _vc("UVDB_MYSQL_ROOT_PASS")
SCHEMA = "uvcat_bkjob_test"
ROWS_PER_TABLE = 100000
TABLES = ["bk_t1", "bk_t2", "bk_t3"]

PASS, FAIL, NOTES = [], [], []
CONN = None
DATA_DIR = None
CLEANUP_RELS = []
SYNTH_FILES = []


def req(method, path, payload=None, timeout=120):
    data = None
    if method == "POST":
        data = json.dumps(payload or {}, ensure_ascii=False).encode("utf-8")
    r = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8",
                 "Connection": "close"},
        method=method)
    try:
        with urllib.request.urlopen(r, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", "replace")
            try:
                return resp.status, json.loads(raw)
            except json.JSONDecodeError:
                return resp.status, {"ok": False, "error": raw[:300]}
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return e.code, json.loads(raw)
        except json.JSONDecodeError:
            return e.code, {"ok": False, "error": raw[:300]}
    except (urllib.error.URLError, OSError) as e:
        return 0, {"ok": False, "error": str(e)}


def q(sql):
    st, r = req("POST", "/api/query", {"connection_id": CONN, "sql": sql})
    return st, r


def ck(name, cond, detail=""):
    cond = bool(cond)
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))
    return cond


def note(msg):
    NOTES.append(msg)
    print(f"  [INFO] {msg}")


def job_get(jid):
    return req("GET", "/api/backup/job?id=" + urllib.request.quote(jid))[1]


def jobs_get():
    return req("GET", "/api/backup/jobs")[1]


def wait_state(jid, states, timeout=90, interval=0.03):
    end = time.time() + timeout
    j = {}
    while time.time() < end:
        j = job_get(jid)
        if j.get("state") in states:
            return j
        time.sleep(interval)
    return j


def prog(j):
    p = (j or {}).get("progress") or {}
    return (
        p.get("percent", -1), p.get("processed_bytes", 0),
        p.get("tables_done", 0), p.get("rows_done", 0),
    )


def cleanup():
    if CONN:
        try:
            q(f"DROP DATABASE IF EXISTS `{SCHEMA}`")
        except Exception:
            pass
    for rel in CLEANUP_RELS:
        try:
            req("POST", "/api/backup/delete", {"rel": rel})
        except Exception:
            pass
    for p in SYNTH_FILES:
        try:
            if os.path.exists(p):
                os.remove(p)
        except OSError:
            pass


atexit.register(cleanup)


print("=" * 70)
print("uvcat 备份后台任务验收（持久化 / 进度 / 暂停继续停止 / ZIP）")
print("=" * 70)

# ---------- 准备：连接 MySQL 并建临时库/大表 ----------
st, r = req("POST", "/api/connect", {
    "kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "root",
    "password": MYSQL_ROOT_PW, "database": "mysql"})
CONN = r.get("connection_id")
if not ck("J0 连接 local-mysql", st == 200 and r.get("ok") is True and bool(CONN),
          str(r.get("error", ""))[:160]):
    print("\n" + "=" * 66)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)

print("\n[J0] 准备临时库与大表")
q(f"DROP DATABASE IF EXISTS `{SCHEMA}`")
st, r = q(f"CREATE DATABASE `{SCHEMA}` CHARACTER SET utf8mb4")
ck("J0 创建临时库", r.get("ok") is True, str(r.get("error", ""))[:160])
digits = " UNION ALL ".join(f"SELECT {i} n" for i in range(10))
d5 = ",".join(f"(SELECT {i} n UNION ALL SELECT {(i+1)%10} UNION ALL SELECT {(i+2)%10} "
              f"UNION ALL SELECT {(i+3)%10} UNION ALL SELECT {(i+4)%10} UNION ALL "
              f"SELECT {(i+5)%10} UNION ALL SELECT {(i+6)%10} UNION ALL SELECT {(i+7)%10} "
              f"UNION ALL SELECT {(i+8)%10} UNION ALL SELECT {(i+9)%10})" for i in range(5))
# 用 10 个 0..9 派生表交叉连接生成 100000 行（避免依赖 MySQL 8 CTE）
cross = digits
for k in range(4):
    cross = cross  # placeholder to keep expression simple
sub = ",".join(
    "(" + " UNION ALL ".join(f"SELECT {i} n" for i in range(10)) + ")" + f" d{k}"
    for k in range(5))
q(f"CREATE TABLE `{SCHEMA}`.`{TABLES[0]}` (id INT PRIMARY KEY, payload VARCHAR(160))")
insert_src = (
    f"INSERT INTO `{SCHEMA}`.`{TABLES[0]}` "
    f"SELECT d0.n + d1.n*10 + d2.n*100 + d3.n*1000 + d4.n*10000, "
    f"CONCAT('payload-', d0.n + d1.n*10 + d2.n*100 + d3.n*1000 + d4.n*10000, '-', REPEAT('x', 80)) "
    f"FROM {sub}")
st, r = q(insert_src)
ck(f"J0 写入 {TABLES[0]} {ROWS_PER_TABLE} 行", r.get("ok") is True,
   f"affected={r.get('affected_rows')} {r.get('error', '')}".strip())
for i, t in enumerate(TABLES[1:], start=1):
    q(f"CREATE TABLE `{SCHEMA}`.`{t}` LIKE `{SCHEMA}`.`{TABLES[0]}`")
    st, r = q(f"INSERT INTO `{SCHEMA}`.`{t}` "
              f"SELECT id + {i * ROWS_PER_TABLE}, payload FROM `{SCHEMA}`.`{TABLES[0]}`")
    ck(f"J0 写入 {t} {ROWS_PER_TABLE} 行", r.get("ok") is True,
       f"affected={r.get('affected_rows')} {r.get('error', '')}".strip())

# ---------- J1/J2: UVB 备份任务：立即返回 + 进度 + 暂停/继续 ----------
print("\n[J1] UVB 备份任务：立即返回 job_id、刷新可见、进度递增、暂停/继续")
t0 = time.time()
st, r = req("POST", "/api/backup/job/start", {
    "connection_id": CONN, "connection_name": "root", "schema": SCHEMA,
    "kind": "uvb", "scope": "full"})
elapsed_start = time.time() - t0
jid = r.get("job_id")
ck("J1 启动立即返回", st == 200 and r.get("ok") is True and bool(jid) and elapsed_start < 5.0,
   f"job_id={jid} took={elapsed_start:.3f}s err={r.get('error', '')}")
ck("J1 立即返回 running 状态", (r.get("job") or {}).get("state") in ("running", "paused"),
   str((r.get("job") or {}).get("state")))
ck("J1 立即返回带 progress 结构", isinstance((r.get("job") or {}).get("progress"), dict) and
   all(k in r["job"]["progress"] for k in
       ("percent", "phase", "processed_bytes", "total_bytes", "tables_done",
        "tables_total", "rows_done", "rows_total", "message")),
   str((r.get("job") or {}).get("progress"))[:160])

# 新 HTTP 连接（urllib 每次新建 + Connection: close，模拟刷新）查看 running 与递增进度
samples = []
seen_job = None
for i in range(40):
    lst = jobs_get()
    arr = lst.get("jobs") or []
    hit = next((x for x in arr if x.get("id") == jid), None)
    if hit:
        seen_job = hit
        p = hit.get("progress") or {}
        if p.get("phase") != "preparing" and (p.get("processed_bytes", 0) > 0 or p.get("percent", -1) >= 0):
            samples.append((p.get("percent", -1), p.get("processed_bytes", 0),
                            p.get("tables_done", 0), p.get("rows_done", 0)))
        if len(samples) >= 3:
            break
    if hit and hit.get("state") in ("done", "failed", "cancelled"):
        break
    time.sleep(0.03)
ck("J1 新连接 GET jobs 看到任务", seen_job is not None,
   "state=" + str((seen_job or {}).get("state")))
ck("J1 running 记录字段完整", bool(seen_job) and
   seen_job.get("kind") == "uvb" and seen_job.get("schema") == SCHEMA and
   seen_job.get("connection_id") == CONN and seen_job.get("state") == "running" and
   seen_job.get("started_at_ms", 0) > 0,
   f"conn={seen_job.get('connection') if seen_job else ''} schema={seen_job.get('schema') if seen_job else ''}")
if seen_job:
    p = seen_job.get("progress") or {}
    ck("J1 进度包含总表数/总行数", p.get("tables_total") == len(TABLES) and
       p.get("rows_total") == len(TABLES) * ROWS_PER_TABLE,
       f"tables_total={p.get('tables_total')} rows_total={p.get('rows_total')}")
inc = (len(samples) >= 2 and any(
    samples[i + 1][1] > samples[i][1] or samples[i + 1][0] > samples[i][0] or
    samples[i + 1][3] > samples[i][3]
    for i in range(len(samples) - 1)))
ck("J1 进度递增（percent/processed_bytes/rows_done）", inc,
   f"samples={samples[:4]}")
# 单任务详情也可用
dd = job_get(jid)
ck("J1 GET /api/backup/job?id 返回详情", dd.get("ok") is True and dd.get("job_id") == jid and
   isinstance(dd.get("logs"), list), f"state={dd.get('state')}")

# 若还没完成，测试暂停/继续；如果已经完成则换用一行任务？大表正常情况下仍在运行
st_j1 = (job_get(jid) or {}).get("state")
if st_j1 in ("running", "paused"):
    st, pr = req("POST", "/api/backup/job/pause", {"id": jid})
    ck("J2 暂停返回 paused", st == 200 and pr.get("ok") is True and pr.get("state") == "paused",
       f"state={pr.get('state')} err={pr.get('error', '')}")
    time.sleep(0.15)
    j1 = job_get(jid)
    time.sleep(0.5)
    j2 = job_get(jid)
    ck("J2 暂停期间状态保持 paused", j1.get("state") == "paused" and j2.get("state") == "paused",
       f"{j1.get('state')} -> {j2.get('state')}")
    ck("J2 暂停期间进度停住", prog(j1) == prog(j2) and job_get(jid).get("state") == "paused",
       f"{prog(j1)} -> {prog(j2)}")
    # 新连接仍能看到 paused
    lst = jobs_get()
    hit = next((x for x in (lst.get("jobs") or []) if x.get("id") == jid), {})
    ck("J2 新连接 GET jobs 看到 paused", hit.get("state") == "paused")
    st, rr = req("POST", "/api/backup/job/resume", {"job_id": jid})
    ck("J2 继续返回 running", st == 200 and rr.get("ok") is True and rr.get("state") == "running",
       f"state={rr.get('state')}")
else:
    note(f"UVB 任务在暂停前已结束(state={st_j1})，跳过暂停/继续断言")

jd = wait_state(jid, ("done", "failed", "cancelled"), timeout=120, interval=0.05)
ck("J2 UVB 最终 done", jd.get("state") == "done",
   f"state={jd.get('state')} err={jd.get('error', '')}")
ck("J2 UVB 完成 percent=100", (jd.get("progress") or {}).get("percent") == 100)
uvb_items = ((jd.get("result") or {}).get("items") or [])
uvb_path = uvb_items[0].get("path") if uvb_items else ""
uvb_rel = uvb_items[0].get("rel") if uvb_items else ""
ck("J2 UVB 产物文件存在", bool(uvb_path) and os.path.isfile(uvb_path),
   f"path={uvb_path}")
if uvb_rel:
    CLEANUP_RELS.append(uvb_rel)
if uvb_path:
    DATA_DIR = str(Path(uvb_path).parent.parent)
if uvb_path:
    st, rd = req("POST", "/api/backup/uvb/read", {"path": uvb_path})
    names = {o.get("name") for o in (rd.get("objects") or []) if o.get("type") == "Table"}
    ck("J2 UVB 产物可读且包含三张表", rd.get("ok") is True and set(TABLES) <= names,
       f"ok={rd.get('ok')} names={sorted(names & set(TABLES))}")
# 已结束任务 pause/stop 语义
st, pr = req("POST", "/api/backup/job/pause", {"id": jid})
ck("J2 已结束任务 pause 返回 already_finished",
   st == 200 and pr.get("ok") is True and pr.get("already_finished") is True,
   str(pr.get("state")))
st, nr = req("GET", "/api/backup/job?id=no-such-job-id")
ck("J2 未知 job 返回 404", st == 404, f"status={st}")
st, nr = req("POST", "/api/backup/job/stop", {"id": "no-such-job-id"})
ck("J2 未知 job stop 返回 404", st == 404, f"status={st}")

# ---------- J3: 原生 mysqldump：暂停/继续/停止 + 清理 + 无孤儿进程 ----------
print("\n[J3] 原生 mysqldump：暂停/继续/停止、进程组、半成品清理")
st, r = req("POST", "/api/backup/job/start", {
    "connection_id": CONN, "connection_name": "root", "schema": SCHEMA,
    "kind": "native", "scope": "full",
    "extra_opts": "--where=id<3000&&sleep(0.001)=0"})
njid = r.get("job_id")
npath = (r.get("job") or {}).get("output_path") or ""
ck("J3 启动原生备份 job", st == 200 and r.get("ok") is True and bool(njid),
   f"job_id={njid} path={Path(npath).name if npath else ''} err={r.get('error', '')}")
# 等原生工具真正开始写数据
started = False
for i in range(200):
    jn = job_get(njid)
    p = jn.get("progress") or {}
    if jn.get("state") in ("done", "failed", "cancelled"):
        break
    if p.get("processed_bytes", 0) > 0:
        started = True
        break
    time.sleep(0.01)
ck("J3 原生工具开始输出（实时字节数）", started,
   f"state={jn.get('state')} bytes={(jn.get('progress') or {}).get('processed_bytes')}")
if started:
    st, pr = req("POST", "/api/backup/job/pause", {"id": njid})
    ck("J3 原生任务暂停返回 paused", pr.get("ok") is True and pr.get("state") == "paused",
       f"state={pr.get('state')}")
    time.sleep(0.25)
    jn1 = job_get(njid)
    time.sleep(0.5)
    jn2 = job_get(njid)
    ck("J3 原生暂停进度停住", jn1.get("state") == "paused" and
       prog(jn1) == prog(jn2) and
       (jn1.get("progress") or {}).get("processed_bytes", 0) > 0,
       f"{prog(jn1)} -> {prog(jn2)}")
    # 检查 mysqldump 进程处于停止态（T）
    ps = subprocess.run(["ps", "-eo", "pid,stat,args"], capture_output=True, text=True)
    stopped = [ln for ln in ps.stdout.splitlines()
               if "mysqldump" in ln and SCHEMA in ln and (" T" in ln or " t" in ln)]
    ck("J3 暂停真正停止 mysqldump 进程（STAT=T）", len(stopped) >= 1,
       str(stopped[:1])[:160])
    st, rr = req("POST", "/api/backup/job/resume", {"id": njid})
    ck("J3 原生继续返回 running", rr.get("ok") is True and rr.get("state") == "running",
       f"state={rr.get('state')}")
    # 等进度重新增长
    prev = (jn2.get("progress") or {}).get("processed_bytes", 0)
    grew = False
    for i in range(100):
        jt = job_get(njid)
        if jt.get("state") in ("done", "failed", "cancelled"):
            break
        if (jt.get("progress") or {}).get("processed_bytes", 0) > prev:
            grew = True
            break
        time.sleep(0.01)
    ck("J3 继续后原生进度继续增长", grew, f"prev={prev}")
    # 停止运行中的原生任务
    st, sr = req("POST", "/api/backup/job/stop", {"id": njid})
    ck("J3 停止请求成功受理", st == 200 and sr.get("ok") is True,
       f"state={sr.get('state')} cancel={sr.get('cancel_requested')}")
    jc = wait_state(njid, ("cancelled", "failed", "done"), timeout=15, interval=0.05)
    ck("J3 停止后状态 cancelled", jc.get("state") == "cancelled",
       f"state={jc.get('state')} err={jc.get('error', '')}")
    ck("J3 取消后清理半成品输出文件", bool(npath) and not os.path.exists(npath),
       f"exists={os.path.exists(npath) if npath else None}")
    time.sleep(0.2)
    ps = subprocess.run(["ps", "-eo", "pid,stat,args"], capture_output=True, text=True)
    orphans = [ln for ln in ps.stdout.splitlines()
               if "mysqldump" in ln and SCHEMA in ln]
    ck("J3 无孤儿 mysqldump 进程", len(orphans) == 0, str(orphans[:2])[:200])
else:
    ck("J3 原生任务可暂停（环境限制：未观察到运行中任务）", False,
       f"state={jn.get('state')} err={jn.get('error', '')}")

# ---------- J4: SQL 导出任务 + 压缩 ZIP 正确性/重名安全 ----------
print("\n[J4] SQL 导出任务 + 压缩 ZIP（sha256 / 可解压 / 重名安全）")
st, r = req("POST", "/api/backup/job/start", {
    "connection_id": CONN, "connection_name": "root", "schema": SCHEMA,
    "kind": "sql", "scope": "full"})
sjid = r.get("job_id")
ck("J4 启动 SQL 导出任务", st == 200 and r.get("ok") is True and bool(sjid),
   f"job_id={sjid} err={r.get('error', '')}")
js = wait_state(sjid, ("done", "failed", "cancelled"), timeout=120, interval=0.05)
ck("J4 SQL 导出完成", js.get("state") == "done",
   f"state={js.get('state')} err={js.get('error', '')} tables={js.get('progress', {}).get('tables_done')}")
sql_items = ((js.get("result") or {}).get("items") or [])
sql_path = sql_items[0].get("path") if sql_items else ""
sql_rel = sql_items[0].get("rel") if sql_items else ""
ck("J4 SQL 产物存在", bool(sql_path) and os.path.isfile(sql_path) and
   os.path.getsize(sql_path) > 0, f"path={sql_path}")
if sql_rel:
    CLEANUP_RELS.append(sql_rel)
if sql_path:
    src_sha = hashlib.sha256(open(sql_path, "rb").read()).hexdigest()
    st, zr = req("POST", "/api/backup/compress", {"rel": sql_rel,
        "connection_id": CONN, "connection_name": "root", "schema": SCHEMA})
    zjid = zr.get("job_id")
    ck("J4 压缩任务立即返回 job_id", st == 200 and zr.get("ok") is True and bool(zjid) and
       (zr.get("job") or {}).get("kind") == "compress",
       f"job_id={zjid} err={zr.get('error', '')}")
    zsaw = None
    for i in range(300):
        zj = job_get(zjid)
        p = zj.get("progress") or {}
        if zj.get("state") == "running" and p.get("phase") == "compressing" and \
           isinstance(p.get("percent"), int) and p.get("percent", -1) >= 0 and \
           p.get("total_bytes") == os.path.getsize(sql_path):
            zsaw = zj
            break
        if zj.get("state") in ("done", "failed", "cancelled"):
            zsaw = zj
            break
        time.sleep(0.005)
    ck("J4 压缩中状态 running/compressing + 百分比",
       bool(zsaw) and (zsaw.get("state") in ("running", "done")),
       f"state={(zsaw or {}).get('state')} progress={(zsaw or {}).get('progress')}")
    zd = wait_state(zjid, ("done", "failed", "cancelled"), timeout=120, interval=0.02)
    ck("J4 压缩任务 done", zd.get("state") == "done",
       f"state={zd.get('state')} err={zd.get('error', '')}")
    zres = zd.get("result") or {}
    zip_path = zres.get("zip_path") or ""
    zip_rel = zres.get("zip_rel") or ""
    ck("J4 zip 文件存在", bool(zip_path) and os.path.isfile(zip_path),
       f"path={zip_path}")
    if zip_rel:
        CLEANUP_RELS.append(zip_rel)
    if zip_path and os.path.isfile(zip_path):
        try:
            with zipfile.ZipFile(zip_path) as zf:
                bad = zf.testzip()
                names = zf.namelist()
                data = zf.read(names[0]) if names else b""
            sha_ok = hashlib.sha256(data).hexdigest() == src_sha
            ck("J4 zip 可解压且内容 sha256 一致",
               bad is None and len(names) == 1 and names[0] == os.path.basename(sql_path) and sha_ok,
               f"names={names} bad={bad} sha_ok={sha_ok} bytes={len(data)}")
        except Exception as e:
            ck("J4 zip 可解压且内容 sha256 一致", False, str(e))
        # 最近备份列表可见
        st, lst = req("GET", "/api/backup/list")
        listed = {it.get("rel") for it in (lst.get("items") or [])}
        ck("J4 zip 出现在最近备份列表", bool(zip_rel) and zip_rel.endswith(".zip") and
           zip_rel in listed, f"rel={zip_rel}")
        # 重名处理安全：再次压缩同一源文件，必须生成新文件名且不覆盖
        st, zr2 = req("POST", "/api/backup/compress", {"rel": sql_rel})
        z2 = zr2.get("job_id")
        zd2 = wait_state(z2, ("done", "failed", "cancelled"), timeout=120, interval=0.02)
        z2res = zd2.get("result") or {}
        zip2 = z2res.get("zip_path") or ""
        if z2res.get("zip_rel"):
            CLEANUP_RELS.append(z2res.get("zip_rel"))
        ck("J4 重名压缩生成新文件且不覆盖",
           zd2.get("state") == "done" and zip2 and zip2 != zip_path and
           os.path.isfile(zip2) and os.path.isfile(zip_path),
           f"zip1={Path(zip_path).name} zip2={Path(zip2).name if zip2 else ''}")
        if zip2 and os.path.isfile(zip2):
            with zipfile.ZipFile(zip2) as zf2:
                d2 = zf2.read(zf2.namelist()[0])
                with zipfile.ZipFile(zip_path) as zf1:
                    d1 = zf1.read(zf1.namelist()[0])
            with zipfile.ZipFile(zip2) as zf2:
                bad2 = zf2.testzip()
            ck("J4 重名两份 zip 内容仍正确且一致",
               bad2 is None and hashlib.sha256(d2).hexdigest() == src_sha and
               hashlib.sha256(d1).hexdigest() == src_sha)
else:
    note("缺少 SQL 产物路径，跳过压缩断言")

# ---------- J5: 压缩暂停/继续/停止 + 路径安全 ----------
print("\n[J5] 压缩暂停/继续/停止、半成品清理、路径安全")
# 安全校验：拒绝任意路径
st, bad = req("POST", "/api/backup/compress", {"path": "/etc/passwd"})
ck("J5 拒绝压缩 /etc/passwd", st == 400 and bad.get("ok") is False and
   bad.get("code") == "forbidden_path", f"status={st} code={bad.get('code')}")
if DATA_DIR:
    # 构造一个足够大的备份目录内文件，保证可以观察到 running 进度
    syn_name = "bkjob_synth_pause_test.bin"
    syn_path = os.path.join(DATA_DIR, "backups", syn_name)
    try:
        chunk = os.urandom(1024 * 1024)
        with open(syn_path, "wb") as f:
            for _ in range(48):
                f.write(chunk)
        SYNTH_FILES.append(syn_path)
        CLEANUP_RELS.append(syn_name)
        st, bad2 = req("POST", "/api/backup/compress",
                       {"path": os.path.join(DATA_DIR, "connections.json")})
        ck("J5 拒绝压缩数据目录敏感文件",
           st == 400 and bad2.get("ok") is False, f"status={st}")
        st, zr = req("POST", "/api/backup/compress", {"rel": syn_name})
        pz = zr.get("job_id")
        ck("J5 启动合成大文件压缩", st == 200 and zr.get("ok") is True and bool(pz))
        saw_run = False
        for i in range(400):
            zp = job_get(pz)
            if zp.get("state") == "running" and \
               (zp.get("progress") or {}).get("processed_bytes", 0) > 0:
                saw_run = True
                break
            if zp.get("state") in ("done", "failed", "cancelled"):
                break
            time.sleep(0.005)
        st, pr = req("POST", "/api/backup/job/pause", {"id": pz})
        ck("J5 压缩暂停生效", pr.get("ok") is True and pr.get("state") == "paused",
           f"state={pr.get('state')} saw_run={saw_run}")
        time.sleep(0.2)
        a = job_get(pz)
        time.sleep(0.5)
        b = job_get(pz)
        ck("J5 压缩暂停期间进度停住", a.get("state") == "paused" and
           prog(a) == prog(b) and (a.get("progress") or {}).get("percent", -1) >= 0,
           f"{prog(a)} -> {prog(b)}")
        st, rr = req("POST", "/api/backup/job/resume", {"id": pz})
        ck("J5 压缩继续", rr.get("ok") is True and rr.get("state") == "running")
        # 继续后再停止（若已完成则换一个文件重试停止）
        st, sr = req("POST", "/api/backup/job/stop", {"id": pz})
        zc = wait_state(pz, ("cancelled", "failed", "done"), timeout=15, interval=0.02)
        # 若在 stop 前已压完，则对同一大文件再开一个任务，等运行中再停止
        if zc.get("state") == "done":
            st, zr3 = req("POST", "/api/backup/compress", {"rel": syn_name})
            pz3 = zr3.get("job_id")
            stop_out = (zr3.get("job") or {}).get("output_path") or ""
            for i in range(400):
                zp3 = job_get(pz3)
                if zp3.get("state") == "running" and \
                   (zp3.get("progress") or {}).get("processed_bytes", 0) > 0:
                    break
                if zp3.get("state") in ("done", "failed", "cancelled"):
                    break
                time.sleep(0.005)
            st, sr = req("POST", "/api/backup/job/stop", {"id": pz3})
            zc = wait_state(pz3, ("cancelled", "failed", "done"), timeout=15, interval=0.02)
            zpath = stop_out
            zjid_stop = pz3
        else:
            zpath = (zr.get("job") or {}).get("output_path") or ""
            zjid_stop = pz
        ck("J5 压缩停止后 cancelled", zc.get("state") == "cancelled",
           f"state={zc.get('state')} err={zc.get('error', '')}")
        if zc.get("state") == "cancelled":
            ck("J5 压缩取消后清理半成品 zip",
               bool(zpath) and not os.path.exists(zpath),
               f"path={zpath} exists={os.path.exists(zpath) if zpath else None}")
        # 清理可能已完成的其他任务输出
        for jid_x in set([pz, zjid_stop]):
            jx = job_get(jid_x)
            rj = jx.get("result") or {}
            if rj.get("zip_rel"):
                CLEANUP_RELS.append(rj["zip_rel"])
    except OSError as e:
        note(f"无法创建合成测试文件（{e}），跳过压缩暂停/停止实测")
else:
    note("无法从产物路径推导 data_dir，跳过磁盘落盘与合成大文件压缩实测")

# ---------- J6: 落盘 JSON 与 API 一致 ----------
print("\n[J6] <data_dir>/backup_jobs/*.json 与 API 一致")
if DATA_DIR:
    jdir = os.path.join(DATA_DIR, "backup_jobs")
    files = sorted(glob.glob(os.path.join(jdir, "*.json")))
    ck("J6 backup_jobs 目录存在且不超过 50 条", os.path.isdir(jdir) and 0 < len(files) <= 50,
       f"files={len(files)}")
    checked = 0
    for jid_x in [jid, njid, sjid]:
        if not jid_x:
            continue
        api_j = job_get(jid_x)
        fn = os.path.join(jdir, jid_x + ".json")
        if not os.path.isfile(fn):
            ck(f"J6 {jid_x} 落盘文件存在", False, fn)
            continue
        disk = json.load(open(fn, encoding="utf-8"))
        same = (disk.get("id") == api_j.get("job_id") and
                disk.get("state") == api_j.get("state") and
                (disk.get("progress") or {}).get("percent") ==
                (api_j.get("progress") or {}).get("percent") and
                (disk.get("progress") or {}).get("processed_bytes") ==
                (api_j.get("progress") or {}).get("processed_bytes"))
        ck(f"J6 {jid_x} 落盘 JSON 与 API 一致", same,
           f"disk={disk.get('state')}/{disk.get('progress', {}).get('percent')} "
           f"api={api_j.get('state')}/{api_j.get('progress', {}).get('percent')}")
        checked += 1
    ck("J6 至少校验 2 个任务落盘", checked >= 2, f"checked={checked}")
    # 刷新：新连接 GET /api/backup/jobs 仍包含已完成/已取消记录
    lst = jobs_get()
    ids = {x.get("id") for x in (lst.get("jobs") or [])}
    ck("J6 新连接 GET jobs 仍包含历史任务", jid in ids and sjid in ids,
       f"contains_uvb={jid in ids} contains_sql={sjid in ids}")
else:
    note("未验证：无法访问服务端 data_dir，跳过落盘 JSON 一致性检查")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if NOTES:
    print("说明:")
    for n in NOTES:
        print("  -", n)
if FAIL:
    print("失败:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
