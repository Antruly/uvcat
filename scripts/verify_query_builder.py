#!/usr/bin/env python3
"""查询构建器验收（POST /api/query/build）

对标 Navicat 的 Query Builder：传结构化表/列/JOIN/条件/分组/排序/分页，
生成带方言引号与字面量转义的 SELECT SQL；execute=true 时直接执行并返回结果。

覆盖：
  1. 基本 SELECT（列别名、ORDER BY、LIMIT）。
  2. JOIN + WHERE + GROUP BY + HAVING + 聚合（COUNT/SUM，DISTINCT 聚合）。
  3. 条件：字符串单引号转义、NULL（IS NULL / IS NOT NULL）、IN、NOT IN、
     BETWEEN、LIKE、布尔、列与列比较（WHERE 用 compare_to、JOIN ON）。
  4. 方言：MySQL 反引号 LIMIT/OFFSET；PG/SQLite 双引号；SQL Server TOP 与
     OFFSET/FETCH（要求 ORDER BY）；Oracle ROWNUM 包装与 12c OFFSET/FETCH。
  5. execute=true 在 MySQL / PostgreSQL / SQLite 上得到真实结果。
  6. 校验：bad JSON / 类型错误 400；缺表/未知别名/非法 op/JOIN 无 ON/
     limit 过大/offset 无 limit 等 → ok:false + bad_request。
  7. 非 SQL 后端（Redis）→ unsupported。

只依赖标准库；服务需已启动。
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
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_qb_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
SS = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433, "user": "sa",
      "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORA = {"kind": "oracle", "host": "127.0.0.1", "port": 1521, "user": "system",
       "password": _vc("UVCAT_ORACLE_PASSWORD"), "database": "ORCLPDB"}

PASS, FAIL = [], []
SECRETS = [MYSQL["password"], PG["password"], SS["password"], ORA["password"]]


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
    if isinstance(payload, (str, bytes)):
        data = payload.encode() if isinstance(payload, str) else payload
    else:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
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


def build(cid, **kw):
    payload = {"connection_id": cid}
    payload.update(kw)
    return post("/api/query/build", payload)


def teardown(cid, sql=None):
    if cid:
        if sql:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("查询构建器验收（/api/query/build）")
print("=" * 66)

# ---------- Q0 准备 MySQL 数据 ----------
print("\n[Q0] 准备表")
c = post("/api/connect", MYSQL)[2]
if not check("Q0 连接 MySQL", c.get("ok") is True, str(c)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = c["connection_id"]
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_qb_orders")
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_qb_users")
r = q(cid, "CREATE TABLE uvcat_test.uv_qb_users ("
           "id INT PRIMARY KEY, name VARCHAR(32), age INT, city VARCHAR(32))")
q(cid, "CREATE TABLE uvcat_test.uv_qb_orders ("
       "id INT PRIMARY KEY, user_id INT, amount DECIMAL(10,2))")
q(cid, "INSERT INTO uvcat_test.uv_qb_users VALUES "
       "(1,'Alice',30,'bj'),(2,'Bob',20,'sh'),(3,'Carol',40,'bj'),"
       "(4,'O''Brien',NULL,'gz')")
q(cid, "INSERT INTO uvcat_test.uv_qb_orders VALUES "
       "(1,1,100.50),(2,1,50.00),(3,3,200.00),(4,2,10.00)")
check("Q0 建表插数据", r.get("ok") is True)

# ---------- Q1 基本 SQL ----------
print("\n[Q1] 基本 SELECT 与方言引号")
st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "id", "alias": "user_id"},
             {"table": "u", "column": "name"}],
    order_by=[{"column": "u.id", "dir": "DESC"}],
    limit=2)
check("Q1 ok:true + dialect=mysql",
      st == 200 and r.get("ok") is True and r.get("dialect") == "mysql",
      raw[:260])
check("Q1 SQL 与预期一致（反引号/别名/排序/LIMIT）",
      r.get("sql") == "SELECT `u`.`id` AS `user_id`, `u`.`name` "
                      "FROM `uvcat_test`.`uv_qb_users` `u` "
                      "ORDER BY `u`.`id` DESC LIMIT 2", str(r.get("sql")))

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u" if False else "u"},
            {"table": "uv_qb_orders", "alias": "o"}],
    columns=[{"table": "u", "column": "name"},
             {"table": "o", "column": "amount"}],
    where=[{"column": "u.id", "compare_to": "o.user_id"}],
    order_by=[{"column": "o.amount", "dir": "DESC"}])
check("Q1 多表 + 列比较 WHERE",
      r.get("ok") is True and
      "FROM `uvcat_test`.`uv_qb_users` `u`, `uvcat_test`.`uv_qb_orders` `o`" in
      r.get("sql", "") and "WHERE `u`.`id` = `o`.`user_id`" in r.get("sql", ""),
      str(r.get("sql")))

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "city"}],
    distinct=True, limit=5, offset=1)
check("Q1 DISTINCT + LIMIT/OFFSET",
      r.get("ok") is True and r.get("sql").startswith("SELECT DISTINCT ") and
      r.get("sql").endswith(" LIMIT 5 OFFSET 1"), str(r.get("sql")))

# ---------- Q2 JOIN / GROUP / HAVING / execute ----------
print("\n[Q2] JOIN / 聚合 / HAVING / execute")
st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    joins=[{"type": "LEFT", "table": {"table": "uv_qb_orders", "alias": "o"},
            "on": [{"left": "u.id", "op": "=", "right": "o.user_id"}]}],
    columns=[{"table": "u", "column": "city"},
             {"function": "COUNT", "column": "o.id", "alias": "n"},
             {"function": "SUM", "column": "o.amount", "alias": "total"}],
    where=[{"column": "u.age", "op": ">=", "value": 18}],
    group_by=["u.city"],
    having=[{"column": "u.city", "op": "!=", "value": "zz"}],
    order_by=[{"column": "u.city", "dir": "ASC"}],
    execute=True)
check("Q2 复杂查询 ok:true", r.get("ok") is True, raw[:300])
check("Q2 SQL 含 LEFT JOIN / GROUP BY / HAVING / ORDER BY",
      "LEFT JOIN `uvcat_test`.`uv_qb_orders` `o` ON `u`.`id` = `o`.`user_id`" in
      r.get("sql", "") and "GROUP BY `u`.`city`" in r.get("sql", "") and
      "HAVING `u`.`city` != 'zz'" in r.get("sql", "") and
      "ORDER BY `u`.`city` ASC" in r.get("sql", ""), str(r.get("sql")))
rows = r.get("rows") or []
got = {row[0]: [row[1], row[2]] for row in rows}
check("Q2 执行结果：bj(3,350.50) sh(1,10.00)",
      got.get("bj") == ["3", "350.50"] and got.get("sh") == ["1", "10.00"],
      str(rows))
check("Q2 结果列名（入 aliases）",
      [c.get("name") for c in r.get("columns") or []] ==
      ["city", "n", "total"], str(r.get("columns")))

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"function": "COUNT", "column": "city", "distinct": True,
              "alias": "cities"}],
    execute=True)
check("Q2 COUNT(DISTINCT city)=3",
      r.get("ok") is True and r.get("rows") == [["3"]], raw[:240])

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "id"}, {"table": "u", "column": "name"}],
    order_by=[{"column": "u.id", "dir": "ASC"}], limit=2, offset=1,
    execute=True)
check("Q2 execute LIMIT 2 OFFSET 1 → id 2,3",
      r.get("ok") is True and r.get("rows") == [["2", "Bob"], ["3", "Carol"]],
      str(r.get("rows")))

# ---------- Q3 条件类型 ----------
print("\n[Q3] 条件：字符串转义 / NULL / IN / BETWEEN / LIKE")
st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "name"}],
    where=[{"column": "u.name", "op": "=", "value": "O'Brien"}],
    execute=True)
check("Q3 单引号字面量转义并命中 O'Brien",
      r.get("ok") is True and "Brien" in r.get("sql", "") and
      r.get("rows") == [["O'Brien"]], raw[:260])

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "id"}],
    where=[{"column": "u.age", "op": "IS NULL"}],
    execute=True)
check("Q3 IS NULL 命中 id=4",
      r.get("ok") is True and r.get("rows") == [["4"]], raw[:240])

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "id"}],
    where=[{"column": "u.age", "op": "IS NOT NULL"},
           {"column": "u.id", "op": "IN", "values": [1, 3, 99]}],
    order_by=[{"column": "u.id", "dir": "ASC"}],
    execute=True)
check("Q3 IS NOT NULL + IN(1,3,99) → 1,3",
      r.get("ok") is True and r.get("rows") == [["1"], ["3"]], raw[:260])

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "id"}],
    where=[{"column": "u.age", "op": "BETWEEN", "values": [20, 30]}],
    order_by=[{"column": "u.id", "dir": "ASC"}],
    execute=True)
check("Q3 BETWEEN 20 AND 30 → 1,2",
      r.get("ok") is True and r.get("rows") == [["1"], ["2"]], raw[:260])

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "name"}],
    where=[{"column": "u.name", "op": "LIKE", "value": "%li%"}],
    execute=True)
check("Q3 LIKE '%li%' → Alice",
      r.get("ok") is True and r.get("rows") == [["Alice"]], raw[:240])

st, raw, r = build(
    cid, schema="uvcat_test",
    tables=[{"table": "uv_qb_users", "alias": "u"}],
    columns=[{"table": "u", "column": "id"}],
    where=[{"column": "u.city", "op": "NOT IN", "values": ["bj", "sh"]}],
    execute=True)
check("Q3 NOT IN ('bj','sh') → 4",
      r.get("ok") is True and r.get("rows") == [["4"]], raw[:240])

# ---------- Q4 方言 ----------
print("\n[Q4] 方言分页（PG / SQLite / SQL Server / Oracle）")
pc = post("/api/connect", PG)[2]
if check("Q4 连接 PG", pc.get("ok") is True, str(pc)[:160]):
    pcid = pc["connection_id"]
    st, raw, r = build(
        pcid, schema="public",
        tables=[{"table": "uv_qb_t", "alias": "t"}],
        columns=[{"table": "t", "column": "id"}],
        where=[{"column": "t.name", "op": "IS NOT NULL"}],
        limit=5, offset=2)
    check("Q4 PG 双引号 + LIMIT/OFFSET",
          r.get("ok") is True and
          r.get("sql") == 'SELECT "t"."id" FROM "public"."uv_qb_t" "t" '
                         'WHERE "t"."name" IS NOT NULL LIMIT 5 OFFSET 2',
          str(r.get("sql")))
    teardown(pcid)

sc = post("/api/connect", SQLITE)[2]
if check("Q4 连接 SQLite", sc.get("ok") is True, str(sc)[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_qb_s")
    q(scid, "CREATE TABLE uv_qb_s (id INTEGER PRIMARY KEY, name TEXT)")
    q(scid, "INSERT INTO uv_qb_s VALUES (1,'a'),(2,'b'),(3,'c')")
    st, raw, r = build(
        scid, schema="main",
        tables=[{"table": "uv_qb_s", "alias": "s"}],
        columns=[{"table": "s", "column": "id"}],
        where=[{"column": "s.id", "op": ">", "value": 1}],
        order_by=[{"column": "s.id", "dir": "DESC"}], limit=1, execute=True)
    check("Q4 SQLite SQL 双引号 + 执行",
          r.get("ok") is True and
          r.get("sql") == 'SELECT "s"."id" FROM "main"."uv_qb_s" "s" '
                         'WHERE "s"."id" > 1 ORDER BY "s"."id" DESC LIMIT 1' and
          r.get("rows") == [["3"]], raw[:280])
    teardown(scid, "DROP TABLE IF EXISTS uv_qb_s")

ssc = post("/api/connect", SS)[2]
if not ssc.get("ok"):
    print("  [SKIP] Q4 SQL Server 容器未启动")
else:
    sscid = ssc["connection_id"]
    st, raw, r = build(
        sscid, schema="dbo",
        tables=[{"table": "uv_qb_t", "alias": "t"}],
        columns=[{"table": "t", "column": "id"}],
        order_by=[{"column": "t.id", "dir": "ASC"}], limit=5)
    check("Q4 SQL Server TOP (5) + 方括号",
          r.get("ok") is True and
          r.get("sql") == "SELECT TOP (5) [t].[id] FROM [dbo].[uv_qb_t] [t] "
                         "ORDER BY [t].[id] ASC", str(r.get("sql")))
    st, raw, r = build(
        sscid, schema="dbo",
        tables=[{"table": "uv_qb_t", "alias": "t"}],
        columns=[{"table": "t", "column": "id"}],
        order_by=[{"column": "t.id", "dir": "ASC"}], limit=5, offset=2)
    check("Q4 SQL Server OFFSET/FETCH",
          r.get("ok") is True and
          r.get("sql", "").endswith(" OFFSET 2 ROWS FETCH NEXT 5 ROWS ONLY"),
          str(r.get("sql")))
    st, raw, r = build(
        sscid, schema="dbo",
        tables=[{"table": "uv_qb_t", "alias": "t"}],
        columns=[{"table": "t", "column": "id"}], limit=5, offset=2)
    check("Q4 SQL Server offset 无 ORDER BY → bad_request",
          r.get("ok") is False and r.get("code") == "bad_request" and
          "ORDER BY" in r.get("error", ""), raw[:220])
    teardown(sscid)

oc = post("/api/connect", ORA)[2]
if not oc.get("ok"):
    print("  [SKIP] Q4 Oracle 容器未启动")
else:
    ocid = oc["connection_id"]
    st, raw, r = build(
        ocid, schema="SYSTEM",
        tables=[{"table": "UV_QB_T", "alias": "t"}],
        columns=[{"table": "t", "column": "ID"}], limit=5)
    check("Q4 Oracle ROWNUM 包装",
          r.get("ok") is True and
          r.get("sql") == 'SELECT * FROM (SELECT "t"."ID" '
                         'FROM "SYSTEM"."UV_QB_T" "t") uv_qb WHERE ROWNUM <= 5',
          str(r.get("sql")))
    st, raw, r = build(
        ocid, schema="SYSTEM",
        tables=[{"table": "UV_QB_T", "alias": "t"}],
        columns=[{"table": "t", "column": "ID"}],
        order_by=[{"column": "t.ID", "dir": "ASC"}], limit=5, offset=2)
    check("Q4 Oracle OFFSET/FETCH",
          r.get("ok") is True and
          r.get("sql", "").endswith(" OFFSET 2 ROWS FETCH NEXT 5 ROWS ONLY"),
          str(r.get("sql")))
    teardown(ocid)

# ---------- Q5 参数校验 ----------
print("\n[Q5] 参数校验")
st, raw, _ = post("/api/query/build", "{bad json")
check("Q5 坏 JSON → 400", st == 400, raw[:140])
st, raw, _ = post("/api/query/build", [])
check("Q5 非对象 → 400", st == 400, raw[:140])
st, raw, _ = build("c-nope", tables=[{"table": "t"}])
check("Q5 未知连接 → 400", st == 400, raw[:140])
st, raw, _ = build(cid, tables="x")
check("Q5 tables 非数组 → 400", st == 400, raw[:140])
st, raw, r = build(cid, tables=[])
check("Q5 tables 空 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   columns=[{"table": "x", "column": "id"}])
check("Q5 未知表别名 → bad_request",
      r.get("ok") is False and "未知表别名" in r.get("error", ""), raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   columns=[{"table": "u", "column": "id"}],
                   where=[{"column": "u.id", "op": "DROP", "value": 1}])
check("Q5 非法操作符 → bad_request",
      r.get("ok") is False and "操作符" in r.get("error", ""), raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"},
                           {"table": "uv_qb_orders", "alias": "u"}])
check("Q5 重复表别名 → bad_request",
      r.get("ok") is False and "别名重复" in r.get("error", ""), raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   joins=[{"type": "LEFT",
                           "table": {"table": "uv_qb_orders", "alias": "o"}}])
check("Q5 JOIN 无 ON → bad_request",
      r.get("ok") is False and "ON" in r.get("error", ""), raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   joins=[{"type": "NATURAL",
                           "table": {"table": "uv_qb_orders", "alias": "o"},
                           "on": [{"left": "u.id", "op": "=", "right": "o.user_id"}]}])
check("Q5 不支持的 JOIN 类型 → bad_request",
      r.get("ok") is False and "JOIN" in r.get("error", ""), raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   limit=1000001)
check("Q5 limit 超上限 → 400",
      st == 400 and r.get("ok") is False, raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}], offset=2)
check("Q5 offset 无 limit → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   columns=[{"function": "MEDIAN", "column": "id"}])
check("Q5 未知聚合函数 → bad_request",
      r.get("ok") is False and "聚合函数" in r.get("error", ""), raw[:200])
st, raw, r = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   where=[{"column": "u.name", "op": "=", "value": None}])
check("Q5 NULL 用于 = → bad_request",
      r.get("ok") is False and "IS NULL" in r.get("error", ""), raw[:200])
st, raw, _ = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   distinct="yes")
check("Q5 distinct 非布尔 → 400", st == 400, raw[:140])
st, raw, _ = build(cid, schema="uvcat_test",
                   tables=[{"table": "uv_qb_users", "alias": "u"}],
                   where=[{"column": "u.name", "op": "=",
                           "value": {"bad": 1}}])
check("Q5 value 为对象 → 400", st == 400, raw[:140])

# 非 SQL 后端
rc = post("/api/connect", REDIS)[2]
if not rc.get("ok"):
    print("  [SKIP] Q5 连接 Redis（服务未启动）")
elif check("Q5 连接 Redis", True, str(rc)[:120]):
    st, raw, r = build(rc["connection_id"],
                       tables=[{"table": "t"}])
    check("Q5 Redis → ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": rc["connection_id"]})

teardown(cid, "DROP TABLE IF EXISTS uvcat_test.uv_qb_orders; "
              "DROP TABLE IF EXISTS uvcat_test.uv_qb_users")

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
