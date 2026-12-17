#!/usr/bin/env python3
"""数据同步 / 传输列映射（column_map）验收

覆盖：
  /api/sync/data 与 /api/transfer 的 column_map {源列:目标列}：
  同表不同列名时 INSERT/UPDATE 写入目标列；更新已有行；目标列缺失时告警跳过；
  非法 column_map 400。
"""
import json
import os
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SRC_DB = "/tmp/uvcat_cmap_src.db"
DST_DB = "/tmp/uvcat_cmap_dst.db"
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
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


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def rows(cid, sql):
    r = q(cid, sql)
    return r.get("rows") if r.get("ok") else None


def sync_data(src, dst, **kw):
    p = {"src_connection_id": src, "dst_connection_id": dst,
         "src_schema": "main", "dst_schema": "main", "apply": True}
    p.update(kw)
    return post("/api/sync/data", p)


def transfer(src, dst, **kw):
    p = {"src_connection_id": src, "dst_connection_id": dst,
         "src_schema": "main", "dst_schema": "main", "apply": True,
         "structure": False, "data": True}
    p.update(kw)
    return post("/api/transfer", p)


print("=" * 66)
print("数据同步 / 传输列映射验收")
print("=" * 66)
for p in (SRC_DB, DST_DB):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

sc = post("/api/connect", {"kind": "sqlite", "database": SRC_DB})[2]
dc = post("/api/connect", {"kind": "sqlite", "database": DST_DB})[2]
if not check("C0 连接源/目标 SQLite",
             sc.get("ok") is True and dc.get("ok") is True, f"{sc} {dc}"):
    print("PASS 0  FAIL 1")
    sys.exit(1)
sid, did = sc["connection_id"], dc["connection_id"]
q(sid, "CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT, amount INTEGER)")
q(did, "CREATE TABLE t (id INTEGER PRIMARY KEY, full_name TEXT, total INTEGER)")
q(sid, "INSERT INTO t VALUES (1,'Alice',100),(2,'Bob',200)")

CMAP = {"name": "full_name", "amount": "total"}
# 1. sync_data 插入按映射写入
st, raw, r = sync_data(sid, did, tables=["t"], column_map=CMAP)
db = rows(did, "SELECT id, full_name, total FROM t ORDER BY id")
check("C1 sync_data column_map 映射插入",
      st == 200 and r.get("ok") is True and r.get("inserts") == 2 and
      db == [["1", "Alice", "100"], ["2", "Bob", "200"]],
      raw[:240] + " " + str(db))
check("C1 目标原列名表中无数据（确认写到了映射列）",
      rows(did, "SELECT COUNT(*) FROM t WHERE full_name IS NOT NULL") == [["2"]])

# 2. 源变化 → 同步按映射更新目标列
q(sid, "UPDATE t SET name='Alice2', amount=150 WHERE id=1")
st, raw, r = sync_data(sid, did, tables=["t"], column_map=CMAP)
db = rows(did, "SELECT id, full_name, total FROM t ORDER BY id")
check("C2 sync_data column_map 更新",
      r.get("ok") is True and r.get("updates") == 1 and
      db == [["1", "Alice2", "150"], ["2", "Bob", "200"]],
      raw[:240] + " " + str(db))

# 3. transfer 同样支持 column_map
q(did, "DELETE FROM t")
st, raw, r = transfer(sid, did, tables=["t"], column_map=CMAP)
db = rows(did, "SELECT id, full_name, total FROM t ORDER BY id")
check("C3 transfer column_map 映射复制",
      st == 200 and r.get("ok") is True and
      db == [["1", "Alice2", "150"], ["2", "Bob", "200"]],
      raw[:260] + " " + str(db))

# 4. 目标列不存在 → 跳过并给 warning，不写入
q(did, "DELETE FROM t")
st, raw, r = sync_data(sid, did, tables=["t"],
                       column_map={"name": "no_such_target_col",
                                   "amount": "total"})
cnt = rows(did, "SELECT COUNT(*) FROM t")
warns = " ".join(r.get("warnings", []))
check("C4 column_map 指向不存在目标列 → 跳过并告警",
      cnt == [["0"]] and "目标列不存在" in warns,
      raw[:260] + " " + str(cnt))

# 5. 非法 column_map
st, raw, r = sync_data(sid, did, tables=["t"], column_map="bad")
check("C5 column_map 非对象 → 400", st == 400, raw[:180])
st, raw, r = sync_data(sid, did, tables=["t"], column_map={"name": 123})
check("C5 column_map 值非字符串 → 400", st == 400, raw[:180])

post("/api/disconnect", {"connection_id": sid})
post("/api/disconnect", {"connection_id": did})
for p in (SRC_DB, DST_DB):
    try:
        os.unlink(p)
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
