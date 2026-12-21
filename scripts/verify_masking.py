#!/usr/bin/env python3
"""数据脱敏验收（POST /api/mask/table）

判据：
  1. dry_run 只返回样本与计数，不改库；样本 before/after/key 正确。
  2. substitution：string（保首尾字符/掩码字符/固定长度）、number（范围/小数位/
     unique）、datetime（日期/时间范围）、enum（取值集合）。
  3. variance：数值按 ±percent% 抖动，percent=0 不改值。
  4. hashing：md5 / sha1 / sha256（对照 Python hashlib）、salt、length 截断。
  5. nulling：置 NULL 或空串；非空列用 nulling(null) 被拒绝。
  6. lookup：精确匹配、大小写不敏感、子串替换、正则替换。
  7. shuffling：列内非空值重排（多重集合不变，NULL 保持 NULL）。
  8. apply：按主键参数化 UPDATE，事务提交；事务失败整体回滚；where 只改匹配行；
     continue_on_error 跳过失败行并记 errors；无主键表拒绝；max_rows 上限。
  9. PostgreSQL / SQLite / SQL Server / Oracle 各跑一遍；Redis / Mongo unsupported。
 10. 参数类型 / 取值校验。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
口令一律打印成 ***。
"""
from verify_creds import cred as _vc
import hashlib
import json
import re
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_mask_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_mask"}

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


def mask_call(cid, table, columns, **kw):
    payload = {"connection_id": cid, "table": table, "columns": columns}
    payload.update(kw)
    return post("/api/mask/table", payload)


def col(name, technique, **kw):
    d = {"name": name, "technique": technique}
    d.update(kw)
    return d


def sample_by_key(resp, key_col, val):
    for row in resp.get("sample") or []:
        for k, v in (row.get("key") or {}).items():
            if k.lower() == key_col.lower() and str(v) == str(val):
                return row
    return None


def teardown(cid, sql=None):
    if cid:
        if sql:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


ROWS = [
    (1, "alice@example.com", "Alice Smith", 1000, "10.50", "1990-01-15",
     "hello world", "s1", "x", "A1"),
    (2, "bob@example.com", "Bob Jones", 2000, "20.25", "1995-06-20",
     "foo bar", "s2", "y", "B2"),
    (3, "carol@example.com", "Carol King", 3000, "30.00", "2000-12-31",
     None, "s3", None, "C3"),
    (4, "dave@example.com", "Dave Brown", 4000, "40.75", "2005-03-10",
     "foo hello", "s4", "z", "D4"),
]


def sql_lit(v):
    if v is None:
        return "NULL"
    if isinstance(v, int):
        return str(v)
    return "'" + str(v).replace("'", "''") + "'"


def reset_mysql(cid):
    q(cid, "DELETE FROM uvcat_test.uv_mask_t")
    vals = ",".join("(" + ",".join(sql_lit(x) for x in r) + ")" for r in ROWS)
    r = q(cid, "INSERT INTO uvcat_test.uv_mask_t "
               "(id,email,name,salary,score,birth,note,secret,nullable_col,code) "
               "VALUES " + vals)
    if not r.get("ok"):
        print("  [WARN] reset rows failed:", r.get("error"))


def mysql_row(cid, idv):
    r = q(cid, "SELECT email,name,salary,score,birth,note,secret,"
               "nullable_col,code FROM uvcat_test.uv_mask_t WHERE id=%d" % idv)
    if not r.get("ok") or not r.get("rows"):
        return None
    vals = [None if v == "\\N" else v for v in r["rows"][0]]
    return dict(zip(["email", "name", "salary", "score", "birth", "note",
                     "secret", "nullable_col", "code"], vals))


def reset_pg(cid):
    q(cid, "DELETE FROM public.uv_mask_pg")
    vals = ",".join("(%d,'%s','%s')" % (i, "u%d@example.com" % i,
                                       "User %d" % i) for i in (1, 2, 3))
    q(cid, "INSERT INTO public.uv_mask_pg VALUES " + vals)


print("=" * 66)
print("数据脱敏验收")
print("=" * 66)

