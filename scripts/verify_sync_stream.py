#!/usr/bin/env python3
"""大表流式同步验收（sync/data 流式主键分块 + 脚本截断 + 复合主键回退 + smart 流式）

覆盖：
  T1 SQLite 60,000 行单列主键：sync/data apply=true 流式插入，COUNT/SUM 一致，
     streaming=true，脚本超过 4MB 上限被截断（script_truncated=true，长度有界）
  T2 增量流式同步：1000 更新 / 500 新增 / 500 删除（include_deletes），目标一致
  T3 幂等再次同步：0/0/0
  T4 复合主键表走整表回退路径仍正确（流式选项不破坏非单列主键表）
  T5 智能同步（smart）启用流式：新建目标 15,000 行结构+数据+二次比对 0 差异
  T6 table_map + auto_column_map 与流式共用（目标已有改名列）
"""
import json
import os
import sqlite3
import sys
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SRC = "/tmp/uvxf_stream_src.db"
DST = "/tmp/uvxf_stream_dst.db"
DST2 = "/tmp/uvxf_stream_dst2.db"
SRC2 = "/tmp/uvxf_stream_src2.db"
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


print("=" * 70)
print("大表流式同步验收")
print("=" * 70)
for p in (SRC, DST, DST2, SRC2):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

N = 60000
con = sqlite3.connect(SRC)
con.execute("CREATE TABLE big (id INTEGER PRIMARY KEY, name TEXT, amount INTEGER)")
con.executemany("INSERT INTO big VALUES (?,?,?)",
                [(i, f"name-{i}-" + ("x" * 40), i * 3) for i in range(1, N + 1)])
