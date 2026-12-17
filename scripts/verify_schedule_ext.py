#!/usr/bin/env python3
"""定时任务类型扩展验收（query / export / sync_data / sync_structure / transfer / import）

依赖 /api/schedule/add 的新字段（sql / table / file / target / target_schema /
include_deletes / include_drops / has_header）与 run_now 执行：
  Q1 query 任务：SELECT 成功 → last_status=ok；坏表 → error
  E1 export 任务：json / csv / sql 写入 out_dir（0600），文件内容正确
  I1 import 任务：CSV 文件导入目标表，任务输出 rows=2
  S1 SQLite→SQLite sync_structure：目标库建出表
  S2 SQLite→SQLite sync_data：目标行数=源行数
  S3 SQLite→SQLite transfer：一次完成结构+数据复制
  V1 参数校验：kind/sql/target/file/table/format 等
"""
from verify_creds import cred as _vc
import csv
import io
import json
import os
import sys
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
SRC_DB = "/tmp/uvcat_sched_src.db"
DST_DB = "/tmp/uvcat_sched_dst.db"
OUT = "/tmp/uvcat_sched_out"
IMP_CSV = "/tmp/uvcat_sched_imp.csv"
PASS, FAIL = [], []
SECRETS = [MYSQL["password"]]
CREATED = []