# ---------- M0 准备 MySQL ----------
print("\n[M0] 准备表")
mc = post("/api/connect", MYSQL)[2]
if not check("M0 连接 MySQL", mc.get("ok") is True, str(mc)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_mask_t")
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_mask_uniq")
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_mask_nopk")
q(cid, """CREATE TABLE uvcat_test.uv_mask_t (
  id INT PRIMARY KEY,
  email VARCHAR(64),
  name VARCHAR(64) NOT NULL,
  salary INT NOT NULL,
  score DECIMAL(10,2),
  birth DATE,
  note VARCHAR(64),
  secret VARCHAR(64),
  nullable_col VARCHAR(32) NULL,
  code VARCHAR(16)
)""")
r = q(cid, "CREATE TABLE uvcat_test.uv_mask_uniq "
           "(id INT PRIMARY KEY, code VARCHAR(16) UNIQUE)")
check("M0 建唯一表", r.get("ok") is True, str(r)[:140])
r = q(cid, "CREATE TABLE uvcat_test.uv_mask_nopk (a INT, b VARCHAR(16))")
check("M0 建无主键表", r.get("ok") is True, str(r)[:140])
r = q(cid, "INSERT INTO uvcat_test.uv_mask_uniq VALUES (1,'A'),(2,'B')")
check("M0 唯一表插数据", r.get("ok") is True, str(r)[:140])
reset_mysql(cid)
mt = "uv_mask_t"

# ---------- M1 dry_run + 样本 + 不改库 ----------
print("\n[M1] dry_run 与 substitution/string")
st, raw, r = mask_call(
    cid, mt, [col("email", "substitution", category="string",
                  preserve_first_chars=1, preserve_last_chars=3,
                  mask_char="*")], dry_run=True)
check("M1 dry_run ok:true", st == 200 and r.get("ok") is True, raw[:200])
check("M1 rows_scanned=4 rows_updated=0",
      r.get("rows_scanned") == 4 and r.get("rows_updated") == 0,
      f"{r.get('rows_scanned')}/{r.get('rows_updated')}")
s1 = sample_by_key(r, "id", 1)
check("M1 样本 key/before/after",
      s1 is not None and s1["before"]["email"] == "alice@example.com" and
      s1["after"]["email"] == "a" + "*" * 13 + "com", str(s1))
check("M1 dry_run 未改库", mysql_row(cid, 1)["email"] == "alice@example.com")

st, raw, r = mask_call(
    cid, mt, [col("email", "substitution", category="string",
                  preserve_first_chars=2, mask_length=4, mask_char="#")],
    dry_run=True)
s1 = sample_by_key(r, "id", 1)
check("M1 mask_length=4 + mask_char=# → al####",
      s1 is not None and s1["after"]["email"] == "al####", str(s1))

# 短串 / UTF-8 字符计数（用 note 列放中文不好构造，这里用 code='A1'）
st, raw, r = mask_call(
    cid, mt, [col("code", "substitution", category="string",
                  preserve_first_chars=1, preserve_last_chars=1,
                  mask_char="*")], dry_run=True)
s1 = sample_by_key(r, "id", 1)
check("M1 短串保首尾各 1 → A1 变成 A1（中间为空）",
      s1 is None or s1["after"]["code"] == "A1", str(s1))
st, raw, r = mask_call(
    cid, mt, [col("code", "substitution", category="string",
                  preserve_first_chars=0, preserve_last_chars=0,
                  mask_char="*")], dry_run=True)
s1 = sample_by_key(r, "id", 1)
check("M1 全掩码 → **", s1 and s1["after"]["code"] == "**", str(s1))

# ---------- M2 number / datetime / enum ----------
print("\n[M2] substitution number / datetime / enum")
st, raw, r = mask_call(
    cid, mt, [col("salary", "substitution", category="number",
                  min=100, max=200, decimals=0, unique=True)],
    dry_run=True, sample_limit=20)
vals = [x["after"]["salary"] for x in r.get("sample") or []]
check("M2 number ok:true 样本 4 行", r.get("ok") is True and len(vals) == 4,
      raw[:160])
check("M2 number 都为整数且在 [100,200]",
      all(re.fullmatch(r"\d+", v) and 100 <= int(v) <= 200 for v in vals),
      str(vals))
check("M2 unique 四个值互不相同", len(set(vals)) == 4, str(vals))

st, raw, r = mask_call(
    cid, mt, [col("score", "substitution", category="number",
                  min=1.5, max=2.5, decimals=2)], dry_run=True)
vals = [x["after"]["score"] for x in r.get("sample") or []]
check("M2 decimals=2 两位小数且在范围内",
      all(re.fullmatch(r"\d+\.\d{2}", v) and 1.5 <= float(v) <= 2.5
          for v in vals), str(vals))

st, raw, r = mask_call(
    cid, mt, [col("birth", "substitution", category="datetime",
                  start="2020-01-01", end="2020-12-31")], dry_run=True)
b1 = sample_by_key(r, "id", 1)
check("M2 datetime 日期格式且在范围内",
      b1 is not None and re.fullmatch(r"\d{4}-\d{2}-\d{2}",
                                      b1["after"]["birth"]) and
      "2020-01-01" <= b1["after"]["birth"] <= "2020-12-31",
      str(b1 and b1["after"]))

st, raw, r = mask_call(
    cid, mt, [col("birth", "substitution", category="datetime",
                  start="2020-01-01 00:00:00", end="2020-01-01 23:59:59",
                  with_time=True)], dry_run=True)
b1 = sample_by_key(r, "id", 1)
check("M2 datetime with_time 带时分秒",
      b1 is not None and
      re.fullmatch(r"2020-01-01 \d{2}:\d{2}:\d{2}", b1["after"]["birth"]),
      str(b1 and b1["after"]))

st, raw, r = mask_call(
    cid, mt, [col("code", "substitution", category="enum",
                  values=["red", "green"])], dry_run=True)
vals = [x["after"]["code"] for x in r.get("sample") or []]
check("M2 enum 只取给定集合",
      r.get("ok") is True and vals and set(vals) <= {"red", "green"},
      str(vals))

# ---------- M3 variance ----------
print("\n[M3] variance")
st, raw, r = mask_call(
    cid, mt, [col("salary", "variance", percent=10)], dry_run=True)
vals = {x["key"]["id"]: x["after"]["salary"]
        for x in r.get("sample") or []}
check("M3 variance ok:true 且每个都在 ±10% 内",
      r.get("ok") is True and
      all(re.fullmatch(r"-?\d+", v) and abs(int(v) - 1000 * int(k)) <= 100 * int(k) + 1
          for k, v in vals.items()),
      str(vals))
st, raw, r = mask_call(
    cid, mt, [col("salary", "variance", percent=0)], dry_run=True)
check("M3 percent=0 不改值（无样本）",
      r.get("ok") is True and r.get("sample") == [], raw[:160])
st, raw, r = mask_call(
    cid, mt, [col("score", "variance", percent=5)], dry_run=True)
vals = [x["after"]["score"] for x in r.get("sample") or []]
check("M3 variance 小数保留原小数位",
      all(re.fullmatch(r"\d+\.\d{2}", v) for v in vals), str(vals))

# ---------- M4 hashing ----------
print("\n[M4] hashing（对照 hashlib）")
for alg in ("md5", "sha1", "sha256"):
    st, raw, r = mask_call(
        cid, mt, [col("secret", "hashing", algorithm=alg)], dry_run=True,
        sample_limit=20)
    s1 = sample_by_key(r, "id", 1)
    expect = getattr(hashlib, alg)(b"s1").hexdigest()
    check(f"M4 {alg}('s1') 与 hashlib 一致",
          s1 is not None and s1["after"]["secret"] == expect,
          f"{s1 and s1['after']['secret']} vs {expect}")
st, raw, r = mask_call(
    cid, mt, [col("secret", "hashing", algorithm="sha256", salt="pepper",
                  length=16)], dry_run=True)
s1 = sample_by_key(r, "id", 1)
expect = hashlib.sha256(b"s1pepper").hexdigest()[:16]
check("M4 salt + length=16 截断",
      s1 is not None and s1["after"]["secret"] == expect,
      f"{s1 and s1['after']['secret']} vs {expect}")

# ---------- M5 nulling ----------
print("\n[M5] nulling")
st, raw, r = mask_call(
    cid, mt, [col("nullable_col", "nulling")], dry_run=True)
s1 = sample_by_key(r, "id", 1)
check("M5 nulling 默认置 NULL",
      r.get("ok") is True and s1 is not None and
      "nullable_col" in s1["after"] and s1["after"]["nullable_col"] is None,
      str(s1))
check("M5 原本就是 NULL 的行不算变更（id=3 不在样本）",
      sample_by_key(r, "id", 3) is None)
st, raw, r = mask_call(
    cid, mt, [col("note", "nulling", null_value="empty")], dry_run=True)
s1 = sample_by_key(r, "id", 1)
check("M5 null_value=empty 置空串",
      s1 is not None and s1["after"]["note"] == "", str(s1))
st, raw, r = mask_call(
    cid, mt, [col("name", "nulling")], dry_run=True)
check("M5 非空列 nulling(null) 被拒绝",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:200])
st, raw, r = mask_call(
    cid, mt, [col("name", "nulling", null_value="bogus")], dry_run=True)
