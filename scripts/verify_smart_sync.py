#!/usr/bin/env python3
"""智能同步（/api/sync/smart）验收

覆盖：
  A. SQLite 结构+数据一次自动同步（dry-run / apply / 完成后二次差异比对 / 幂等）
  B. 增量（update/insert/delete）与 include_deletes
  C. 自适应控制：
     - 远端延迟升高 → 降批大小/并发/暂停（不读本机指标）
     - 本机 CPU / 内存超阈值 → 暂停并降速
     - adaptive=false → 固定批大小、单并发、不节流
  D. 开关与过滤：structure/data 独立开关、tables 过滤、where 过滤、
     include_drops、完成后 verify 跳过与执行
  E. 参数校验 / 不支持后端
  F. MySQL 多并发写入（open_target_extra 工厂）与二次比对
"""
import ast
import json
import os
import pathlib
import re
import sqlite3
import sys
import time
import urllib.error
import urllib.request

from verify_creds import cred as _vc

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SRC = "/tmp/uvcat_smart_src.db"
DST = "/tmp/uvcat_smart_dst.db"
PASS, FAIL = [], []


def post(path, payload, timeout=180):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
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


def ck(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


print("=" * 66)
print("智能同步 /api/sync/smart 验收")
print("=" * 66)

for p in (SRC, DST):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

# 准备源库：users(1200) + orders(600) + 索引
con = sqlite3.connect(SRC)
con.execute("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, score INTEGER)")
con.executemany("INSERT INTO users VALUES (?,?,?)",
                [(i, f"u{i}", (i * 7) % 1000) for i in range(1, 1201)])
con.execute("CREATE TABLE orders (id INTEGER PRIMARY KEY, user_id INTEGER, qty INTEGER)")
con.executemany("INSERT INTO orders VALUES (?,?,?)",
                [(i, (i % 300) + 1, i % 5 + 1) for i in range(1, 601)])
con.execute("CREATE INDEX ix_users_name ON users (name)")
con.commit()
con.close()
sqlite3.connect(DST).close()

sc = post("/api/connect", {"kind": "sqlite", "database": SRC})[2]
dc = post("/api/connect", {"kind": "sqlite", "database": DST})[2]
if not ck("P0 连接源/目标 SQLite",
          sc.get("ok") is True and dc.get("ok") is True, f"{sc} {dc}"):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)
sid, did = sc["connection_id"], dc["connection_id"]


def smart(**kw):
    p = {"src_connection_id": sid, "dst_connection_id": did,
         "src_schema": "main", "dst_schema": "main"}
    p.update(kw)
    return post("/api/sync/smart", p)


print("\n[A] 结构+数据自动同步 / 二次比对 / 幂等")
# A1 dry-run
st, raw, r = smart(apply=False)
ck("A1 dry-run：只出计划不改目标",
   st == 200 and r.get("ok") is True and r.get("dry_run") is True and
   r.get("applied") is False and r.get("verify_skipped") is True and
   r.get("structure_changes", 0) >= 3 and
   "CREATE TABLE" in r.get("structure_script", "") and
   r.get("inserts") == 1800 and r.get("rows_written") == 0 and
   r.get("tables_total") == 2 and
   rows(did, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
             "AND name IN ('users','orders')") == [["0"]],
   f"ok={r.get('ok')} code={r.get('code')} changes={r.get('structure_changes')} "
   f"ins={r.get('inserts')} t={r.get('elapsed_ms')}ms")

# A2 apply 默认自适应（本机 SQLite）
st, raw, r = smart(apply=True, initial_batch_size=200, max_batch_size=400,
                   min_batch_size=50, verify_after=True)
