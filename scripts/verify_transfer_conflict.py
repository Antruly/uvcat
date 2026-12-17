#!/usr/bin/env python3
"""传输冲突策略（insert/skip/upsert/replace）与内容级抽样校验验收

覆盖：
  C1 insert：默认策略，目标主键冲突报错
  C2 skip：跳过已存在主键，保留目标原值，统计 rows_skipped
  C3 upsert：已存在主键更新、不存在插入，统计 rows_inserted/rows_updated
  C4 replace：已存在先删后插，统计 rows_inserted/rows_updated
  C5 内容级校验（verify_content）：upsert/replace 后抽样逐列比对通过；
     目标残留不一致（skip 未覆盖）时报告 content_mismatches 并失败
  C6 参数校验：非法 conflict 拒绝；MySQL→PostgreSQL 跨引擎 upsert + 内容校验
"""
from verify_creds import cred as _vc
import json
import os
import sqlite3
import sys
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SRC = "/tmp/uvxf_cf_src.db"
DST = "/tmp/uvxf_cf_dst.db"
MYSQL_ROOT_PW = _vc("UVDB_MYSQL_ROOT_PASS")
PG_PW = _vc("UVCAT_PG_PASSWORD")
PASS, FAIL = [], []


def post(path, payload=None, timeout=180):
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


def reset_dst(con):
    con.execute("DROP TABLE IF EXISTS items")
    con.execute("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT, qty INTEGER)")
    con.executemany("INSERT INTO items VALUES (?,?,?)",
                    [(i, f"old-{i}", i * 100) for i in range(3, 8)])
    con.commit()


print("=" * 70)
print("传输冲突策略与内容级抽样校验验收")
print("=" * 70)
for p in (SRC, DST):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass
con = sqlite3.connect(SRC)
con.execute("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT, qty INTEGER)")
con.executemany("INSERT INTO items VALUES (?,?,?)",
                [(i, f"src-{i}", i * 10) for i in range(1, 6)])
con.commit(); con.close()
sqlite3.connect(DST).close()

sc = connect({"kind": "sqlite", "database": SRC})
dc = connect({"kind": "sqlite", "database": DST})
if not ck("C0 连接源/目标 SQLite", bool(sc and dc)):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)


def apply_via_template(conflict, verify_content=False, truncate=False, **kw):
    body = {
        "src_connection_id": sc, "dst_connection_id": dc,
        "src_schema": "main", "dst_schema": "main",
        "tables": ["items"], "conflict": conflict,
        "verify_content": verify_content, "verify_sample_rows": 10,
        "apply": True, "truncate": truncate, "verify": True}
    body.update(kw)
    return post("/api/transfer/apply", body)[2]


print("\n[C1] insert 默认策略：主键冲突报错")
con = sqlite3.connect(DST); reset_dst(con); con.close()
r = apply_via_template("insert")
c1cnt = rows(dc, "SELECT COUNT(*) FROM items")
ck("C1 目标已有主键 → 插入失败并报告 failures",
   r.get("ok") is False and bool(r.get("failures")) and
   c1cnt == [["5"]],
   f"ok={r.get('ok')} cnt={c1cnt} failures={str(r.get('failures'))[:120]}")

print("\n[C2] skip：跳过已存在主键")
con = sqlite3.connect(DST); reset_dst(con); con.close()
r = apply_via_template("skip")
vals = rows(dc, "SELECT id,name FROM items WHERE id IN (1,2,3) ORDER BY id")
ck("C2 新增 1/2，跳过 3/4/5 并保留原值",
   r.get("ok") is True and r.get("rows_inserted") == 2 and
   r.get("rows_skipped") == 3 and r.get("rows_updated") == 0 and
   vals == [["1", "src-1"], ["2", "src-2"], ["3", "old-3"]] and
   rows(dc, "SELECT COUNT(*) FROM items") == [["7"]],
   f"ins={r.get('rows_inserted')} skip={r.get('rows_skipped')} vals={vals}")

print("\n[C3] upsert：存在更新，不存在插入；内容校验通过")
con = sqlite3.connect(DST); reset_dst(con); con.close()
r = apply_via_template("upsert", verify_content=True)
t = (r.get("tables") or [{}])[0]
vals = rows(dc, "SELECT id,name,qty FROM items WHERE id BETWEEN 1 AND 5 ORDER BY id")
ck("C3 更新 3/4/5、新增 1/2，目标 1..5 与源一致，内容校验 PASS",
   r.get("ok") is True and r.get("rows_inserted") == 2 and
   r.get("rows_updated") == 3 and r.get("rows_skipped") == 0 and
   vals == [[str(i), f"src-{i}", str(i * 10)] for i in range(1, 6)] and
   t.get("content_verified") is True and
   t.get("content_rows_checked") == 5 and
   t.get("content_mismatches") == 0 and
   rows(dc, "SELECT COUNT(*) FROM items") == [["7"]],
   f"i/u={r.get('rows_inserted')}/{r.get('rows_updated')} "
   f"cv={t.get('content_verified')}/{t.get('content_rows_checked')} vals={vals}")

print("\n[C4] replace：已存在先删后插；内容校验通过")
con = sqlite3.connect(DST); reset_dst(con); con.close()
r = apply_via_template("replace", verify_content=True)
t = (r.get("tables") or [{}])[0]
vals = rows(dc, "SELECT id,name FROM items WHERE id BETWEEN 1 AND 5 ORDER BY id")
ck("C4 替换 3/4/5 并新增 1/2，内容校验 PASS",
   r.get("ok") is True and r.get("rows_inserted") == 2 and
   r.get("rows_updated") == 3 and
   vals == [[str(i), f"src-{i}"] for i in range(1, 6)] and
   t.get("content_verified") is True and t.get("content_mismatches") == 0,
   f"i/u={r.get('rows_inserted')}/{r.get('rows_updated')} "
   f"cv={t.get('content_verified')} vals={vals}")