def mask(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def post(path, payload, timeout=60):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return st, raw, body


def get(path):
    try:
        with urllib.request.urlopen(API + path, timeout=30) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        return st, raw, json.loads(raw)
    except Exception:
        return st, raw, {"ok": False}


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def list_tasks():
    return get("/api/schedule/list")[2].get("tasks", [])


def find_task(tid):
    for t in list_tasks():
        if t.get("id") == tid:
            return t
    return None


def runs_of(tid):
    return get(f"/api/tasks/runs?task_id={tid}&limit=20")[2].get("runs", [])


def wait_status(tid, timeout=20):
    deadline = time.time() + timeout
    while time.time() < deadline:
        t = find_task(tid) or {}
        st = t.get("last_status")
        if st in ("ok", "error", "skipped"):
            return t
        time.sleep(0.1)
    return find_task(tid) or {}


def add_task(payload):
    st, raw, r = post("/api/schedule/add", payload)
    if r.get("ok") and r.get("id"):
        CREATED.append(r["id"])
    return st, raw, r


def run_task(tid):
    post("/api/schedule/run_now", {"id": tid})
    return wait_status(tid)


def remove_all():
    for t in list_tasks():
        if t.get("name", "").startswith("uv-schedx-"):
            post("/api/schedule/remove", {"id": t["id"]})


def cleanup_files():
    for p in (SRC_DB, DST_DB, IMP_CSV):
        try:
            os.unlink(p)
        except FileNotFoundError:
            pass
    if os.path.isdir(OUT):
        import shutil
        shutil.rmtree(OUT, ignore_errors=True)


print("=" * 66)
print("定时任务类型扩展验收")
print("=" * 66)
remove_all()
cleanup_files()

# 准备 CSV 导入文件
with open(IMP_CSV, "w", encoding="utf-8", newline="") as f:
    w = csv.writer(f)
    w.writerow(["id", "name"])
    w.writerow(["1", "Alice"])
    w.writerow(["2", "Bob"])

st, raw, mc = post("/api/connect", MYSQL)
if not check("M0 连接 MySQL", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
mcid = mc["connection_id"]
q(mcid, "DROP TABLE IF EXISTS uvcat_test.uv_sched_imp")
q(mcid, "CREATE TABLE uvcat_test.uv_sched_imp (id INT PRIMARY KEY, name VARCHAR(32))")

CONN = dict(MYSQL)
CONN.pop("password", None)
CONN["password"] = MYSQL["password"]

# Q1 query
print("\n[Q1] query 任务")
st, raw, r = add_task({
    "name": "uv-schedx-query", "kind": "query", "sql": "SELECT 1 AS v",
    "connection": CONN, "schema": "uvcat_test", "out_dir": OUT,
    "interval_sec": 60})
check("Q1 add query 任务", st == 200 and r.get("ok") is True, raw[:220])
qid = r.get("id")
t = run_task(qid)
check("Q1 query 执行成功 last_status=ok", t.get("last_status") == "ok",
      mask(str(t.get("last_error", ""))[:160]))
rs = runs_of(qid)
check("Q1 任务历史 output 含 rows=1",
      rs and "rows=1" in (rs[0].get("output") or ""), str(rs[:1])[:220])

st, raw, r = add_task({
    "name": "uv-schedx-query-bad", "kind": "query",
    "sql": "SELECT * FROM uvcat_test.no_such_sched_tbl",
    "connection": CONN, "schema": "uvcat_test", "out_dir": OUT,
    "interval_sec": 60})
t = run_task(r.get("id"))
check("Q1 坏 SQL → last_status=error 且 last_error 非空",
      t.get("last_status") == "error" and bool(t.get("last_error")),
      str(t.get("last_error", ""))[:140])

# E1 export
print("\n[E1] export 任务")
st, raw, r = add_task({
    "name": "uv-schedx-exp-json", "kind": "export",
    "sql": "SELECT 1 AS a, 'x' AS b", "format": "json",
    "connection": CONN, "schema": "uvcat_test", "out_dir": OUT,
    "interval_sec": 60})
t = run_task(r.get("id"))
p = os.path.join(OUT, "uv-schedx-exp-json.json")
data = json.load(open(p, encoding="utf-8")) if os.path.exists(p) else None
check("E1 export json 文件生成且内容正确",
      t.get("last_status") == "ok" and data == [{"a": "1", "b": "x"}],
      str(t.get("last_error", ""))[:120] + " " + str(data))

st, raw, r = add_task({
    "name": "uv-schedx-exp-csv", "kind": "export",
    "sql": "SELECT 1 AS a, 'x' AS b", "format": "csv",
    "connection": CONN, "schema": "uvcat_test", "out_dir": OUT,
    "interval_sec": 60})
t = run_task(r.get("id"))
p = os.path.join(OUT, "uv-schedx-exp-csv.csv")
txt = open(p, encoding="utf-8").read() if os.path.exists(p) else ""
check("E1 export csv 文件生成",
      t.get("last_status") == "ok" and txt.strip().splitlines() == ["a,b", "1,x"],
      repr(txt[:120]))
if os.path.exists(p):
    check("E1 导出文件权限 0600", (os.stat(p).st_mode & 0o777) == 0o600,
          oct(os.stat(p).st_mode & 0o777))

st, raw, r = add_task({
    "name": "uv-schedx-exp-sql", "kind": "export",
    "sql": "SELECT 1 AS a, 'x' AS b", "format": "sql", "table": "uv_sched_case",
    "connection": CONN, "schema": "uvcat_test", "out_dir": OUT,
    "interval_sec": 60})
t = run_task(r.get("id"))
p = os.path.join(OUT, "uv_sched_case.sql")
txt = open(p, encoding="utf-8").read() if os.path.exists(p) else ""
check("E1 export sql 生成 INSERT 语句",
      t.get("last_status") == "ok" and "INSERT INTO" in txt and
      "uv_sched_case" in txt, repr(txt[:160]))

# I1 import
print("\n[I1] import 任务")
st, raw, r = add_task({
    "name": "uv-schedx-imp", "kind": "import", "format": "csv",
    "file": IMP_CSV, "table": "uv_sched_imp", "has_header": True,
    "connection": CONN, "schema": "uvcat_test", "out_dir": OUT,
    "interval_sec": 60})
t = run_task(r.get("id"))
rows = q(mcid, "SELECT id, name FROM uvcat_test.uv_sched_imp ORDER BY id").get("rows")
rs = runs_of(r.get("id"))
check("I1 import 任务导入 2 行",
      t.get("last_status") == "ok" and rows == [["1", "Alice"], ["2", "Bob"]],
      mask(str(t.get("last_error", ""))[:140]) + " " + str(rows))
check("I1 任务历史 output rows=2",
      rs and "rows=2" in (rs[0].get("output") or ""), str(rs[:1])[:200])

# 准备 SQLite 源库
st, raw, sc = post("/api/connect", {"kind": "sqlite", "database": SRC_DB})
check("S0 连接 SQLite 源库", sc.get("ok") is True, raw[:160])
scid = sc["connection_id"]
q(scid, "CREATE TABLE uv_sched_s (id INTEGER PRIMARY KEY, name TEXT)")
q(scid, "INSERT INTO uv_sched_s VALUES (1,'Alice'),(2,'Bob')")
post("/api/disconnect", {"connection_id": scid})
SRC = {"kind": "sqlite", "database": SRC_DB}
DST = {"kind": "sqlite", "database": DST_DB}

# S1 sync_structure
print("\n[S1] sync_structure 任务（SQLite→SQLite）")
st, raw, r = add_task({
    "name": "uv-schedx-struct", "kind": "sync_structure",
    "connection": SRC, "schema": "main", "target": DST,
    "target_schema": "main", "out_dir": OUT, "interval_sec": 60})
t = run_task(r.get("id"))
dc = post("/api/connect", DST)[2]
dcid = dc.get("connection_id")
tbls = []
if dcid:
    tbls = [x[0] for x in (q(dcid, "SELECT name FROM sqlite_master WHERE type='table'").get("rows") or [])]
check("S1 目标库建出 uv_sched_s 表",
      t.get("last_status") == "ok" and "uv_sched_s" in tbls,
      mask(str(t.get("last_error", ""))[:160]) + " " + str(tbls))

# S2 sync_data（源新增一行后同步）
print("\n[S2] sync_data 任务")
sc = post("/api/connect", SRC)[2]
scid = sc["connection_id"]
q(scid, "INSERT INTO uv_sched_s VALUES (3,'Carol')")
post("/api/disconnect", {"connection_id": scid})
st, raw, r = add_task({
    "name": "uv-schedx-data", "kind": "sync_data",
    "connection": SRC, "schema": "main", "target": DST,
    "target_schema": "main", "out_dir": OUT, "interval_sec": 60})
t = run_task(r.get("id"))
dst_rows = q(dcid, "SELECT id, name FROM uv_sched_s ORDER BY id").get("rows") if dcid else None
rs = runs_of(r.get("id"))
check("S2 sync_data 同步 3 行到目标",
      t.get("last_status") == "ok" and dst_rows ==
      [["1", "Alice"], ["2", "Bob"], ["3", "Carol"]],
      mask(str(t.get("last_error", ""))[:160]) + " " + str(dst_rows))
check("S2 任务历史 output inserts=3",
      rs and "inserts=3" in (rs[0].get("output") or ""), str(rs[:1])[:220])
post("/api/disconnect", {"connection_id": dcid})

# S3 transfer（新目标文件，一次结构+数据）
print("\n[S3] transfer 任务")
try:
    os.unlink(DST_DB)
except FileNotFoundError:
    pass
st, raw, r = add_task({
    "name": "uv-schedx-transfer", "kind": "transfer",
    "connection": SRC, "schema": "main", "target": DST,
    "target_schema": "main", "out_dir": OUT, "interval_sec": 60})
t = run_task(r.get("id"))
dc = post("/api/connect", DST)[2]
dcid = dc.get("connection_id")
dst_rows = q(dcid, "SELECT id, name FROM uv_sched_s ORDER BY id").get("rows") if dcid else None
post("/api/disconnect", {"connection_id": dcid})
check("S3 transfer 一次完成结构+数据（3 行）",
      t.get("last_status") == "ok" and dst_rows ==
      [["1", "Alice"], ["2", "Bob"], ["3", "Carol"]],
      mask(str(t.get("last_error", ""))[:160]) + " " + str(dst_rows))

# V1 校验
print("\n[V1] 参数校验")
bad_cases = [
    ({"name": "uv-schedx-bad1", "kind": "bogus", "connection": CONN,
      "schema": "uvcat_test"}, "kind 必须是"),
    ({"name": "uv-schedx-bad2", "kind": "query", "connection": CONN,
      "schema": "uvcat_test"}, "sql"),
    ({"name": "uv-schedx-bad3", "kind": "export", "format": "sql",
      "sql": "SELECT 1", "connection": CONN, "schema": "uvcat_test"}, "table"),
    ({"name": "uv-schedx-bad4", "kind": "sync_data", "connection": CONN,
      "schema": "uvcat_test"}, "target"),
    ({"name": "uv-schedx-bad5", "kind": "import", "table": "uv_sched_imp",
      "connection": CONN, "schema": "uvcat_test"}, "file"),
    ({"name": "uv-schedx-bad6", "kind": "import", "file": IMP_CSV,
      "connection": CONN, "schema": "uvcat_test"}, "table"),
]
for payload, needle in bad_cases:
    st, raw, r = post("/api/schedule/add", payload)
    check(f"V1 {payload['kind']} 缺少/非法参数 → 400 含「{needle}」",
          st == 400 and needle in r.get("error", ""), raw[:180])

# 列表回显扩展字段
lst = [t for t in list_tasks() if t.get("name") == "uv-schedx-query"]
check("V2 schedule/list 回显 sql 字段",
      lst and lst[0].get("sql") == "SELECT 1 AS v", str(lst[:1])[:220])

remove_all()
for t in list_tasks():
    if t.get("name", "").startswith("uv-schedx-"):
        post("/api/schedule/remove", {"id": t["id"]})
q(mcid, "DROP TABLE IF EXISTS uvcat_test.uv_sched_imp")
post("/api/disconnect", {"connection_id": mcid})
q_clean = None
cleanup_files()
try:
    os.unlink(SRC_DB)
except FileNotFoundError:
    pass
try:
    os.unlink(DST_DB)
except FileNotFoundError:
    pass

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("\n失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 66)
sys.exit(1 if FAIL else 0)