check("M5 非法 null_value 被拒绝",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])

# ---------- M6 lookup ----------
print("\n[M6] lookup")
st, raw, r = mask_call(
    cid, mt, [col("note", "lookup",
                  mapping=[{"from": "hello world", "to": "MASKED"}])],
    dry_run=True)
s1 = sample_by_key(r, "id", 1)
s2 = sample_by_key(r, "id", 2)
check("M6 lookup 精确匹配",
      s1 is not None and s1["after"]["note"] == "MASKED" and s2 is None,
      str(s1))
st, raw, r = mask_call(
    cid, mt, [col("note", "lookup", exact=True, case_sensitive=False,
                  mapping=[{"from": "HELLO WORLD", "to": "CASE_OK"}])],
    dry_run=True)
s1 = sample_by_key(r, "id", 1)
check("M6 lookup 忽略大小写",
      s1 is not None and s1["after"]["note"] == "CASE_OK", str(s1))
st, raw, r = mask_call(
    cid, mt, [col("note", "lookup", exact=False,
                  mapping=[{"from": "hello", "to": "HI"}])],
    dry_run=True)
s1 = sample_by_key(r, "id", 1)
s4 = sample_by_key(r, "id", 4)
check("M6 lookup 子串替换全部匹配",
      s1 is not None and s1["after"]["note"] == "HI world" and
      s4 is not None and s4["after"]["note"] == "foo HI",
      f"{s1} {s4}")
