#!/usr/bin/env python3
"""传输后台任务验收：async / 进度 / 取消 / 断点续传

覆盖：
  J1 异步传输（带模板）：立即返回 job_id，进度单调推进，完成后 state=done、percent=100、结果/COUNT 校验通过
  J2 异步传输（不带模板、指定 job_id）：后台构建模板并完成
  J3 取消：进度到达阈值后取消 → state=cancelled、部分行已落目标、checkpoint 保留
  J4 断点续传：resume 同一 job_id → 从 checkpoint 继续，最终全部行写入且无重复
  J5 校验：未知 job 404、重复 job_id 冲突、已完成任务不可续传、jobs 列表
"""
from verify_creds import cred as _vc
import json
import os
import sys
import time
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL_ROOT_PW = _vc("UVDB_MYSQL_ROOT_PASS")
PG_PW = _vc("UVCAT_PG_PASSWORD")
SRC_DB = "uvxf_job_src"
PG_SCHEMA = "uvxf_job_dst"
ROWS = 120000
PASS, FAIL = [], []


def post(path, payload=None, timeout=300):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload or {}, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            return r.status, raw, json.loads(raw)
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            body = json.loads(raw)
        except Exception:
            body = {"ok": False, "error": raw[:300]}
        return e.code, raw, body


def get(path, timeout=60):
    try:
        with urllib.request.urlopen(API + path, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            return r.status, raw, json.loads(raw)
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            body = json.loads(raw)
        except Exception:
            body = {"ok": False, "error": raw[:300]}
        return e.code, raw, body


def ck(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def connect(spec):
    st, raw, r = post("/api/connect", spec)
    return r["connection_id"] if r.get("ok") else None


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def rows(cid, sql):
    r = q(cid, sql)
    if not r.get("ok"):
        return []
    return [[None if v == "\\N" else v for v in row] for row in r.get("rows") or []]


def status_of(job_id):
    return get(f"/api/transfer/status?id={job_id}")[2]


def wait_state(job_id, states, timeout=120, interval=0.02):
    end = time.time() + timeout
    last = {}
    while time.time() < end:
        last = status_of(job_id)
        if last.get("state") in states:
            return last
        time.sleep(interval)
    return last


print("=" * 70)
print("传输后台任务验收（async / 进度 / 取消 / 断点续传）")
print("=" * 70)

mc = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root", "password": MYSQL_ROOT_PW, "database": "mysql"})
pgc = connect({"kind": "postgres", "host": "127.0.0.1", "port": 5432,
               "user": "dev", "password": PG_PW, "database": "uvcat_pg"})
if not ck("P0 连接 MySQL / PG", bool(mc and pgc)):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)

# 清理并准备源表 120,000 行
q(mc, f"DROP DATABASE IF EXISTS `{SRC_DB}`")
q(mc, f"CREATE DATABASE `{SRC_DB}` CHARACTER SET utf8mb4")
q(mc, f"""CREATE TABLE `{SRC_DB}`.jt (
  id INT PRIMARY KEY, payload VARCHAR(128) NOT NULL) ENGINE=InnoDB
  DEFAULT CHARSET=utf8mb4""")
csv_path = "/tmp/uvxf_job_src.csv"
with open(csv_path, "w", encoding="utf-8") as f:
    f.write("id,payload\n")
    for i in range(1, ROWS + 1):
        f.write(f"{i},payload-{i}-" + ("x" * (i % 40)) + "\n")
imp = post("/api/import/csv", {
    "connection_id": mc, "schema": SRC_DB, "table": "jt",
    "file": csv_path, "batch_rows": 1000, "max_rows": 0})[2]
os.unlink(csv_path)
ck("P1 准备源表 120,000 行", imp.get("ok") is True and imp.get("rows") == ROWS,
   f"rows={imp.get('rows')}")

q(pgc, f'DROP SCHEMA IF EXISTS "{PG_SCHEMA}" CASCADE')
q(pgc, f'CREATE SCHEMA "{PG_SCHEMA}"')

src_cid = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                   "user": "root", "password": MYSQL_ROOT_PW,
                   "database": SRC_DB})