ad = r.get("adaptive") or {}
ck("A2 apply：结构+数据自动传输，完成后二次比对 0 差异",
   st == 200 and r.get("ok") is True and r.get("applied") is True and
   r.get("structure_applied") is True and r.get("structure_changes", 0) >= 3 and
   r.get("verify_skipped") is False and r.get("verify_ok") is True and
   r.get("verify_structure_changes") == 0 and
   r.get("verify_structure_ok") is True and
   r.get("verify_mismatches") == 0 and
   r.get("verify_rows_compared") == 1800 and
   r.get("rows_written") == 1800 and r.get("rows_failed") == 0 and
   r.get("inserts") == 1800 and r.get("updates") == 0 and
   r.get("deletes") == 0 and r.get("tables_total") == 2 and
   r.get("tables_synced") == 2,
   f"ok={r.get('ok')} code={r.get('code')} changes={r.get('structure_changes')} "
   f"written={r.get('rows_written')} verify={r.get('verify_ok')} "
   f"mismatch={r.get('verify_mismatches')} t={r.get('elapsed_ms')}ms")
ck("A3 自适应统计（本机标志/批大小范围/内存指标，短同步不强制采样窗口）",
   ad.get("enabled") is True and ad.get("source_local") is True and
   ad.get("target_local") is True and ad.get("initial_batch_size") == 200 and
   50 <= ad.get("final_batch_size", 0) <= 400 and
   ad.get("initial_concurrency") == 1 and ad.get("final_concurrency") == 1 and
   ad.get("last_mem_available_mb", -1) > 0 and
   ad.get("batches", 0) >= 2 and
   isinstance(ad.get("throttle_reason"), str),
   f"init_batch={ad.get('initial_batch_size')} final={ad.get('final_batch_size')} "
   f"mem={ad.get('last_mem_available_mb')} batches={ad.get('batches')}")

# A4 数据正确性（计数/校验和/抽样/索引）
cnt = rows(did, "SELECT COUNT(*), SUM(score) FROM users")
src_cnt = rows(sid, "SELECT COUNT(*), SUM(score) FROM users")
ocnt = rows(did, "SELECT COUNT(*), SUM(qty) FROM orders")
osrc = rows(sid, "SELECT COUNT(*), SUM(qty) FROM orders")
sample = rows(did, "SELECT id,name,score FROM users WHERE id IN (1,500,1200) ORDER BY id")
ssample = rows(sid, "SELECT id,name,score FROM users WHERE id IN (1,500,1200) ORDER BY id")
idx = rows(did, "SELECT COUNT(*) FROM sqlite_master WHERE type='index' "
                "AND name='ix_users_name'")
ck("A4 目标数据/索引与源一致",
   cnt == src_cnt == [["1200", str(sum((i * 7) % 1000 for i in range(1, 1201)))]]
   and ocnt == osrc and sample == ssample and idx == [["1"]],
   f"users={cnt} orders={ocnt} idx={idx}")

# A5 幂等再次同步
st, raw, r = smart(apply=True, verify_after=True)
ck("A5 幂等再次同步：0 写入、结构 0 差异、二次比对通过",
   r.get("ok") is True and r.get("structure_changes") == 0 and
   r.get("inserts") == 0 and r.get("updates") == 0 and
   r.get("deletes") == 0 and r.get("rows_written") == 0 and
   r.get("verify_ok") is True and r.get("verify_mismatches") == 0 and
   r.get("verify_rows_compared") == 1800,
   f"changes={r.get('structure_changes')} written={r.get('rows_written')} "
   f"verify={r.get('verify_ok')} t={r.get('elapsed_ms')}ms")

print("\n[B] 增量同步（update / insert / delete）")
q(sid, "UPDATE users SET score = score + 1 WHERE id <= 100")
q(sid, "INSERT INTO users VALUES (2001, 'new2001', 77), (2002, 'new2002', 88)")
q(sid, "DELETE FROM orders WHERE id <= 20")
st, raw, r = smart(apply=True, include_deletes=True,
                   initial_batch_size=100, max_batch_size=300)
