#!/usr/bin/env python3
"""数据同步 / 结构同步性能与准确性基准验收

验证算法与执行效率（不依赖 GUI）：
  D1 20,000 行全量数据比较（apply=false）耗时与准确性（inserts=20000）；
  D2 20,000 行全量同步（apply=true，execute_batch 批量 prepared 写入）；
  D3 幂等再次同步（0 插入/更新/删除）速度；
  D4 增量同步：1,000 更新 + 500 新增 + 500 删除（include_deletes），
     逐项计数与目标校验和（COUNT/SUM/内容抽样）与源一致；
  S1 30 张表结构同步全量 apply 速度与表/列/索引完整性；
  S2 同步后再次结构 diff 为 0 且快速。

使用本地 SQLite 文件（耗时门槛宽松但可暴露 O(n²)/逐行 prepare 退化）。
"""
import json
import os
import sqlite3
import sys
import time
import urllib.error
import urllib.request

import os as _os
from verify_creds import cred as _vc
API = _os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SRC = "/tmp/uvcat_perf_src.db"
DST = "/tmp/uvcat_perf_dst.db"
SSRC = "/tmp/uvcat_perf_src_struct.db"
SDST = "/tmp/uvcat_perf_dst_struct.db"
ROWS = 20000
NTABLES = 30


def check(name, cond, detail=""):
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


PASS, FAIL = [], []


def ck(name, cond, detail=""):
    if check(name, cond, detail):
        PASS.append(name)
    else:
        FAIL.append(name)
    return cond


def post(path, payload, timeout=120):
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


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def rows(cid, sql):
    r = q(cid, sql)
    return r.get("rows") if r.get("ok") else None


print("=" * 66)
print("数据同步 / 结构同步性能与准确性基准验收")
print("=" * 66)
for p in (SRC, DST, SSRC, SDST):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

# 准备 20,000 行源数据 + 空目标表
con = sqlite3.connect(SRC)
con.execute("CREATE TABLE big (id INTEGER PRIMARY KEY, name TEXT, amount INTEGER, grp TEXT)")
con.executemany("INSERT INTO big VALUES (?,?,?,?)",
                [(i, f"name-{i}", i * 3, f"g{i % 10}") for i in range(1, ROWS + 1)])
con.commit(); con.close()
con = sqlite3.connect(DST)
con.execute("CREATE TABLE big (id INTEGER PRIMARY KEY, name TEXT, amount INTEGER, grp TEXT)")
con.commit(); con.close()

sc = post("/api/connect", {"kind": "sqlite", "database": SRC})[2]
dc = post("/api/connect", {"kind": "sqlite", "database": DST})[2]
if not ck("P0 连接源/目标 SQLite", sc.get("ok") is True and dc.get("ok") is True,
          f"{sc} {dc}"):
    print("PASS 0  FAIL 1")
    sys.exit(1)
sid, did = sc["connection_id"], dc["connection_id"]


def sync_data(**kw):
    p = {"src_connection_id": sid, "dst_connection_id": did,
         "src_schema": "main", "dst_schema": "main", "tables": ["big"]}
    p.update(kw)
    return post("/api/sync/data", p)[2]


# D1 全量比较（dry-run）
t0 = time.perf_counter()
r = sync_data(apply=False)
t_cmp = time.perf_counter() - t0
ck("D1 20k 行全量比较：inserts=20000 且耗时 < 4s",
   r.get("ok") is True and r.get("inserts") == ROWS and
   r.get("updates") == 0 and r.get("deletes") == 0 and t_cmp < 4.0,
   f"inserts={r.get('inserts')} time={t_cmp:.3f}s")

# D2 全量 apply（批量 prepared 写入）
t0 = time.perf_counter()
r = sync_data(apply=True)
t_apply = time.perf_counter() - t0
cnt = rows(did, "SELECT COUNT(*), SUM(amount) FROM big")
src_sum = rows(sid, "SELECT COUNT(*), SUM(amount) FROM big")
ck("D2 20k 行全量同步 apply：计数/校验和一致且耗时 < 4s",
   r.get("ok") is True and r.get("inserts") == ROWS and
   cnt == src_sum == [[str(ROWS), str(sum(i * 3 for i in range(1, ROWS + 1)))]]
   and t_apply < 4.0,
   f"inserts={r.get('inserts')} time={t_apply:.3f}s cnt={cnt}")

# D3 幂等
t0 = time.perf_counter()
r = sync_data(apply=True)
t_idem = time.perf_counter() - t0
ck("D3 幂等再次同步：0/0/0 且耗时 < 2s",
   r.get("ok") is True and r.get("inserts") == 0 and
   r.get("updates") == 0 and r.get("deletes") == 0 and t_idem < 2.0,
   f"time={t_idem:.3f}s rows_compared={r.get('rows_compared')}")

# D4 增量：更新 1000 / 删除 500 / 新增 500
con = sqlite3.connect(SRC)
con.execute("UPDATE big SET amount = amount + 100, name = name || '-u' WHERE id <= 1000")
con.execute("DELETE FROM big WHERE id > 19500 AND id <= 20000")
con.executemany("INSERT INTO big VALUES (?,?,?,?)",
                [(i, f"new-{i}", i * 3, "new") for i in range(20001, 20501)])