st, raw, r = mask_call(
    cid, mt, [col("email", "lookup", regex=True,
                  mapping=[{"from": "^ALICE", "to": "X"}],
                  case_sensitive=False)], dry_run=True)
s1 = sample_by_key(r, "id", 1)
check("M6 lookup 正则+忽略大小写",
      s1 is not None and s1["after"]["email"] == "X@example.com", str(s1))
st, raw, r = mask_call(
    cid, mt, [col("email", "lookup",
                  mapping={"alice@example.com": "anon@x.com"})],
    dry_run=True)
s1 = sample_by_key(r, "id", 1)
check("M6 mapping 支持对象形式",
      s1 is not None and s1["after"]["email"] == "anon@x.com", str(s1))

# ---------- M7 shuffling ----------
print("\n[M7] shuffling")
st, raw, r = mask_call(
    cid, mt, [col("name", "shuffling")], dry_run=True, sample_limit=20)
orig = {str(x[0]): x[2] for x in ROWS}
after = dict(orig)
for row in r.get("sample") or []:
    after[str(row["key"]["id"])] = row["after"]["name"]
check("M7 shuffling ok 且是原值的重排",
      r.get("ok") is True and sorted(after.values()) == sorted(orig.values()),
      str(after))
st, raw, r = mask_call(
    cid, mt, [col("note", "shuffling")], dry_run=True, sample_limit=20)
orig_note = {str(x[0]): x[6] for x in ROWS}
after_note = dict(orig_note)
sampled = set()
for row in r.get("sample") or []:
    key = str(row["key"]["id"])
    sampled.add(key)
    after_note[key] = row["after"]["note"]
check("M7 shuffling 保持 NULL 位置（id=3 仍为 NULL）",
      r.get("ok") is True and after_note["3"] is None and "3" not in sampled,
      str(after_note))