cnt = rows(did, "SELECT COUNT(*), SUM(score) FROM users")
src_cnt = rows(sid, "SELECT COUNT(*), SUM(score) FROM users")
ocnt = rows(did, "SELECT COUNT(*), SUM(qty) FROM orders")
osrc = rows(sid, "SELECT COUNT(*), SUM(qty) FROM orders")
ck("B1 增量同步 100 更新 / 2 新增 / 20 删除 且二次比对 0 差异",
   r.get("ok") is True and r.get("updates") == 100 and
   r.get("inserts") == 2 and r.get("deletes") == 20 and
   r.get("rows_written") == 122 and r.get("verify_ok") is True and
   r.get("verify_mismatches") == 0 and cnt == src_cnt and ocnt == osrc,
   f"i/u/d={r.get('inserts')}/{r.get('updates')}/{r.get('deletes')} "
   f"written={r.get('rows_written')} verify={r.get('verify_ok')} "
   f"t={r.get('elapsed_ms')}ms")

print("\n[C] 自适应限速 / 暂停 / 并发")
# C1 远端延迟升高：不读本机指标，按单行延迟降速并暂停
st, raw, r = smart(apply=False, source_local=False, target_local=False,
                   slow_threshold_ms_per_row=0.000001,
                   initial_batch_size=400, max_batch_size=400,
                   min_batch_size=20, pause_ms=5, max_pause_ms_total=100)
ad = r.get("adaptive") or {}
ck("C1 远端延迟阈值触发：降批大小 + 暂停（metrics 不采样）",
   r.get("ok") is True and ad.get("enabled") is True and
   ad.get("source_local") is False and ad.get("target_local") is False and
   ad.get("metrics_valid") is False and ad.get("last_cpu_percent") == -1 and
   ad.get("throttles", 0) >= 2 and
   ad.get("initial_batch_size") == 400 and
   ad.get("final_batch_size", 400) < 400 and
   ad.get("throttle_reason") == "latency" and
   ad.get("pauses", 0) >= 2 and ad.get("total_pause_ms", 0) > 0,
   f"throttles={ad.get('throttles')} batch={ad.get('initial_batch_size')}"
   f"->{ad.get('final_batch_size')} pauses={ad.get('pauses')} "
   f"pause_ms={ad.get('total_pause_ms')} reason={ad.get('throttle_reason')}")

# C2 本机 CPU 超阈值 → 暂停 + 降速（大表 apply 跨过 CPU 50ms 采样窗口）
q(sid, "CREATE TABLE bigcpu (id INTEGER PRIMARY KEY, v TEXT)")
q(did, "CREATE TABLE bigcpu (id INTEGER PRIMARY KEY, v TEXT)")
q(sid, "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM c WHERE x<20000) "
       "INSERT INTO bigcpu SELECT x, 'v' || x FROM c")
st, raw, r = smart(apply=True, tables=["bigcpu"], verify_after=False,
                   source_local=True, target_local=True,
                   max_cpu_percent=-1, min_free_mem_mb=0,
                   max_io_util_percent=1000,
                   initial_batch_size=400, max_batch_size=400,
                   min_batch_size=20, pause_ms=5, max_pause_ms_total=20)
ad = r.get("adaptive") or {}
ck("C2 本机 CPU 超阈值：暂停并降批大小，CPU/内存/IO/load 指标均采样成功",
   r.get("ok") is True and r.get("rows_written") == 20000 and
   ad.get("pauses", 0) >= 1 and
   ad.get("total_pause_ms", 0) >= 5 and
   "cpu" in (ad.get("throttle_reason") or "") and
   ad.get("last_cpu_percent", -1) >= 0 and
   ad.get("last_mem_available_mb", -1) > 0 and
   ad.get("last_io_util_percent", -1) >= 0 and
   ad.get("last_load1", -1) >= 0 and
   ad.get("metrics_valid") is True and
   ad.get("final_batch_size", 400) < 400 and
   ad.get("throttles", 0) >= 1,
   f"pauses={ad.get('pauses')} pause_ms={ad.get('total_pause_ms')} "
   f"cpu={ad.get('last_cpu_percent')} mem={ad.get('last_mem_available_mb')} "
   f"io={ad.get('last_io_util_percent')} load={ad.get('last_load1')} "
   f"reason={ad.get('throttle_reason')} batch={ad.get('final_batch_size')}")

