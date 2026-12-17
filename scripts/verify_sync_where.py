#!/usr/bin/env python3
"""数据同步 / 传输 where 过滤条件验收

覆盖：
  /api/sync/data 的 where：只比较/同步满足条件的行（新增、更新、include_deletes）；
  /api/transfer 的 where：跨连接搬库时只搬满足条件的行；
  where 含分号 → 400（避免多语句注入）。
"""
import json
import os
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SRC_DB = "/tmp/uvcat_where_src.db"
DST_DB = "/tmp/uvcat_where_dst.db"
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
print("数据同步 / 传输 where 过滤验收")
print("=" * 66)
for p in (SRC_DB, DST_DB):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

sc = post("/api/connect", {"kind": "sqlite", "database": SRC_DB})[2]
dc = post("/api/connect", {"kind": "sqlite", "database": DST_DB})[2]
if not check("S0 连接源/目标 SQLite",
             sc.get("ok") is True and dc.get("ok") is True,
             f"{sc} {dc}"):
    print("PASS 0  FAIL 1")
    sys.exit(1)
sid, did = sc["connection_id"], dc["connection_id"]
for c in (sid, did):
    q(c, "CREATE TABLE t (id INTEGER PRIMARY KEY, grp TEXT, amount INTEGER)")
q(sid, "INSERT INTO t VALUES (1,'a',10),(2,'a',20),(3,'b',30)")

# 1. 仅同步 amount >= 20
st, raw, r = sync_data(sid, did, tables=["t"], where="amount >= 20")
trows = rows(did, "SELECT id, grp, amount FROM t ORDER BY id")
check("W1 sync_data where 只同步满足条件的行（id2,id3）",
      st == 200 and r.get("ok") is True and
      trows == [["2", "a", "20"], ["3", "b", "30"]],
      raw[:220] + " " + str(trows))
check("W1 同步结果计数 inserts=2",
      r.get("inserts") == 2, str({k: r.get(k) for k in ("inserts", "updates", "deletes")}))

# 2. 源 id2 值变化，过滤条件下更新
q(sid, "UPDATE t SET amount = 25 WHERE id = 2")
st, raw, r = sync_data(sid, did, tables=["t"], where="amount >= 20")
trows = rows(did, "SELECT id, amount FROM t ORDER BY id")
check("W2 sync_data where 更新满足条件的行（id2→25）",
      r.get("ok") is True and r.get("updates") == 1 and
      trows == [["2", "25"], ["3", "30"]],
      raw[:220] + " " + str(trows))

# 3. include_deletes + where：只删除满足过滤条件的目标多余行
q(sid, "DELETE FROM t WHERE id = 3")
st, raw, r = sync_data(sid, did, tables=["t"], where="amount >= 20",
                       include_deletes=True)
trows = rows(did, "SELECT id, amount FROM t ORDER BY id")
check("W3 where + include_deletes：只删除满足条件的多余行（删 id3，保留 id2）",
      r.get("ok") is True and r.get("deletes") == 1 and
      trows == [["2", "25"]], raw[:220] + " " + str(trows))
check("W3 不满足条件的源行（id1=10）未被同步",
      rows(did, "SELECT COUNT(*) FROM t WHERE id=1") == [["0"]],
      str(rows(did, "SELECT COUNT(*) FROM t WHERE id=1")))

# 4. transfer where
q(did, "DELETE FROM t")
st, raw, r = transfer(sid, did, tables=["t"], where="amount >= 20")
trows = rows(did, "SELECT id, grp, amount FROM t ORDER BY id")
check("W4 transfer where 只搬满足条件的行（id2）",
      st == 200 and r.get("ok") is True and trows == [["2", "a", "25"]],
      raw[:260] + " " + str(trows))

# 5. 分号注入拒绝
st, raw, r = sync_data(sid, did, tables=["t"], where="id >= 1; DROP TABLE t")
check("W5 sync_data where 含分号 → 400", st == 400, raw[:180])
st, raw, r = transfer(sid, did, tables=["t"], where="id >= 1; DROP TABLE t")
check("W5 transfer where 含分号 → 400", st == 400, raw[:180])
check("W5 表仍存在", q(did, "SELECT COUNT(*) FROM t").get("ok") is True)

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