con.execute("CREATE TABLE comp (a INTEGER, b INTEGER, v TEXT, PRIMARY KEY (a, b))")
con.executemany("INSERT INTO comp VALUES (?,?,?)",
                [(i // 10, i % 10, f"v{i}") for i in range(30)])
con.commit(); con.close()
con = sqlite3.connect(DST)
con.execute("CREATE TABLE big (id INTEGER PRIMARY KEY, name TEXT, amount INTEGER)")
con.execute("CREATE TABLE comp (a INTEGER, b INTEGER, v TEXT, PRIMARY KEY (a, b))")
con.commit(); con.close()
con2 = sqlite3.connect(SRC2)
con2.execute("CREATE TABLE users (id INTEGER PRIMARY KEY, userName TEXT, score INTEGER)")
con2.executemany("INSERT INTO users VALUES (?,?,?)",
                 [(i, f"u{i}", i * 7) for i in range(1, 2001)])
con2.commit(); con2.close()
con = sqlite3.connect(DST2)
con.execute("CREATE TABLE tgt_users (id INTEGER PRIMARY KEY, user_name TEXT, score INTEGER)")
con.commit(); con.close()

sc = connect({"kind": "sqlite", "database": SRC})
dc = connect({"kind": "sqlite", "database": DST})
sc2 = connect({"kind": "sqlite", "database": SRC2})
dc2 = connect({"kind": "sqlite", "database": DST2})
if not ck("T0 连接 SQLite", bool(sc and dc and sc2 and dc2)):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)


def sync(**kw):
    p = {"src_connection_id": sc, "dst_connection_id": dc,
         "src_schema": "main", "dst_schema": "main"}
    p.update(kw)
    return post("/api/sync/data", p)[2]


print("\n[T1] 60,000 行流式全量同步 + 脚本截断")
r = sync(apply=True, tables=["big"], streaming=True, stream_chunk_rows=2000)
cnt = rows(dc, "SELECT COUNT(*), SUM(amount) FROM big")
src_cnt = rows(sc, "SELECT COUNT(*), SUM(amount) FROM big")
script_len = len(r.get("script") or "")
ck("T1 全量插入 60,000 行、COUNT/SUM 一致、streaming=true",
   r.get("ok") is True and r.get("inserts") == N and
   r.get("updates") == 0 and r.get("deletes") == 0 and
   cnt == src_cnt == [[str(N), str(sum(i * 3 for i in range(1, N + 1)))]]
   and r.get("streaming") is True,
   f"ins={r.get('inserts')} cnt={cnt}")
ck("T1.2 脚本超过 4MB 被截断（有界）",
   r.get("script_truncated") is True and script_len <= 4 * 1024 * 1024 + 4096,
   f"truncated={r.get('script_truncated')} len={script_len}")

print("\n[T2] 增量流式同步（1000 更新 / 500 新增 / 500 删除）")
con = sqlite3.connect(SRC)
con.execute("UPDATE big SET amount = amount + 7 WHERE id <= 1000")
con.execute("DELETE FROM big WHERE id > 59500")
con.executemany("INSERT INTO big VALUES (?,?,?)",
                [(i, f"new-{i}", i) for i in range(N + 1, N + 501)])
con.commit(); con.close()
r = post("/api/sync/data", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main",
    "tables": ["big"], "apply": True, "include_deletes": True,
    "streaming": True, "stream_chunk_rows": 1000})[2]
cnt = rows(dc, "SELECT COUNT(*), SUM(amount) FROM big")
src_cnt = rows(sc, "SELECT COUNT(*), SUM(amount) FROM big")
ck("T2 增量计数 1000 更新/500 新增/500 删除且目标一致",
   r.get("ok") is True and r.get("updates") == 1000 and
   r.get("inserts") == 500 and r.get("deletes") == 500 and
   cnt == src_cnt,
   f"i/u/d={r.get('inserts')}/{r.get('updates')}/{r.get('deletes')} cnt={cnt}")

print("\n[T3] 幂等再次同步")
r = sync(apply=True, tables=["big"], include_deletes=True, streaming=True)
ck("T3 再次流式同步 0/0/0",
   r.get("ok") is True and r.get("inserts") == 0 and
   r.get("updates") == 0 and r.get("deletes") == 0,
   f"i/u/d={r.get('inserts')}/{r.get('updates')}/{r.get('deletes')}")

print("\n[T4] 复合主键表回退整表路径")
r = sync(apply=True, tables=["comp"], streaming=True)
cnt = rows(dc, "SELECT COUNT(*) FROM comp")
ck("T4 复合主键表同步 30 行（回退路径）",
   r.get("ok") is True and r.get("inserts") == 30 and cnt == [["30"]],
   f"ins={r.get('inserts')} cnt={cnt}")

print("\n[T5] 智能同步流式（15,000 行 + 二次比对）")
con = sqlite3.connect("/tmp/uvxf_stream_smart_src.db")
con.execute("DROP TABLE IF EXISTS big2")
con.execute("CREATE TABLE big2 (id INTEGER PRIMARY KEY, name TEXT, v INTEGER)")
con.executemany("INSERT INTO big2 VALUES (?,?,?)",
                [(i, f"n{i}", i * 2) for i in range(1, 15001)])
con.commit(); con.close()
try:
    os.unlink("/tmp/uvxf_stream_smart_dst.db")
except FileNotFoundError:
    pass
sqlite3.connect("/tmp/uvxf_stream_smart_dst.db").close()
ss = connect({"kind": "sqlite", "database": "/tmp/uvxf_stream_smart_src.db"})
sd = connect({"kind": "sqlite", "database": "/tmp/uvxf_stream_smart_dst.db"})
r = post("/api/sync/smart", {
    "src_connection_id": ss, "dst_connection_id": sd,
    "src_schema": "main", "dst_schema": "main",
    "apply": True, "verify_after": True, "initial_batch_size": 500,
    "max_batch_size": 2000})[2]
ck("T5 smart 流式同步 15,000 行且二次比对 0 差异",
   r.get("ok") is True and r.get("rows_written") == 15000 and
   r.get("verify_ok") is True and r.get("verify_mismatches") == 0,
   f"written={r.get('rows_written')} verify={r.get('verify_ok')} "
   f"err={r.get('error')}")

print("\n[T6] table_map + auto_column_map + streaming")
r = post("/api/sync/data", {
    "src_connection_id": sc2, "dst_connection_id": dc2,
    "src_schema": "main", "dst_schema": "main",
    "tables": ["users"], "table_map": {"users": "tgt_users"},
    "auto_column_map": True, "streaming": True,
    "apply": True, "verify_list": True})[2]
# 目标表列名 user_name 与源 userName 规范化自动匹配
cnt = rows(dc2, "SELECT COUNT(*), SUM(score) FROM tgt_users")
src_cnt = rows(sc2, "SELECT COUNT(*), SUM(score) FROM users")
ck("T6 table_map + auto_column_map 流式写入 2000 行",
   r.get("ok") is True and r.get("inserts") == 2000 and cnt == src_cnt,
   f"ins={r.get('inserts')} cnt={cnt} err={r.get('error')}")

for c in (sc, dc, sc2, dc2, ss, sd):
    post("/api/disconnect", {"connection_id": c})
for p in (SRC, DST, DST2, SRC2, "/tmp/uvxf_stream_smart_src.db",
          "/tmp/uvxf_stream_smart_dst.db"):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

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