# C3 本机可用内存低于下限 → 暂停 + 降速
st, raw, r = smart(apply=False, source_local=True, target_local=True,
                   max_cpu_percent=1000, min_free_mem_mb=1e12,
                   max_io_util_percent=1000,
                   initial_batch_size=400, max_batch_size=400,
                   min_batch_size=20, pause_ms=5, max_pause_ms_total=10)
ad = r.get("adaptive") or {}
ck("C3 本机内存低于下限：暂停并降批大小",
   r.get("ok") is True and ad.get("pauses", 0) >= 1 and
   "memory" in (ad.get("throttle_reason") or "") and
   ad.get("last_mem_available_mb", -1) > 0 and
   ad.get("final_batch_size", 400) < 400,
   f"pauses={ad.get('pauses')} mem={ad.get('last_mem_available_mb')} "
   f"reason={ad.get('throttle_reason')} batch={ad.get('final_batch_size')}")

# C4 adaptive=false：固定批大小、单并发、不节流
st, raw, r = smart(apply=False, adaptive=False, initial_batch_size=123,
                   max_batch_size=999, max_concurrency=4,
                   slow_threshold_ms_per_row=0.000001)
ad = r.get("adaptive") or {}
ck("C4 adaptive=false：固定批大小 / 单并发 / 不节流",
   r.get("ok") is True and ad.get("enabled") is False and
   ad.get("initial_batch_size") == 123 and
   ad.get("final_batch_size") == 123 and
   ad.get("initial_concurrency") == 1 and
   ad.get("final_concurrency") == 1 and
   ad.get("throttles") == 0 and ad.get("pauses") == 0,
   f"batch={ad.get('final_batch_size')} conc={ad.get('final_concurrency')} "
   f"throttles={ad.get('throttles')}")

print("\n[D] 开关 / 过滤 / include_drops")
# D1 structure-only：新建表只同步结构不同步数据
q(sid, "CREATE TABLE meta_only (id INTEGER PRIMARY KEY, note TEXT)")
q(sid, "INSERT INTO meta_only VALUES (1, 'x'), (2, 'y')")
st, raw, r = smart(apply=True, structure=True, data=False)
has_tbl = rows(did, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
                    "AND name='meta_only'")
cnt_m = rows(did, "SELECT COUNT(*) FROM meta_only")
ck("D1 data=false：只同步结构，目标新表存在但无数据，verify 通过",
   r.get("ok") is True and r.get("structure_changes", 0) >= 1 and
   r.get("rows_written") == 0 and r.get("tables_total") == 0 and
   r.get("verify_ok") is True and r.get("verify_structure_changes") == 0 and
   has_tbl == [["1"]] and cnt_m == [["0"]],
   f"changes={r.get('structure_changes')} written={r.get('rows_written')} "
   f"verify={r.get('verify_ok')} table={has_tbl} rows={cnt_m}")

# D2 tables 过滤：只同步指定表的数据
q(sid, "UPDATE users SET score = score + 5 WHERE id = 1")
q(sid, "UPDATE orders SET qty = qty + 5 WHERE id = 21")
st, raw, r = smart(apply=True, tables=["users"], verify_after=False)
u1 = rows(did, "SELECT score FROM users WHERE id=1")
o1 = rows(did, "SELECT qty FROM orders WHERE id=21")
su1 = rows(sid, "SELECT score FROM users WHERE id=1")
so1 = rows(sid, "SELECT qty FROM orders WHERE id=21")
ck("D2 tables 过滤：只同步 users，orders 暂不同步",
   r.get("ok") is True and r.get("verify_skipped") is True and
   r.get("rows_written") == 1 and r.get("tables_total") == 1 and
   u1 == su1 and o1 != so1,
   f"written={r.get('rows_written')} verify_skipped={r.get('verify_skipped')} "
   f"u1={u1}/{su1} o1={o1}/{so1}")

