#!/usr/bin/env python3
"""uvcat 综合性能基准（吞吐 / 延迟 / 核心链路耗时门槛）

覆盖（全部走真实 HTTP API，本地 SQLite，不依赖外部数据库）：
  P1 点查询延迟：100 次主键查询平均延迟 < 20ms
  P2 结果分页：30,000 行表 limit=200 count=true，行数/总数正确且 < 1.5s
  P3 元数据列表：40+ 张表 list_tables < 1.5s
  P4 并发查询：4 线程 × 25 次查询全部成功且 < 4s
  P5 CSV 导入：20,000 行 < 5s 且行数正确
  P6 CSV 流式导出落盘：30,000 行 < 5s 且文件行数正确
  P7 智能同步（结构+数据+二次比对）：30,000 行 < 6s，二次比对 0 差异
  P8 智能同步幂等再次执行：< 3s，0 写入

与 verify_sync_perf.py 互补：后者专测数据/结构同步算法与 MySQL 跨库性能；
本脚本覆盖查询、分页、元数据、并发、导入、导出与智能同步的综合基线，
门槛宽松用于发现 O(n²)/逐行 prepare/回归性退化。
"""
import json
import os
import sqlite3
import sys
import threading
import time
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
DB = "/tmp/uvcat_perf_api.db"
DB_DST = "/tmp/uvcat_perf_api_dst.db"
EXPORT_CSV = "/tmp/uvcat_perf_api_export.csv"
ROWS = 30000
EXTRA_TABLES = 40
IMPORT_ROWS = 20000
PASS, FAIL = [], []


def post(path, payload, timeout=180):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, {"ok": False, "error": raw[:300]}