con.commit(); con.close()
t0 = time.perf_counter()
r = sync_data(apply=True, include_deletes=True)
t_inc = time.perf_counter() - t0
cnt = rows(did, "SELECT COUNT(*), SUM(amount) FROM big")
src_sum = rows(sid, "SELECT COUNT(*), SUM(amount) FROM big")
sample = rows(did, "SELECT amount, name FROM big WHERE id IN (1, 1000, 19000, 20001, 20500) ORDER BY id")
src_sample = rows(sid, "SELECT amount, name FROM big WHERE id IN (1, 1000, 19000, 20001, 20500) ORDER BY id")
ck("D4 增量同步（1000 更新/500 新增/500 删除）计数与校验和一致且 < 3s",
   r.get("ok") is True and r.get("updates") == 1000 and
   r.get("inserts") == 500 and r.get("deletes") == 500 and
   cnt == src_sum and sample == src_sample and t_inc < 3.0,
   f"i/u/d={r.get('inserts')}/{r.get('updates')}/{r.get('deletes')} "
   f"time={t_inc:.3f}s cnt={cnt}")

# S1 30 表结构同步
con = sqlite3.connect(SSRC)
for i in range(NTABLES):
    con.execute(f"CREATE TABLE t{i:02d} (id INTEGER PRIMARY KEY, name TEXT, amount INTEGER, created_at TEXT)")
    con.execute(f"CREATE INDEX ix_t{i:02d}_name ON t{i:02d} (name)")
con.commit(); con.close()
con = sqlite3.connect(SDST); con.commit(); con.close()
sc2 = post("/api/connect", {"kind": "sqlite", "database": SSRC})[2]
dc2 = post("/api/connect", {"kind": "sqlite", "database": SDST})[2]
sid2, did2 = sc2["connection_id"], dc2["connection_id"]
t0 = time.perf_counter()
r = post("/api/sync/structure", {
    "src_connection_id": sid2, "dst_connection_id": did2,
    "src_schema": "main", "dst_schema": "main", "apply": True})[2]
t_struct = time.perf_counter() - t0
tbls = rows(did2, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name LIKE 't__'")
idx = rows(did2, "SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND name LIKE 'ix_t%'")
ck("S1 结构同步 30 张表：建表/索引完整且耗时 < 4s",
   r.get("ok") is True and tbls == [[str(NTABLES)]] and idx == [[str(NTABLES)]]
   and r.get("changes") == NTABLES * 2 and t_struct < 4.0,
   f"changes={r.get('changes')} tables={tbls} indexes={idx} time={t_struct:.3f}s")

t0 = time.perf_counter()
r2 = post("/api/sync/structure", {
    "src_connection_id": sid2, "dst_connection_id": did2,
    "src_schema": "main", "dst_schema": "main", "apply": False})[2]
t_struct2 = time.perf_counter() - t0
ck("S2 结构已一致时再次 diff：changes=0 且耗时 < 2s",
   r2.get("ok") is True and r2.get("changes") == 0 and t_struct2 < 2.0,
   f"changes={r2.get('changes')} time={t_struct2:.3f}s")

# D5 MySQL 跨库 10,000 行比较/同步/幂等
ROOT_MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root",
              "password": _vc("UVDB_MYSQL_ROOT_PASS"),
              "database": "mysql"}
mc = post("/api/connect", ROOT_MYSQL)[2]
if mc.get("ok"):
    mcid = mc["connection_id"]
    DBA, DBB = "uvcat_perf_a", "uvcat_perf_b"
    q(mcid, f"DROP DATABASE IF EXISTS {DBA}")
    q(mcid, f"DROP DATABASE IF EXISTS {DBB}")
    q(mcid, f"CREATE DATABASE {DBA}")
    q(mcid, f"CREATE DATABASE {DBB}")
    CT = ("CREATE TABLE {db}.big (id INT PRIMARY KEY, name VARCHAR(32), "
          "amount INT)")
    q(mcid, CT.format(db=DBA))
    q(mcid, CT.format(db=DBB))
    csv_path = "/tmp/uvcat_perf_my.csv"
    with open(csv_path, "w", encoding="utf-8") as f:
        f.write("id,name,amount\n")
        for i in range(1, 10001):
            f.write(f"{i},n{i},{i * 2}\n")
    imp = post("/api/import/csv", {
        "connection_id": mcid, "schema": DBA, "table": "big",
        "file": csv_path})[2]
    os.unlink(csv_path)
    ck("D5 MySQL 准备 10k 行源表", imp.get("ok") is True and imp.get("rows") == 10000,
       str(imp)[:160])
    t0 = time.perf_counter()
    rm = post("/api/sync/data", {
        "src_connection_id": mcid, "dst_connection_id": mcid,
        "src_schema": DBA, "dst_schema": DBB, "tables": ["big"],
        "apply": True})[2]
    t_my = time.perf_counter() - t0
    cm = rows(mcid, f"SELECT COUNT(*), SUM(amount) FROM {DBB}.big")
    ck("D5 MySQL 10k 行全量同步计数/校验和一致且 < 3s",
       rm.get("ok") is True and rm.get("inserts") == 10000 and
       cm == [["10000", "100010000"]] and t_my < 3.0,
       f"inserts={rm.get('inserts')} time={t_my:.3f}s sum={cm}")
    t0 = time.perf_counter()
    rm2 = post("/api/sync/data", {
        "src_connection_id": mcid, "dst_connection_id": mcid,
        "src_schema": DBA, "dst_schema": DBB, "tables": ["big"],
        "apply": True})[2]
    t_my2 = time.perf_counter() - t0
    ck("D5 MySQL 幂等再次同步 0/0/0 且 < 2s",
       rm2.get("ok") is True and rm2.get("inserts") == 0 and
       rm2.get("updates") == 0 and rm2.get("deletes") == 0 and t_my2 < 2.0,
       f"time={t_my2:.3f}s")
    q(mcid, f"DROP DATABASE IF EXISTS {DBA}")
    q(mcid, f"DROP DATABASE IF EXISTS {DBB}")
    post("/api/disconnect", {"connection_id": mcid})

# 清理
for cid in (sid, did, sid2, did2):
    post("/api/disconnect", {"connection_id": cid})
for p in (SRC, DST, SSRC, SDST):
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
