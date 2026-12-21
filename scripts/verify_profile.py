#!/usr/bin/env python3
"""数据剖析验收（POST /api/profile/table）

判据：
  1. MySQL：对一张有 NULL / 空串 / 重复值 / 唯一值的表做剖析，逐列核对
     rows / non_null / nulls / empty / distinct / unique / min / max / top。
  2. PostgreSQL 与 SQLite 同样能剖析（同一套聚合 SQL，方言差异只在
     LIMIT/TOP/ROWNUM 与标识符引用）。
  3. 列子集（columns）只剖析指定列；不存在的列名 → 整次失败（不静默忽略）。
  4. where 过滤只统计匹配行；sample_limit 限制扫描行数（结果不超过它）。
  5. top_n=0 时不返回 top；top_n 超过上限或类型不对 → 400。
  6. 参数校验：缺 connection_id / table、未知连接、表不存在 → 4xx / ok:false。
  7. Redis / MongoDB → ok:false + code:"unsupported"，不拿空数组冒充成功。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
口令一律打印成 ***。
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
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_profile_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_profile"}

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


def post(path, payload, timeout=90):
    data = json.dumps(payload).encode()
    req = urllib.request.Request(API + path, data=data,
                                 headers={"Content-Type": "application/json"},
                                 method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode()
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        status = e.code
    except Exception as e:
        return 0, str(e), {"ok": False, "error": str(e)}
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return status, raw, body


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def profile(cid, schema, table, **kw):
    payload = {"connection_id": cid, "schema": schema, "table": table}
    payload.update(kw)
    return post("/api/profile/table", payload)


def col_by_name(resp, name):
    for c in resp.get("columns") or []:
        if c.get("name") == name:
            return c
    return None


def setup_mysql():
    c = post("/api/connect", MYSQL)[2]
    if not c.get("ok"):
        return None
    cid = c["connection_id"]
    q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_prof_t")
    q(cid, "CREATE TABLE uvcat_test.uv_prof_t ("
           "id INT PRIMARY KEY, name VARCHAR(32), score INT, note TEXT)")
    rows = [
        "(1,'alice',10,'x')",
        "(2,'alice',20,'x')",
        "(3,'bob',NULL,'')",
        "(4,'carol',30,NULL)",
        "(5,NULL,30,'hello')",
        "(6,'',NULL,NULL)",
    ]
    q(cid, "INSERT INTO uvcat_test.uv_prof_t VALUES " + ",".join(rows))
    return cid


def teardown(cid, sql=None):
    if cid:
        if sql:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("数据剖析验收")
print("=" * 66)

# ---------- P1 MySQL ----------
print("\n[P1] MySQL 剖析")
cid = setup_mysql()
if not check("P1 连接 MySQL 并建夹具", cid is not None):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)

status, raw, r = profile(cid, "uvcat_test", "uv_prof_t", top_n=3)
check("P1 ok:true", status == 200 and r.get("ok") is True, raw[:200])
check("P1 rows=6", r.get("rows") == 6, str(r.get("rows")))
cols = r.get("columns") or []
check("P1 返回全部 4 列（按 ordinal 顺序）",
      [c.get("name") for c in cols] == ["id", "name", "score", "note"],
      str([c.get("name") for c in cols]))
check("P1 带 elapsed_ms", isinstance(r.get("elapsed_ms"), int),
      str(r.get("elapsed_ms")))

c_id = col_by_name(r, "id")
check("P1 id：non_null=6 nulls=0 distinct=6 unique=6",
      c_id and (c_id.get("non_null"), c_id.get("nulls"),
                c_id.get("distinct"), c_id.get("unique")) == (6, 0,6, 6),
      str(c_id))
check("P1 id：is_text=false 且 empty=0",
      c_id and c_id.get("is_text") is False and c_id.get("empty") == 0,
      str(c_id))
check("P1 id：min=1 max=6",
      c_id and c_id.get("min") == "1" and c_id.get("max") == "6", str(c_id))
check("P1 id：top 里每个 id 各出现 1 次",
      c_id is not None and len(c_id.get("top") or []) == 3 and
      all(t.get("count") == 1 for t in c_id.get("top") or []),
      str(c_id and c_id.get("top")))

c_name = col_by_name(r, "name")
check("P1 name：是文本列", c_name and c_name.get("is_text") is True,
      str(c_name))
check("P1 name：non_null=5 nulls=1 empty=1 distinct=4 unique=3",
      c_name and (c_name.get("non_null"), c_name.get("nulls"),
                  c_name.get("empty"), c_name.get("distinct"),
                  c_name.get("unique")) == (5, 1, 1, 4, 3),
      str(c_name))
check("P1 name：min=\"\" max=carol",
      c_name and c_name.get("min") == "" and c_name.get("max") == "carol",
      str(c_name))
check("P1 name：top 第一条是 alice×2",
      c_name and (c_name.get("top") or [{}])[0] ==
      {"value": "alice", "count": 2}, str(c_name and c_name.get("top")))
check("P1 name：top 共 3 条（top_n=3）",
      c_name and len(c_name.get("top") or []) == 3,
      str(len(c_name.get("top") or [])))

c_score = col_by_name(r, "score")
check("P1 score：non_null=4 nulls=2 distinct=3 unique=2",
      c_score and (c_score.get("non_null"), c_score.get("nulls"),
                   c_score.get("distinct"), c_score.get("unique")) == (4, 2, 3, 2),
      str(c_score))
check("P1 score：min=10 max=30",
      c_score and c_score.get("min") == "10" and c_score.get("max") == "30",
      str(c_score))
check("P1 score：top 第一条 30×2",
      c_score and (c_score.get("top") or [{}])[0] ==
      {"value": "30", "count": 2}, str(c_score and c_score.get("top")))

c_note = col_by_name(r, "note")
check("P1 note：non_null=4 nulls=2 empty=1 distinct=3 unique=2",
      c_note and (c_note.get("non_null"), c_note.get("nulls"),
                  c_note.get("empty"), c_note.get("distinct"),
                  c_note.get("unique")) == (4, 2, 1, 3, 2),
      str(c_note))

# ---------- P2 列子集 / 过滤 / 采样 ----------
print("\n[P2] columns / where / sample_limit / top_n")
_, raw, r2 = profile(cid, "uvcat_test", "uv_prof_t", columns=["name", "score"])
check("P2 columns 子集只回指定列",
      r2.get("ok") is True and
      [c.get("name") for c in r2.get("columns") or []] == ["name", "score"],
      raw[:200])
_, raw, r3 = profile(cid, "uvcat_test", "uv_prof_t", columns=["nope"])
check("P2 不存在的列 → ok:false", r3.get("ok") is False and
      "nope" in (r3.get("error") or ""), raw[:200])
_, raw, r4 = profile(cid, "uvcat_test", "uv_prof_t",
                     where="score IS NOT NULL", columns=["id"])
check("P2 where 过滤只统计匹配行（rows=4）",
      r4.get("ok") is True and r4.get("rows") == 4, raw[:200])
c4 = col_by_name(r4, "id")
check("P2 where 后 id distinct=4", c4 and c4.get("distinct") == 4, str(c4))

_, raw, r5 = profile(cid, "uvcat_test", "uv_prof_t", sample_limit=2,
                     columns=["id"])
check("P2 sample_limit=2 → rows≤2（实际 2）",
      r5.get("ok") is True and r5.get("rows") == 2, raw[:200])

_, raw, r6 = profile(cid, "uvcat_test", "uv_prof_t", top_n=0,
                     columns=["name"])
c6 = col_by_name(r6, "name")
check("P2 top_n=0 不返回 top", c6 and c6.get("top") == [], str(c6))

st7, raw7, _ = profile(cid, "uvcat_test", "uv_prof_t", top_n=1001)
check("P2 top_n 超上限 1000 → 400", st7 == 400, raw7[:160])

# ---------- P3 参数校验 ----------
print("\n[P3] 参数校验")
st, raw, r = profile(cid, "uvcat_test", "no_such_table_xyz")
check("P3 表不存在 → ok:false", st in (200, 400) and r.get("ok") is False and
      r.get("error"), raw[:200])
st, raw, r = post("/api/profile/table", {"connection_id": cid})
check("P3 缺 table → 400", st == 400, raw[:160])
st, raw, r = post("/api/profile/table", {"schema": "uvcat_test", "table": "uv_prof_t"})
check("P3 缺 connection_id → 400", st == 400, raw[:160])
st, raw, r = profile("cid-nope", "uvcat_test", "uv_prof_t")
check("P3 未知连接 → 400", st == 400, raw[:160])
st, raw, r = profile(cid, "uvcat_test", "uv_prof_t", columns="name")
check("P3 columns 不是数组 → 400", st == 400, raw[:160])
st, raw, r = profile(cid, "uvcat_test", "uv_prof_t", sample_limit=-1)
check("P3 sample_limit 负数 → 400", st == 400, raw[:160])

teardown(cid, "DROP TABLE IF EXISTS uvcat_test.uv_prof_t")

# ---------- P4 PostgreSQL ----------
print("\n[P4] PostgreSQL 剖析")
pc = post("/api/connect", PG)[2]
if not check("P4 连接 PG", pc.get("ok") is True, str(pc)[:160]):
    pass
else:
    pcid = pc["connection_id"]
    q(pcid, "DROP TABLE IF EXISTS public.uv_prof_t")
    q(pcid, "CREATE TABLE public.uv_prof_t (id INT PRIMARY KEY, name VARCHAR(32), score INT)")
    q(pcid, "INSERT INTO public.uv_prof_t VALUES "
            "(1,'alice',10),(2,'alice',20),(3,'bob',NULL),(4,'carol',30),(5,NULL,30),(6,'',NULL)")
    _, raw, pr = profile(pcid, "public", "uv_prof_t", top_n=3)
    check("P4 PG ok:true rows=6",
          pr.get("ok") is True and pr.get("rows") == 6, raw[:200])
    pn = col_by_name(pr, "name")
    check("P4 PG name：non_null=5 nulls=1 empty=1 distinct=4 unique=3",
          pn and (pn.get("non_null"), pn.get("nulls"), pn.get("empty"),
                  pn.get("distinct"), pn.get("unique")) == (5, 1, 1, 4, 3),
          str(pn))
    ps = col_by_name(pr, "score")
    check("P4 PG score：nulls=2 distinct=3 unique=2",
          ps and (ps.get("nulls"), ps.get("distinct"), ps.get("unique")) ==
          (2, 3, 2), str(ps))
    check("P4 PG name top 第一 alice×2",
          pn and (pn.get("top") or [{}])[0] == {"value": "alice", "count": 2},
          str(pn and pn.get("top")))
    teardown(pcid, "DROP TABLE IF EXISTS public.uv_prof_t")

# ---------- P5 SQLite ----------
print("\n[P5] SQLite 剖析")
sc = post("/api/connect", SQLITE)[2]
if check("P5 连接 SQLite", sc.get("ok") is True, str(sc)[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_prof_t")
    q(scid, "CREATE TABLE uv_prof_t (id INT PRIMARY KEY, name TEXT, score INT)")
    for stmt in (
        "INSERT INTO uv_prof_t VALUES (1,'alice',10)",
        "INSERT INTO uv_prof_t VALUES (2,'alice',20)",
        "INSERT INTO uv_prof_t VALUES (3,'bob',NULL)",
        "INSERT INTO uv_prof_t VALUES (4,'carol',30)",
        "INSERT INTO uv_prof_t VALUES (5,NULL,30)",
        "INSERT INTO uv_prof_t VALUES (6,'',NULL)",
    ):
        q(scid, stmt)
    _, raw, sr = profile(scid, "main", "uv_prof_t", top_n=2)
    check("P5 SQLite ok:true rows=6",
          sr.get("ok") is True and sr.get("rows") == 6, raw[:200])
    sn = col_by_name(sr, "name")
    check("P5 SQLite name：non_null=5 nulls=1 empty=1 distinct=4",
          sn and (sn.get("non_null"), sn.get("nulls"), sn.get("empty"),
                  sn.get("distinct")) == (5, 1, 1, 4), str(sn))
    check("P5 SQLite top 条数=2",
          sn and len(sn.get("top") or []) == 2, str(sn and sn.get("top")))
    teardown(scid, "DROP TABLE IF EXISTS uv_prof_t")

# ---------- P5b SQL Server / Oracle（ODBC 后端）----------
print("\n[P5b] SQL Server / Oracle（ODBC 后端）")
ODBC_CASES = [
    ("sqlserver", {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                   "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"),
                   "database": "master"}, "dbo", "uv_prof_t"),
    ("oracle", {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
                "database": "ORCLPDB"}, "SYSTEM", "UV_PROF_T"),
]
for name, spec, schema, tbl in ODBC_CASES:
    c = post("/api/connect", spec)[2]
    if not c.get("ok"):
        print(f"  [SKIP] P5b 连接 {name}（容器未启动）")
        continue
    cid = c["connection_id"]
    q(cid, f"DROP TABLE {schema}.{tbl}")
    r = q(cid, f"CREATE TABLE {schema}.{tbl} "
               "(id INT PRIMARY KEY, name VARCHAR(32), score INT)")
    if not check(f"P5b 建表 {name}", r.get("ok") is True, str(r)[:120]):
        teardown(cid)
        continue
    for stmt in (
        f"INSERT INTO {schema}.{tbl} VALUES (1,'alice',10)",
        f"INSERT INTO {schema}.{tbl} VALUES (2,'alice',20)",
        f"INSERT INTO {schema}.{tbl} VALUES (3,'bob',NULL)",
    ):
        q(cid, stmt)
    _, raw, pr = profile(cid, schema, tbl, top_n=2)
    check(f"P5b {name} profile ok:true rows=3",
          pr.get("ok") is True and pr.get("rows") == 3, raw[:200])
    if pr.get("ok"):
        nn = col_by_name(pr, "name") or col_by_name(pr, "NAME")
        check(f"P5b {name} name distinct=2 unique=1 top alice×2",
              nn and (nn.get("distinct"), nn.get("unique")) == (2, 1) and
              (nn.get("top") or [{}])[0] == {"value": "alice", "count": 2},
              str(nn))
    q(cid, f"DROP TABLE {schema}.{tbl}")
    teardown(cid)

# ---------- P6 非 SQL 后端 ----------
print("\n[P6] Redis / MongoDB → unsupported")
for name, spec in (("redis", REDIS), ("mongodb", MONGO)):
    c = post("/api/connect", spec)[2]
    if not (c.get("ok") is True):
        print(f"  [SKIP] P6 连接 {name}（服务未启动）")
        continue
    check(f"P6 连接 {name}", True)
    st, raw, r = profile(c["connection_id"], "s", "t")
    check(f"P6 {name} → ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    check(f"P6 {name} 不返回空 columns 冒充成功",
          "columns" not in r, str(sorted(r.keys())))
    teardown(c["connection_id"])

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