def get(path, timeout=60):
    try:
        with urllib.request.urlopen(API + path, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        return {"ok": False, "error": e.read().decode("utf-8", "replace")[:200]}


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[1]


def rows(cid, sql):
    r = q(cid, sql)
    return r.get("rows") if r.get("ok") else None


def ck(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


print("=" * 66)
print("uvcat 综合性能基准")
print("=" * 66)

for p in (DB, DB_DST, EXPORT_CSV):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

# 准备 30,000 行主表 + 40 张元数据辅助表
con = sqlite3.connect(DB)
con.execute("CREATE TABLE big (id INTEGER PRIMARY KEY, name TEXT, amount INTEGER)")
con.executemany("INSERT INTO big VALUES (?,?,?)",
                [(i, f"name-{i}", i * 3) for i in range(1, ROWS + 1)])
for i in range(EXTRA_TABLES):
    con.execute(f"CREATE TABLE perf_t{i:02d} (id INTEGER PRIMARY KEY, v TEXT)")
    con.execute(f"INSERT INTO perf_t{i:02d} VALUES (1, 'x')")
con.commit()
con.close()
sqlite3.connect(DB_DST).close()

st, sc = post("/api/connect", {"kind": "sqlite", "database": DB})
st2, dc = post("/api/connect", {"kind": "sqlite", "database": DB_DST})
if not ck("P0 连接测试 SQLite", sc.get("ok") is True and dc.get("ok") is True):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)
cid, did = sc["connection_id"], dc["connection_id"]

# P1 点查询延迟
t0 = time.perf_counter()
ok = True
for i in range(1, 101):
    r = q(cid, f"SELECT id, name, amount FROM big WHERE id = {(i * 293) % ROWS + 1}")
    if not r.get("ok") or len(r.get("rows") or []) != 1:
        ok = False
        break
t_p1 = time.perf_counter() - t0
ck("P1 点查询 100 次：全部成功，平均 < 20ms",
   ok and t_p1 < 2.0, f"total={t_p1:.3f}s avg={t_p1 * 10:.2f}ms")

# P2 分页
t0 = time.perf_counter()
st, r = post("/api/query/page", {
    "connection_id": cid, "sql": "SELECT id, name, amount FROM big ORDER BY id",
    "limit": 200, "offset": 0, "count": True})
t_page = time.perf_counter() - t0
rrows = r.get("rows") or []
ck("P2 分页 30k 行 limit=200 count=true：总数/页大小正确且 < 1.5s",
   st == 200 and r.get("ok") is True and len(rrows) == 200 and
   str(r.get("total")) == str(ROWS) and t_page < 1.5,
   f"total={r.get('total')} rows={len(rrows)} time={t_page:.3f}s")

# P3 元数据列表
t0 = time.perf_counter()
mr = get(f"/api/meta/tables?connection_id={cid}&schema=main")
t_meta = time.perf_counter() - t0
tables = mr.get("tables") or []
ck("P3 元数据列表 41 张表：< 1.5s",
   mr.get("ok") is True and len(tables) >= EXTRA_TABLES + 1 and t_meta < 1.5,
   f"tables={len(tables)} time={t_meta:.3f}s")

# P4 并发查询（4 线程 × 25 次）
errors = []
lock = threading.Lock()


def worker(tid):
    for i in range(25):
        try:
            r = q(cid, f"SELECT amount FROM big WHERE id = {tid * 100 + i + 1}")
            if not r.get("ok"):
                with lock:
                    errors.append(r.get("error"))
        except Exception as e:  # noqa
            with lock:
                errors.append(str(e))


t0 = time.perf_counter()
ths = [threading.Thread(target=worker, args=(i + 1,)) for i in range(4)]
for th in ths:
    th.start()
for th in ths:
    th.join()
t_conc = time.perf_counter() - t0
ck("P4 并发查询 4×25=100 次：全部成功且 < 4s",
   not errors and t_conc < 4.0,
   f"errors={len(errors)} time={t_conc:.3f}s "
   f"qps={100.0 / max(t_conc, 0.001):.0f}")

# P5 CSV 导入 20,000 行
q(cid, "CREATE TABLE imp (id INTEGER PRIMARY KEY, name TEXT, amount INTEGER)")
csv_lines = ["id,name,amount"] + [
    f"{i},imp-{i},{i * 2}" for i in range(1, IMPORT_ROWS + 1)]
csv_text = "\n".join(csv_lines) + "\n"
t0 = time.perf_counter()
st, r = post("/api/import/csv", {
    "connection_id": cid, "schema": "main", "table": "imp", "csv": csv_text})
t_imp = time.perf_counter() - t0
cnt = rows(cid, "SELECT COUNT(*) FROM imp")
ck("P5 CSV 导入 20,000 行：< 5s 且行数正确",
   st == 200 and r.get("ok") is True and cnt == [[str(IMPORT_ROWS)]] and
   t_imp < 5.0,
   f"rows={r.get('rows')} time={t_imp:.3f}s "
   f"rate={IMPORT_ROWS / max(t_imp, 0.001):.0f} rows/s")

# P6 CSV 导出 30,000 行到文件
t0 = time.perf_counter()
st, r = post("/api/export", {
    "connection_id": cid,
    "sql": "SELECT id, name, amount FROM big ORDER BY id",
    "format": "csv", "bom": False, "output_path": EXPORT_CSV})
t_exp = time.perf_counter() - t0
nlines = 0
fsize = 0
if os.path.exists(EXPORT_CSV):
    fsize = os.path.getsize(EXPORT_CSV)
    with open(EXPORT_CSV, "r", encoding="utf-8") as f:
        nlines = sum(1 for _ in f)
ck("P6 CSV 导出 30,000 行落盘：< 5s 且数据行数正确",
   st == 200 and r.get("ok") is True and r.get("rows") == ROWS and
   nlines == ROWS + 1 and t_exp < 5.0,
   f"rows={r.get('rows')} lines={nlines} bytes={fsize} time={t_exp:.3f}s "
   f"rate={ROWS / max(t_exp, 0.001):.0f} rows/s")

# P7 智能同步 30,000 行（结构 + 数据 + 完成后二次比对）
t0 = time.perf_counter()
st, r = post("/api/sync/smart", {
    "src_connection_id": cid, "dst_connection_id": did,
    "src_schema": "main", "dst_schema": "main", "apply": True,
    "tables": ["big"], "initial_batch_size": 500, "max_batch_size": 2000,
    "verify_after": True})
t_sync = time.perf_counter() - t0
dst_cnt = rows(did, "SELECT COUNT(*), SUM(amount) FROM big")
src_cnt = rows(cid, "SELECT COUNT(*), SUM(amount) FROM big")
ck("P7 智能同步 30,000 行：< 6s、二次比对 0 差异、数据一致",
   st == 200 and r.get("ok") is True and r.get("rows_written") == ROWS and
   r.get("verify_ok") is True and r.get("verify_mismatches") == 0 and
   dst_cnt == src_cnt and dst_cnt ==
   [[str(ROWS), str(sum(i * 3 for i in range(1, ROWS + 1)))]]
   and t_sync < 6.0,
   f"written={r.get('rows_written')} verify={r.get('verify_ok')} "
   f"time={t_sync:.3f}s server={r.get('elapsed_ms')}ms")

# P8 智能同步幂等
t0 = time.perf_counter()
st, r = post("/api/sync/smart", {
    "src_connection_id": cid, "dst_connection_id": did,
    "src_schema": "main", "dst_schema": "main", "apply": True,
    "tables": ["big"], "verify_after": True})
t_idem = time.perf_counter() - t0
ck("P8 智能同步幂等再次执行：< 3s、0 写入、二次比对通过",
   st == 200 and r.get("ok") is True and r.get("rows_written") == 0 and
   r.get("inserts") == 0 and r.get("updates") == 0 and
   r.get("verify_ok") is True and t_idem < 3.0,
   f"written={r.get('rows_written')} time={t_idem:.3f}s "
   f"server={r.get('elapsed_ms')}ms")

print("\n汇总（阈值均为宽松防退化门槛）：")
print(f"  point_query_avg   {t_p1 * 1000 / 100.0:.2f} ms/query (P1)")
print(f"  page_30k          {t_page * 1000:.1f} ms")
print(f"  meta_41_tables    {t_meta * 1000:.1f} ms")
print(f"  concurrent_100    {t_conc * 1000:.1f} ms ({100 / max(t_conc, 0.001):.0f} qps)")
print(f"  import_20k        {t_imp * 1000:.1f} ms ({IMPORT_ROWS / max(t_imp, 0.001):.0f} rows/s)")
print(f"  export_30k        {t_exp * 1000:.1f} ms ({ROWS / max(t_exp, 0.001):.0f} rows/s)")
print(f"  smart_sync_30k    {t_sync * 1000:.1f} ms")
print(f"  smart_idempotent  {t_idem * 1000:.1f} ms")

for c in (cid, did):
    post("/api/disconnect", {"connection_id": c})
for p in (DB, DB_DST, EXPORT_CSV):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 66)
sys.exit(1 if FAIL else 0)