check("M7 shuffling 非空值只是重排",
      sorted(v for v in after_note.values() if v is not None) ==
      sorted(["hello world", "foo bar", "foo hello"]) and
      sum(1 for v in after_note.values() if v is None) == 1,
      str(after_note))

# ---------- M8 where / sample_limit / schema 默认 / max_rows ----------
print("\n[M8] where / sample_limit / 默认 schema / max_rows")
st, raw, r = mask_call(
    cid, mt, [col("note", "lookup", exact=True,
                  mapping=[{"from": "hello world", "to": "W1"},
                           {"from": "foo bar", "to": "W2"}])],
    where="id <= 2", dry_run=True)
ids = sorted(x["key"]["id"] for x in r.get("sample") or [])
check("M8 where 只处理匹配行（rows_scanned=2）",
      r.get("ok") is True and r.get("rows_scanned") == 2 and ids == ["1", "2"],
      f"{r.get('rows_scanned')} {ids}")
st, raw, r = mask_call(
    cid, mt, [col("name", "shuffling")], dry_run=True, sample_limit=1)
check("M8 sample_limit=1 最多一行样本",
      r.get("ok") is True and len(r.get("sample") or []) <= 1)
st, raw, r = mask_call(cid, mt, [col("code", "substitution")], dry_run=True)
check("M8 省略 schema 用会话库 uvcat_test",
      r.get("ok") is True and r.get("schema") == "uvcat_test", raw[:160])
st, raw, r = mask_call(
    cid, mt, [col("code", "substitution")], dry_run=True, max_rows=2)
check("M8 超过 max_rows → ok:false + max_rows",
      r.get("ok") is False and r.get("code") == "max_rows", raw[:200])
st, raw, r = mask_call(
    cid, mt, [col("code", "substitution")], dry_run=True, max_rows=4)
check("M8 max_rows=4 恰好允许", r.get("ok") is True, raw[:160])

# ---------- M9 apply + 事务 + 回滚 ----------
print("\n[M9] apply / 事务 / 回滚")
reset_mysql(cid)
st, raw, r = mask_call(
    cid, mt, [col("note", "lookup", exact=True,
                  mapping=[{"from": "hello world", "to": "M1"},
                           {"from": "foo bar", "to": "M2"},
                           {"from": "foo hello", "to": "M4"}])],
    dry_run=False, use_transaction=True)
check("M9 apply ok:true rows_updated=3",
      st == 200 and r.get("ok") is True and r.get("rows_updated") == 3 and
      r.get("rows_scanned") == 4,
      f"{r.get('rows_updated')}/{r.get('rows_scanned')} {raw[:120]}")
check("M9 库内值已改",
      mysql_row(cid, 1)["note"] == "M1" and
      mysql_row(cid, 2)["note"] == "M2" and
      mysql_row(cid, 3)["note"] is None and
      mysql_row(cid, 4)["note"] == "M4")
st, raw, r = mask_call(
    cid, mt, [col("note", "lookup", exact=True,
                  mapping=[{"from": "hello world", "to": "M1"},
                           {"from": "foo bar", "to": "M2"},
                           {"from": "foo hello", "to": "M4"}])],
    dry_run=True)
check("M9 再次 dry_run 无变更（sample 为空）",
      r.get("ok") is True and r.get("sample") == [], raw[:160])

# where apply
reset_mysql(cid)
st, raw, r = mask_call(
    cid, mt, [col("note", "lookup", exact=True,
                  mapping=[{"from": "hello world", "to": "Z1"},
                           {"from": "foo bar", "to": "Z2"},
                           {"from": "foo hello", "to": "Z4"}])],
    where="id <= 2", dry_run=False)
check("M9 where apply rows_scanned=2 rows_updated=2",
      r.get("ok") is True and r.get("rows_scanned") == 2 and
      r.get("rows_updated") == 2, raw[:160])
check("M9 where apply 未匹配行不变",
      mysql_row(cid, 1)["note"] == "Z1" and
      mysql_row(cid, 2)["note"] == "Z2" and
      mysql_row(cid, 4)["note"] == "foo hello")

# shuffling apply
reset_mysql(cid)
st, raw, r = mask_call(cid, mt, [col("name", "shuffling")], dry_run=False)
names = [mysql_row(cid, i)["name"] for i in (1, 2, 3, 4)]
check("M9 shuffling apply：库内仍是原值多重集合",
      r.get("ok") is True and sorted(names) == sorted(x[2] for x in ROWS),
      str(names))