dst_cid = connect({"kind": "postgres", "host": "127.0.0.1", "port": 5432,
                   "user": "dev", "password": PG_PW, "database": "uvcat_pg"})

print("\n[J1] 异步传输（带模板）+ 进度查询")
st, raw, tp = post("/api/transfer/template", {
    "src_connection_id": src_cid, "dst_connection_id": dst_cid,
    "src_schema": SRC_DB, "dst_schema": PG_SCHEMA,
    "tables": ["jt"], "table_map": {"jt": "jt_async"}})
tmpl = tp.get("template")
st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": src_cid, "dst_connection_id": dst_cid,
    "template": tmpl, "apply": True, "async": True, "batch_rows": 200})
job1 = r.get("job_id")
ck("J1.1 async 立即返回 accepted + job_id",
   st == 200 and r.get("ok") is True and r.get("accepted") is True and
   bool(job1) and r.get("state") == "running", str(r)[:160])
# 连续读取进度，断言单调与字段
prev_rw = -1
samples = []
t0 = time.time()
done1 = {}
while time.time() - t0 < 120:
    s = status_of(job1)
    samples.append(s)
    rw = s.get("rows_written", 0)
    if rw < prev_rw:
        break
    prev_rw = rw
    if s.get("state") in ("done", "failed", "cancelled"):
        done1 = s
        break
    time.sleep(0.02)
monotonic = all(samples[i].get("rows_written", 0) >= samples[i - 1].get("rows_written", 0)
                for i in range(1, len(samples)))
res1 = done1.get("result") or {}
cnt1 = rows(dst_cid, f'SELECT COUNT(*) FROM "{PG_SCHEMA}"."jt_async"')
ck("J1.2 进度单调、完成后 state=done / percent=100 / 行数一致",
   monotonic and done1.get("state") == "done" and
   done1.get("rows_written") == ROWS and
   abs(float(done1.get("percent", 0)) - 100.0) < 1e-6 and
   res1.get("ok") is True and res1.get("rows_written") == ROWS and
   cnt1 == [[str(ROWS)]] and
   (res1.get("tables") or [{}])[0].get("verified") is True,
   f"state={done1.get('state')} rw={done1.get('rows_written')} "
   f"pct={done1.get('percent')} cnt={cnt1} samples={len(samples)}")

print("\n[J2] 异步传输（不带模板、指定 job_id，后台构建模板）")
jbg = f"job_bg_{int(time.time() * 1000) % 1000000}"
st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": src_cid, "dst_connection_id": dst_cid,
    "src_schema": SRC_DB, "dst_schema": PG_SCHEMA,
    "tables": ["jt"], "table_map": {"jt": "jt_bg"},
    "max_rows": 5000, "batch_rows": 500,
    "async": True, "job_id": jbg})
st2, raw2, r2 = post("/api/transfer/apply", {
    "src_connection_id": src_cid, "dst_connection_id": dst_cid,
    "template": tmpl, "apply": True, "async": True, "job_id": jbg})
ck("J2.1 指定 job_id 生效，重复 job_id 被拒绝（400）",
   r.get("ok") is True and r.get("job_id") == jbg and
   st2 == 400 and r2.get("code") == "job_conflict", f"st2={st2} {str(r2)[:120]}")
done2 = wait_state(jbg, ("done", "failed", "cancelled"), timeout=120)
cnt2 = rows(dst_cid, f'SELECT COUNT(*) FROM "{PG_SCHEMA}"."jt_bg"')
ck("J2.2 后台构建模板并完成 5000 行",
   done2.get("state") == "done" and done2.get("rows_written") == 5000 and
   cnt2 == [["5000"]], f"state={done2.get('state')} cnt={cnt2} "
   f"err={done2.get('error')}")

print("\n[J3] 取消后台传输（保留检查点）")
st, raw, tp3 = post("/api/transfer/template", {
    "src_connection_id": src_cid, "dst_connection_id": dst_cid,
    "src_schema": SRC_DB, "dst_schema": PG_SCHEMA,
    "tables": ["jt"], "table_map": {"jt": "jt_resume"}})