# D3 where 过滤：新表只同步满足条件的行，verify 也按同一过滤条件
q(sid, "CREATE TABLE filtered (id INTEGER PRIMARY KEY, score INTEGER)")
q(sid, "INSERT INTO filtered VALUES (1,100),(2,600),(3,700),(4,50)")
st, raw, r = smart(apply=True, tables=["filtered"], where="score > 500")
fc = rows(did, "SELECT COUNT(*) FROM filtered")
ck("D3 where 过滤：仅 score>500 的行写入且二次比对通过",
   r.get("ok") is True and r.get("inserts") == 2 and
   r.get("rows_written") == 2 and r.get("verify_ok") is True and
   r.get("verify_mismatches") == 0 and fc == [["2"]],
   f"ins={r.get('inserts')} verify={r.get('verify_ok')} count={fc}")

# D4 include_drops：目标多余表被清理
q(did, "CREATE TABLE extra_old (id INTEGER PRIMARY KEY)")
st, raw, r = smart(apply=True, structure=True, data=False, include_drops=True)
has_extra = rows(did, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
                      "AND name='extra_old'")
ck("D4 include_drops=true：目标多余表被 DROP 且二次结构比对为 0",
   r.get("ok") is True and r.get("structure_changes", 0) >= 1 and
   "DROP TABLE" in (r.get("structure_script") or "").upper() and
   r.get("verify_structure_changes") == 0 and has_extra == [["0"]],
   f"changes={r.get('structure_changes')} extra_left={has_extra}")

# D5 全量补齐剩余差异，确认一次跑完收口
st, raw, r = smart(apply=True, initial_batch_size=150, max_batch_size=400)
ck("D5 再次全量智能同步收口：二次比对 0 差异",
   r.get("ok") is True and r.get("verify_ok") is True and
   r.get("verify_mismatches") == 0 and r.get("verify_structure_changes") == 0,
   f"written={r.get('rows_written')} verify={r.get('verify_ok')} "
   f"t={r.get('elapsed_ms')}ms")

print("\n[E] 参数校验 / 不支持后端")
st, raw, r = smart()
r_bad_src = post("/api/sync/smart", {
    "src_connection_id": "nope", "dst_connection_id": did,
    "src_schema": "main", "dst_schema": "main"})
ck("E1 缺少/错误连接返回 400",
   r_bad_src[0] == 400 and r_bad_src[2].get("ok") is False,
   f"status={r_bad_src[0]}")
st, raw, r = smart(apply=False, where="id > 1; DROP TABLE users")
ck("E2 where 含分号被拒绝（400）",
   st == 400 and r.get("ok") is False, f"status={st} err={r.get('error')}")
st, raw, r = smart(apply=False, column_map=["bad"])
ck("E3 column_map 非对象被拒绝（400）",
   st == 400 and r.get("ok") is False, f"status={st} err={r.get('error')}")

rc = post("/api/connect", {"kind": "redis", "host": "127.0.0.1", "port": 6379})
if rc[2].get("ok"):
    rid = rc[2]["connection_id"]
    st, raw, r = post("/api/sync/smart", {
        "src_connection_id": rid, "dst_connection_id": did,
        "src_schema": "0", "dst_schema": "main", "apply": True})
    ck("E4 Redis 源后端明确 unsupported",
       r.get("ok") is False and r.get("code") == "unsupported",
       f"code={r.get('code')} err={r.get('error')}")
    post("/api/disconnect", {"connection_id": rid})
else:
    print("  [SKIP] E4 Redis 不可连接，跳过 unsupported 用例")

print("\n[F] MySQL 跨库多并发自适应同步")
ROOT_MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root",
              "password": _vc("UVDB_MYSQL_ROOT_PASS"),
              "database": "mysql"}