print("\n[C5] 内容级校验发现差异")
con = sqlite3.connect(DST); reset_dst(con); con.close()
# 篡改目标 id=5 的值，用 skip 不覆盖 → 内容校验应检出
con = sqlite3.connect(DST)
con.execute("UPDATE items SET qty=999 WHERE id=5")
con.commit(); con.close()
r = apply_via_template("skip", verify_content=True)
t = (r.get("tables") or [{}])[0]
ck("C5 目标残留不一致 → content_mismatches>0 且传输判失败",
   r.get("ok") is False and t.get("ok") is False and
   t.get("code") == "verify_content_failed" and
   t.get("content_verified") is False and
   t.get("content_mismatches", 0) >= 1 and
   "不一致" in (t.get("content_detail") or ""),
   f"code={t.get('code')} mism={t.get('content_mismatches')} "
   f"detail={(t.get('content_detail') or '')[:80]}")

print("\n[C6] 参数校验与 MySQL→PostgreSQL 跨引擎 upsert+内容校验")
st, raw, r = post("/api/transfer/template", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main", "tables": ["items"],
    "conflict": "bogus"})
ck("C6.1 非法 conflict 被拒绝（400）",
   st == 400 and r.get("ok") is False, f"st={st} {str(r)[:100]}")
st, raw, r = post("/api/transfer/template", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main", "tables": ["items"],
    "conflict": "upsert", "verify_content": True})
tpl = r.get("template") or {}
ck("C6.2 模板回显 conflict / verify_content",
   r.get("ok") is True and tpl.get("conflict") == "upsert" and
   tpl.get("verify_content") is True and tpl.get("verify_sample_rows") == 20)

mc = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root", "password": MYSQL_ROOT_PW, "database": "mysql"})
pgc = connect({"kind": "postgres", "host": "127.0.0.1", "port": 5432,
               "user": "dev", "password": PG_PW, "database": "uvcat_pg"})
if mc and pgc:
    sdb = "uvxf_cf_src"
    pschema = "uvxf_cf_dst"
    q(mc, f"DROP DATABASE IF EXISTS `{sdb}`")
    q(mc, f"CREATE DATABASE `{sdb}` CHARACTER SET utf8mb4")
    q(mc, f"""CREATE TABLE `{sdb}`.xitems (id BIGINT PRIMARY KEY,
      name VARCHAR(32), price DECIMAL(10,2), born DATE,
      created_at DATETIME, meta JSON) ENGINE=InnoDB""")
    q(mc, f"INSERT INTO `{sdb}`.xitems VALUES "
          f"(1,'甲',12.50,'1991-02-11','2025-01-02 03:04:05','{{\"a\": 1, \"b\": [2,3]}}'),"
          f"(2,'乙',20.00,'1992-03-12','2025-02-03 04:05:06','{{\"x\": true}}')")
    q(pgc, f'DROP SCHEMA IF EXISTS "{pschema}" CASCADE')
    q(pgc, f'CREATE SCHEMA "{pschema}"')
    q(pgc, f'''CREATE TABLE "{pschema}".xitems (id BIGINT PRIMARY KEY,
      name VARCHAR(32), price NUMERIC(10,2), born DATE,
      created_at TIMESTAMP, meta JSONB)''')
    q(pgc, f'''INSERT INTO "{pschema}".xitems VALUES
      (1,'旧',99.90,'2000-01-01','2000-01-01 00:00:00','{{"old": 1}}')''')
    smc = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                   "user": "root", "password": MYSQL_ROOT_PW, "database": sdb})
    dpc = connect({"kind": "postgres", "host": "127.0.0.1", "port": 5432,
                   "user": "dev", "password": PG_PW, "database": "uvcat_pg"})
    r = post("/api/transfer/apply", {
        "src_connection_id": smc, "dst_connection_id": dpc,
        "src_schema": sdb, "dst_schema": pschema,
        "tables": ["xitems"], "conflict": "upsert",
        "verify": True, "verify_content": True, "apply": True})[2]
    t = (r.get("tables") or [{}])[0]
    cnt = rows(dpc, f'SELECT COUNT(*) FROM "{pschema}".xitems')
    ck("C6.3 MySQL→PG upsert：1 更新 + 1 新增，内容抽样校验通过",
       r.get("ok") is True and r.get("rows_updated") == 1 and
       r.get("rows_inserted") == 1 and cnt == [["2"]] and
       t.get("content_verified") is True and
       t.get("content_rows_checked") == 2 and
       t.get("content_mismatches") == 0,
       f"i/u={r.get('rows_inserted')}/{r.get('rows_updated')} "
       f"cv={t.get('content_verified')} detail={t.get('content_detail')}")
    q(mc, f"DROP DATABASE IF EXISTS `{sdb}`")
    q(pgc, f'DROP SCHEMA IF EXISTS "{pschema}" CASCADE')
    for c in (smc, dpc):
        post("/api/disconnect", {"connection_id": c})
else:
    print("  [SKIP] MySQL/PG 不可连接")

for c in (sc, dc, mc, pgc):
    if c:
        post("/api/disconnect", {"connection_id": c})
for p in (SRC, DST):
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