# rollback on failure: hashing into INT column → DB 类型错误
reset_mysql(cid)
st, raw, r = mask_call(
    cid, mt, [col("salary", "hashing", algorithm="md5")], dry_run=False,
    use_transaction=True)
check("M9 更新失败 → ok:false + update_failed",
      r.get("ok") is False and r.get("code") == "update_failed", raw[:200])
check("M9 事务回滚：salary 保持原值",
      [mysql_row(cid, i)["salary"] for i in (1, 2, 3, 4)] ==
      ["1000", "2000", "3000", "4000"],
      str([mysql_row(cid, i)["salary"] for i in (1, 2, 3, 4)]))

# ---------- M10 continue_on_error ----------
print("\n[M10] continue_on_error（唯一约束冲突）")
st, raw, r = mask_call(
    cid, "uv_mask_uniq",
    [col("code", "lookup", exact=True,
         mapping=[{"from": "A", "to": "X"}, {"from": "B", "to": "X"}])],
    dry_run=False, continue_on_error=True)
check("M10 continue_on_error ok:true rows_updated=1 errors=1",
      r.get("ok") is True and r.get("rows_updated") == 1 and
      len(r.get("errors") or []) == 1,
      f"{r.get('rows_updated')} {r.get('errors')} {raw[:160]}")
row1 = q(cid, "SELECT code FROM uvcat_test.uv_mask_uniq WHERE id=1")["rows"]
row2 = q(cid, "SELECT code FROM uvcat_test.uv_mask_uniq WHERE id=2")["rows"]
check("M10 第一行已改，冲突行保持原值",
      row1 == [["X"]] and row2 == [["B"]], f"{row1} {row2}")
st, raw, r = mask_call(
    cid, "uv_mask_uniq",
    [col("code", "lookup", exact=True,
         mapping=[{"from": "X", "to": "Y"}, {"from": "B", "to": "Z"}])],
    dry_run=False, continue_on_error=False, use_transaction=True)
check("M10 无冲突时正常提交", r.get("ok") is True and
      r.get("rows_updated") == 2, raw[:160])

# ---------- M11 无主键 / max_rows / 参数校验 ----------
print("\n[M11] 无主键与参数校验")
st, raw, r = mask_call(
    cid, "uv_mask_nopk", [col("b", "substitution")], dry_run=True)
check("M11 无主键表 → ok:false + no_primary_key",
      r.get("ok") is False and r.get("code") == "no_primary_key", raw[:200])
st, raw, r = mask_call(cid, mt, [col("no_such_col", "nulling")], dry_run=True)
check("M11 未知列 → ok:false + bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = mask_call(cid, mt, [col("note", "bogus")], dry_run=True)
check("M11 未知 technique → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = mask_call(cid, mt, [col("note", "lookup", regex=True,
                                     mapping=[{"from": "(", "to": "x"}])],
                       dry_run=True)
check("M11 非法正则 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = mask_call(cid, mt, [col("birth", "substitution",
                                     category="datetime", start="not-a-date")],
                       dry_run=True)
check("M11 非法日期 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = mask_call(cid, mt, [col("note", "substitution",
                                     preserve_first_chars=-1)], dry_run=True)
check("M11 负数保留字符 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = mask_call(cid, mt, [col("note", "substitution", decimals=11,
                                     category="number")], dry_run=True)
check("M11 decimals>10 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = mask_call(cid, mt, [col("note", "lookup", mapping=[{"from": "a"}])],
                       dry_run=True)
check("M11 mapping 缺 to → 400", st == 400, raw[:160])
st, raw, r = mask_call(cid, mt, [col("note", "substitution"),
                                 col("note", "hashing")], dry_run=True)