mc = post("/api/connect", ROOT_MYSQL)[2]
if mc.get("ok"):
    mcid = mc["connection_id"]
    DBA, DBB = "uvcat_smart_a", "uvcat_smart_b"
    q(mcid, f"DROP DATABASE IF EXISTS {DBA}")
    q(mcid, f"DROP DATABASE IF EXISTS {DBB}")
    q(mcid, f"CREATE DATABASE {DBA}")
    q(mcid, f"CREATE DATABASE {DBB}")
    for t in ("t1", "t2", "t3"):
        q(mcid, f"CREATE TABLE {DBA}.{t} (id INT PRIMARY KEY, v VARCHAR(32))")
        q(mcid, f"CREATE TABLE {DBB}.{t} (id INT PRIMARY KEY, v VARCHAR(32))")
    values = ",".join(f"({i}, 'v{i}')" for i in range(1, 251))
    for t in ("t1", "t2", "t3"):
        q(mcid, f"INSERT INTO {DBA}.{t} VALUES {values}")
    st, raw, r = post("/api/sync/smart", {
        "src_connection_id": mcid, "dst_connection_id": mcid,
        "src_schema": DBA, "dst_schema": DBB, "apply": True,
        "initial_batch_size": 40, "max_batch_size": 200, "min_batch_size": 10,
        "initial_concurrency": 3, "min_concurrency": 1, "max_concurrency": 4,
        "verify_after": True,
    })
    ad = r.get("adaptive") or {}
    total = rows(mcid, f"SELECT (SELECT COUNT(*) FROM {DBB}.t1) + "
                       f"(SELECT COUNT(*) FROM {DBB}.t2) + "
                       f"(SELECT COUNT(*) FROM {DBB}.t3)")
    ck("F1 MySQL 三表并发写入 750 行 + 完成后二次比对 0 差异",
       r.get("ok") is True and r.get("rows_written") == 750 and
       r.get("inserts") == 750 and r.get("verify_ok") is True and
       r.get("verify_mismatches") == 0 and total == [["750"]] and
       ad.get("initial_concurrency", 0) >= 1 and
       ad.get("final_concurrency", 0) <= 4,
       f"written={r.get('rows_written')} verify={r.get('verify_ok')} "
       f"conc={ad.get('initial_concurrency')}->{ad.get('final_concurrency')} "
       f"batch={ad.get('initial_batch_size')}->{ad.get('final_batch_size')} "
       f"t={r.get('elapsed_ms')}ms")
    # 增量 + 删除 + 并发
    q(mcid, f"UPDATE {DBA}.t1 SET v = CONCAT(v, '-u') WHERE id <= 30")
    q(mcid, f"DELETE FROM {DBA}.t2 WHERE id > 230")
    st, raw, r = post("/api/sync/smart", {
        "src_connection_id": mcid, "dst_connection_id": mcid,
        "src_schema": DBA, "dst_schema": DBB, "apply": True,
        "include_deletes": True, "initial_batch_size": 20,
        "max_batch_size": 100, "initial_concurrency": 2,
        "min_concurrency": 1, "max_concurrency": 4,
    })
    ck("F2 MySQL 增量/删除并发同步且二次比对 0 差异",
       r.get("ok") is True and r.get("updates") == 30 and
       r.get("deletes") == 20 and r.get("verify_ok") is True and
       r.get("verify_mismatches") == 0,
       f"u/d={r.get('updates')}/{r.get('deletes')} verify={r.get('verify_ok')} "
       f"t={r.get('elapsed_ms')}ms")
    q(mcid, f"DROP DATABASE IF EXISTS {DBA}")
    q(mcid, f"DROP DATABASE IF EXISTS {DBB}")
    post("/api/disconnect", {"connection_id": mcid})
else:
    print("  [SKIP] F MySQL 不可连接，跳过 MySQL 多并发用例")

for cid in (sid, did):
    post("/api/disconnect", {"connection_id": cid})
for p in (SRC, DST):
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