st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": src_cid, "dst_connection_id": dst_cid,
    "template": tp3.get("template"), "apply": True, "async": True,
    "batch_rows": 200})
job3 = r.get("job_id")
cancel_ok = False
canceled_at = None
end = time.time() + 60
while time.time() < end:
    s = status_of(job3)
    if s.get("state") in ("done", "failed"):
        break
    if s.get("state") == "running" and s.get("rows_written", 0) >= 1000:
        stc, rawc, rc = post("/api/transfer/cancel", {"id": job3})
        cancel_ok = stc == 200 and rc.get("ok") is True and rc.get("cancel_requested") is True
        canceled_at = s.get("rows_written")
        break
    time.sleep(0.02)
c_state = wait_state(job3, ("cancelled", "done", "failed"), timeout=60)
part = rows(dst_cid, f'SELECT COUNT(*) FROM "{PG_SCHEMA}"."jt_resume"')
part_n = int(part[0][0]) if part else -1
ck("J3 取消在批次边界生效，state=cancelled，目标保留已写入部分行",
   cancel_ok and c_state.get("state") == "cancelled" and
   c_state.get("resumable") is True and
   0 < part_n < ROWS and
   c_state.get("rows_written") == part_n,
   f"at={canceled_at} state={c_state.get('state')} "
   f"rw={c_state.get('rows_written')} target={part_n} err={c_state.get('error')}")

print("\n[J4] 断点续传（同一 job_id 继续）")
st, raw, rr = post("/api/transfer/resume", {
    "id": job3, "src_connection_id": src_cid, "dst_connection_id": dst_cid})
ck("J4.1 resume 接受并从检查点继续",
   st == 200 and rr.get("ok") is True and rr.get("resumed") is True and
   rr.get("job_id") == job3,
   str(rr)[:160])
r_state = wait_state(job3, ("done", "failed", "cancelled"), timeout=180)
cnt4 = rows(dst_cid, f'SELECT COUNT(*) FROM "{PG_SCHEMA}"."jt_resume"')
minmax = rows(dst_cid, f'SELECT MIN(id), MAX(id) FROM "{PG_SCHEMA}"."jt_resume"')
rres = r_state.get("result") or {}
ck("J4.2 续传完成全部 120,000 行且无重复/缺失，COUNT 校验通过",
   r_state.get("state") == "done" and
   r_state.get("rows_written") == ROWS and
   cnt4 == [[str(ROWS)]] and
   minmax == [["1", str(ROWS)]] and
   rres.get("ok") is True and
   (rres.get("tables") or [{}])[0].get("ok") is True and
   (rres.get("tables") or [{}])[0].get("verified") is True,
   f"state={r_state.get('state')} rw={r_state.get('rows_written')} "
   f"cnt={cnt4} minmax={minmax}")

print("\n[J5] 参数/状态校验")
st, raw, r = get("/api/transfer/status?id=no_such_job")
ck("J5.1 未知 job 状态 → 404", st == 404 and r.get("ok") is False, f"st={st}")
st, raw, r = post("/api/transfer/cancel", {"id": "no_such_job"})
ck("J5.2 取消未知 job → 404", st == 404, f"st={st}")
st, raw, r = post("/api/transfer/resume", {"id": job1})
ck("J5.3 已完成任务 resume → 409 already_done",
   st == 409 and r.get("code") == "already_done", f"st={st} {str(r)[:100]}")
st, raw, r = get("/api/transfer/jobs")
ids = [x.get("job_id") for x in (r.get("jobs") or [])]
ck("J5.4 jobs 列表包含任务",
   st == 200 and r.get("ok") is True and job1 in ids and job3 in ids,
   f"count={r.get('count')}")

# 清理目标/源
q(pgc, f'DROP SCHEMA IF EXISTS "{PG_SCHEMA}" CASCADE')
q(mc, f"DROP DATABASE IF EXISTS `{SRC_DB}`")
for c in (mc, pgc, src_cid, dst_cid):
    post("/api/disconnect", {"connection_id": c})

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 70)
sys.exit(1 if FAIL else 0)