check("M11 重复列名 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, _ = post("/api/mask/table", "{bad json")
check("M11 坏 JSON → 400", st == 400, raw[:160])
st, raw, _ = post("/api/mask/table", [])
check("M11 非对象 JSON → 400", st == 400, raw[:160])
st, raw, _ = post("/api/mask/table", {"table": mt, "columns": [col("note", "hashing")]})
check("M11 缺 connection_id → 400", st == 400, raw[:160])
st, raw, _ = post("/api/mask/table", {"connection_id": cid,
                                      "columns": [col("note", "hashing")]})
check("M11 缺 table → 400", st == 400, raw[:160])
st, raw, _ = post("/api/mask/table", {"connection_id": cid, "table": mt})
check("M11 缺 columns → 400", st == 400, raw[:160])
st, raw, _ = mask_call(cid, mt, [])
check("M11 空 columns → 400", st == 400, raw[:160])
st, raw, _ = mask_call("cid-nope", mt, [col("note", "hashing")])
check("M11 未知连接 → 400", st == 400, raw[:160])
st, raw, _ = mask_call(cid, mt, "not-array")
check("M11 columns 非数组 → 400", st == 400, raw[:160])
st, raw, _ = mask_call(cid, mt, [col("note", "hashing")], dry_run="yes")
check("M11 dry_run 非布尔 → 400", st == 400, raw[:160])
st, raw, _ = mask_call(cid, mt, [col("note", "hashing")], max_rows=0)
check("M11 max_rows=0 → 400", st == 400, raw[:160])
st, raw, _ = mask_call(cid, mt, [col("note", "hashing")], max_rows=1000001)
check("M11 max_rows 超上限 → 400", st == 400, raw[:160])
st, raw, _ = mask_call(cid, mt, [col("note", "hashing")], sample_limit=-1)
check("M11 sample_limit=-1 → 400", st == 400, raw[:160])

teardown(cid, "DROP TABLE IF EXISTS uvcat_test.uv_mask_t; "
              "DROP TABLE IF EXISTS uvcat_test.uv_mask_uniq; "
              "DROP TABLE IF EXISTS uvcat_test.uv_mask_nopk")

# ---------- M12 PostgreSQL ----------
print("\n[M12] PostgreSQL")
pc = post("/api/connect", PG)[2]
if check("M12 连接 PG", pc.get("ok") is True, str(pc)[:160]):
    pcid = pc["connection_id"]
    q(pcid, "DROP TABLE IF EXISTS public.uv_mask_pg")
    q(pcid, "CREATE TABLE public.uv_mask_pg (id INT PRIMARY KEY, "
            "email TEXT, name TEXT NOT NULL)")
    reset_pg(pcid)
    st, raw, r = mask_call(
        pcid, "uv_mask_pg",
        [col("email", "substitution", category="string",
             preserve_first_chars=1, mask_char="*"),
         col("name", "lookup", exact=True,
             mapping=[{"from": "User 1", "to": "U1"}])],
        schema="public", dry_run=True)
    e1 = sample_by_key(r, "id", 1)
    check("M12 PG dry_run ok:true rows_scanned=3",
          r.get("ok") is True and r.get("rows_scanned") == 3, raw[:200])
    check("M12 PG 样本 string + lookup",
          e1 is not None and e1["after"]["email"] == "u" + "*" * 13 and
          e1["after"]["name"] == "U1", str(e1))
    st, raw, r = mask_call(
        pcid, "uv_mask_pg",
        [col("email", "lookup", exact=True,
             mapping=[{"from": "u1@example.com", "to": "anon@example.com"}])],
        schema="public", dry_run=False)
    check("M12 PG apply ok:true rows_updated=1",
          r.get("ok") is True and r.get("rows_updated") == 1, raw[:200])
    got = q(pcid, "SELECT email FROM public.uv_mask_pg WHERE id=1")
    check("M12 PG 库内已改",
          got.get("rows") == [["anon@example.com"]], str(got)[:160])
    q(pcid, "DROP TABLE IF EXISTS public.uv_mask_pg")
    teardown(pcid)

# ---------- M13 SQLite ----------
print("\n[M13] SQLite")
sc = post("/api/connect", SQLITE)[2]
if check("M13 连接 SQLite", sc.get("ok") is True, str(sc)[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_mask_sqlite")
    q(scid, "CREATE TABLE uv_mask_sqlite (id INTEGER PRIMARY KEY, "
            "email TEXT, name TEXT NOT NULL)")
    for i in (1, 2, 3):
        q(scid, "INSERT INTO uv_mask_sqlite VALUES (%d,'u%d@example.com','User %d')"
          % (i, i, i))
    st, raw, r = mask_call(
        scid, "uv_mask_sqlite",
        [col("email", "substitution", category="string",
             preserve_first_chars=1, mask_char="*")],
        schema="main", dry_run=True)
    e1 = sample_by_key(r, "id", 1)
    check("M13 SQLite dry_run ok:true rows_scanned=3",
          r.get("ok") is True and r.get("rows_scanned") == 3, raw[:200])
    check("M13 SQLite 样本 string",
          e1 is not None and e1["after"]["email"] == "u" + "*" * 13, str(e1))
    st, raw, r = mask_call(
        scid, "uv_mask_sqlite",
        [col("name", "lookup", exact=False,
             mapping=[{"from": "User", "to": "U"}])],
        schema="main", dry_run=False)
    check("M13 SQLite apply ok:true rows_updated=3",
          r.get("ok") is True and r.get("rows_updated") == 3, raw[:200])
    got = q(scid, "SELECT name FROM uv_mask_sqlite WHERE id=2")
    check("M13 SQLite 库内已改", got.get("rows") == [["U 2"]], str(got)[:160])
    teardown(scid, "DROP TABLE IF EXISTS uv_mask_sqlite")

# ---------- M14 SQL Server / Oracle（容器不在则 SKIP）----------
print("\n[M14] SQL Server / Oracle")
ODBC_CASES = [
    ("sqlserver", {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                   "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"),
                   "database": "master"}, "dbo", "uv_mask_odbc", "label"),
    ("oracle", {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
                "database": "ORCLPDB"}, "SYSTEM", "UV_MASK_ODBC", "LABEL"),
]
for name, spec, schema, tbl, colname in ODBC_CASES:
    c = post("/api/connect", spec)[2]
    if not c.get("ok"):
        print(f"  [SKIP] M14 连接 {name}（容器未启动）")
        continue
    ocid = c["connection_id"]
    q(ocid, f"DROP TABLE {schema}.{tbl}")
    r = q(ocid, f"CREATE TABLE {schema}.{tbl} (id INT PRIMARY KEY, label VARCHAR(32))")
    if not check(f"M14 建表 {name}", r.get("ok") is True, str(r)[:140]):
        teardown(ocid)
        continue
    for stmt in (f"INSERT INTO {schema}.{tbl} VALUES (1,'hello world')",
                 f"INSERT INTO {schema}.{tbl} VALUES (2,'foo bar')"):
        q(ocid, stmt)
    st, raw, r = mask_call(
        ocid, tbl,
        [col(colname, "lookup", exact=True,
             mapping=[{"from": "hello world", "to": "MASKED"}])],
        schema=schema, dry_run=True)
    row1 = sample_by_key(r, "id", 1)
    check(f"M14 {name} dry_run 样本正确",
          r.get("ok") is True and row1 is not None and
          row1["after"][colname] == "MASKED", raw[:200])
    st, raw, r = mask_call(
        ocid, tbl,
        [col(colname, "lookup", exact=True,
             mapping=[{"from": "hello world", "to": "MASKED"}])],
        schema=schema, dry_run=False)
    got = q(ocid, f"SELECT label FROM {schema}.{tbl} WHERE id=1")
    rows = got.get("rows") or []
    ok_db = bool(rows) and rows[0][0] == "MASKED"
    check(f"M14 {name} apply 落库", r.get("ok") is True and ok_db,
          f"{raw[:120]} {got.get('rows')}")
    q(ocid, f"DROP TABLE {schema}.{tbl}")
    teardown(ocid)

# ---------- M15 Redis / MongoDB → unsupported ----------
print("\n[M15] Redis / MongoDB → unsupported")
for name, spec in (("redis", REDIS), ("mongodb", MONGO)):
    c = post("/api/connect", spec)[2]
    if not (c.get("ok") is True):
        print(f"  [SKIP] M15 连接 {name}（服务未启动）")
        continue
    check(f"M15 连接 {name}", True)
    st, raw, r = mask_call(c["connection_id"], "t",
                           [col("x", "substitution")])
    check(f"M15 {name} → ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    check(f"M15 {name} 不返回空 sample 冒充成功",
          "sample" not in r, str(sorted(r.keys())))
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
