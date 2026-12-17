#!/usr/bin/env python3
"""批量行编辑验收（事务内多操作 / preview）

接口：POST /api/edit/batch
  {connection_id, preview?:false, use_transaction?:true,
   actions:[
     {op:"update_cell", schema, table, column, value?, is_null?, key_columns, key_values, force?},
     {op:"insert_row", schema, table, columns:[...], values:[...] | values:{col:val}, preview?},
     {op:"delete_row", schema, table, key_columns, key_values, force?}
   ]}

覆盖：
  - preview：回每个操作的 sql/params，不写库；
  - apply：MySQL 事务内 update + insert + delete 全部生效；
  - 任一操作失败（如重复主键）→ 整批回滚，先前操作不落库；
  - 无事务（use_transaction=false）时逐条执行，失败前成功保留；
  - PG 同样支持；校验（空 actions、未知 op、缺字段）。
"""
from verify_creds import cred as _vc
import json
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], PG["password"]]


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


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def rows(cid, sql):
    r = q(cid, sql)
    return r.get("rows") if r.get("ok") else None


def batch(cid, actions, **kw):
    p = {"connection_id": cid, "actions": actions}
    p.update(kw)
    return post("/api/edit/batch", p)


print("=" * 66)
print("批量行编辑（事务 / preview）验收")
print("=" * 66)

st, raw, mc = post("/api/connect", MYSQL)
if not check("M0 连接 MySQL", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
S, T = "uvcat_test", "uv_batch_t"
q(cid, f"DROP TABLE IF EXISTS {S}.{T}")
q(cid, f"CREATE TABLE {S}.{T} (id INT PRIMARY KEY, name VARCHAR(32), note VARCHAR(32))")
q(cid, f"INSERT INTO {S}.{T} VALUES (1,'Alice','a'),(2,'Bob','b')")

ACTIONS = [
    {"op": "update_cell", "schema": S, "table": T, "column": "name",
     "value": "Alice2", "key_columns": ["id"], "key_values": ["1"]},
    {"op": "insert_row", "schema": S, "table": T,
     "columns": ["id", "name", "note"], "values": ["3", "Carol", None]},
    {"op": "delete_row", "schema": S, "table": T,
     "key_columns": ["id"], "key_values": ["2"]},
]

st, raw, r = batch(cid, ACTIONS, preview=True)
steps = r.get("steps", [])
check("B1 preview ok + 3 steps 各带 sql",
      st == 200 and r.get("ok") is True and r.get("preview") is True and
      len(steps) == 3 and all(s.get("sql") for s in steps) and
      steps[0].get("sql", "").startswith("UPDATE `uvcat_test`.`uv_batch_t`") and
      steps[1].get("sql", "").startswith("INSERT INTO `uvcat_test`.`uv_batch_t`") and
      steps[2].get("sql", "").startswith("DELETE FROM `uvcat_test`.`uv_batch_t`"),
      raw[:360])
db = rows(cid, f"SELECT id, name, ISNULL(note) FROM {S}.{T} ORDER BY id")
check("B1 preview 不改库", db == [["1", "Alice", "0"], ["2", "Bob", "0"]], str(db))

st, raw, r = batch(cid, ACTIONS)
db = rows(cid, f"SELECT id, name, ISNULL(note) FROM {S}.{T} ORDER BY id")
check("B2 事务批量执行：update+insert+delete 生效",
      st == 200 and r.get("ok") is True and r.get("applied") is True and
      db == [["1", "Alice2", "0"], ["3", "Carol", "1"]],
      raw[:260] + " " + str(db))

# 失败回滚：update 生效后 insert 重复主键
FAIL_ACTIONS = [
    {"op": "update_cell", "schema": S, "table": T, "column": "name",
     "value": "ROLLBACK_ME", "key_columns": ["id"], "key_values": ["1"]},
    {"op": "insert_row", "schema": S, "table": T,
     "columns": ["id", "name"], "values": ["1", "Dup"]},
]
st, raw, r = batch(cid, FAIL_ACTIONS)
db = rows(cid, f"SELECT name FROM {S}.{T} WHERE id=1")
check("B3 批量失败 → 整批回滚，id1 仍为 Alice2",
      st == 200 and r.get("ok") is False and r.get("rolled_back") is True and
      db == [["Alice2"]], raw[:300] + " " + str(db))

# 无事务模式：第一句成功保留，第二句失败
st, raw, r = batch(cid, FAIL_ACTIONS, use_transaction=False)
db = rows(cid, f"SELECT name FROM {S}.{T} WHERE id=1")
check("B4 use_transaction=false：失败前已执行的 update 保留",
      r.get("ok") is False and db == [["ROLLBACK_ME"]],
      raw[:260] + " " + str(db))

# insert 用 values 对象
st, raw, r = batch(cid, [
    {"op": "insert_row", "schema": S, "table": T,
     "values": {"id": "4", "name": "Dave", "note": "d"}}])
check("B5 insert_row values 对象形式",
      r.get("ok") is True and
      rows(cid, f"SELECT name, note FROM {S}.{T} WHERE id=4") == [["Dave", "d"]],
      raw[:220])

# 校验
st, raw, r = batch(cid, [])
check("B6 空 actions → 400", st == 400, raw[:160])
st, raw, r = batch(cid, [{"op": "bogus", "schema": S, "table": T}])
check("B6 未知 op → 400", st == 400, raw[:160])
st, raw, r = batch(cid, [{"op": "delete_row", "schema": S, "table": T,
                          "force": False}], preview=True)
check("B6 缺定位键 → step ok:false 且整体 ok:false",
      st == 200 and r.get("ok") is False and
      r.get("steps") and r["steps"][0].get("ok") is False, raw[:220])

st, raw, r = batch(cid, ACTIONS)
teardown = post("/api/disconnect", {"connection_id": cid})

# PG
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    q(pcid, "DROP TABLE IF EXISTS public.uv_batch_pg")
    q(pcid, "CREATE TABLE public.uv_batch_pg (id int PRIMARY KEY, name text)")
    q(pcid, "INSERT INTO public.uv_batch_pg VALUES (1,'A')")
    st, raw, r = batch(pcid, [
        {"op": "update_cell", "schema": "public", "table": "uv_batch_pg",
         "column": "name", "value": "A2", "key_columns": ["id"],
         "key_values": ["1"]},
        {"op": "insert_row", "schema": "public", "table": "uv_batch_pg",
         "columns": ["id", "name"], "values": ["2", "B"]},
    ])
    db = rows(pcid, "SELECT id, name FROM public.uv_batch_pg ORDER BY id")
    check("P1 PG 事务批量 edit",
          r.get("ok") is True and db == [["1", "A2"], ["2", "B"]],
          raw[:240] + " " + str(db))
    q(pcid, "DROP TABLE IF EXISTS public.uv_batch_pg")
    post("/api/disconnect", {"connection_id": pcid})

# 清理 MySQL
st, raw, mc2 = post("/api/connect", MYSQL)
q(mc2["connection_id"], f"DROP TABLE IF EXISTS {S}.{T}")
post("/api/disconnect", {"connection_id": mc2["connection_id"]})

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
