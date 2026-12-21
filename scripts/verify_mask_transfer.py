#!/usr/bin/env python3
"""脱敏传输验收（POST /api/mask/transfer）

对标 Navicat Data Masking 的「Transfer masked data to another database」：
从源表读行 → 对指定列脱敏 → 批量写入目标表（可同库/异库/跨后端）。

判据：
  1. dry_run 返回 before/after 样本与 rows_read，不改目标表（即使 truncate=true）。
  2. apply：未指定列原样复制、指定列按技术变换；NULL 保持 NULL；
     seed 非 0 可复现；hash 与 hashlib 对照。
  3. truncate=true 先清空目标表；where 只传输匹配行。
  4. 目标表缺列 / 源表缺列 / 重复掩码列 / 非法选项 → bad_request。
  5. 目标写入失败时事务整体回滚（truncate 的 DELETE 也回滚）。
  6. continue_on_error 跳过冲突行并记录 errors，成功行保留。
  7. max_rows 超限 → code:"max_rows"。
  8. 跨连接 / 跨后端（MySQL → SQLite）可用；无主键源表也可（读后写）。
  9. Redis / MongoDB 作为源或目标 → unsupported。
 10. 参数类型校验。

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
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_mask_transfer.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_mask_xfer"}

PASS, FAIL = [], []
SECRETS = [MYSQL["password"]]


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


def mc(name, technique, **kw):
    d = {"name": name, "technique": technique}
    d.update(kw)
    return d


def xfer(src, dst, columns=None, **kw):
    payload = {"source": src, "target": dst}
    if columns is not None:
        payload["columns"] = columns
    payload.update(kw)
    return post("/api/mask/transfer", payload)


def src_obj(cid, schema, table):
    return {"connection_id": cid, "schema": schema, "table": table}


def teardown(cid, sql=None):
    if cid:
        if sql:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


ROWS = [
    (1, "alice@example.com", "Alice", "hello world", "s1"),
    (2, "bob@example.com", "Bob", "foo bar", "s2"),
    (3, "carol@example.com", "Carol", None, "s3"),
    (4, "dave@example.com", "Dave", "foo hello", "s4"),
]


def sql_lit(v):
    if v is None:
        return "NULL"
    return "'" + str(v).replace("'", "''") + "'"


def fill_mysql(cid, table, rows):
    q(cid, f"DELETE FROM uvcat_test.{table}")
    vals = ",".join("(" + ",".join(sql_lit(x) for x in r) + ")" for r in rows)
    r = q(cid, f"INSERT INTO uvcat_test.{table} VALUES {vals}")
    return r.get("ok") is True


print("=" * 66)
print("脱敏传输验收（/api/mask/transfer）")
print("=" * 66)

# ---------- T0 准备 ----------
print("\n[T0] 准备表")
c = post("/api/connect", MYSQL)[2]
if not check("T0 连接 MySQL", c.get("ok") is True, str(c)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = c["connection_id"]
for t in ("uv_mask_x_src", "uv_mask_x_dst", "uv_mask_x_src2",
          "uv_mask_x_dst2", "uv_mask_x_src_u", "uv_mask_x_dst_u",
          "uv_mask_x_small"):
    q(cid, "DROP TABLE IF EXISTS uvcat_test." + t)
r = q(cid, """CREATE TABLE uvcat_test.uv_mask_x_src (
  id INT, email VARCHAR(64), name VARCHAR(64) NOT NULL, note VARCHAR(64),
  secret VARCHAR(64)
)""")
check("T0 建源表（无主键）", r.get("ok") is True, str(r)[:140])
r = q(cid, """CREATE TABLE uvcat_test.uv_mask_x_dst (
  id INT, email VARCHAR(64), name VARCHAR(64) NOT NULL, note VARCHAR(64),
  secret VARCHAR(64)
)""")
check("T0 建目标表", r.get("ok") is True, str(r)[:140])
q(cid, "CREATE TABLE uvcat_test.uv_mask_x_src2 (id INT, code VARCHAR(16))")
q(cid, "CREATE TABLE uvcat_test.uv_mask_x_dst2 "
       "(id INT PRIMARY KEY, code VARCHAR(4))")
q(cid, "CREATE TABLE uvcat_test.uv_mask_x_src_u (id INT, code VARCHAR(16))")
q(cid, "CREATE TABLE uvcat_test.uv_mask_x_dst_u "
       "(id INT PRIMARY KEY, code VARCHAR(16) UNIQUE)")
q(cid, "CREATE TABLE uvcat_test.uv_mask_x_small (id INT, email VARCHAR(64))")
q(cid, "INSERT INTO uvcat_test.uv_mask_x_src2 VALUES (1,'A')")
q(cid, "INSERT INTO uvcat_test.uv_mask_x_dst2 VALUES (9,'OLD')")
q(cid, "INSERT INTO uvcat_test.uv_mask_x_src_u VALUES (1,'A'),(2,'B'),(3,'C')")
q(cid, "INSERT INTO uvcat_test.uv_mask_x_dst_u VALUES (1,'X')")
q(cid, "INSERT INTO uvcat_test.uv_mask_x_small VALUES "
       "(1,'a@x.com'),(2,'b@x.com')")
check("T0 源表填充", fill_mysql(cid, "uv_mask_x_src", ROWS))

SRC = src_obj(cid, "uvcat_test", "uv_mask_x_src")
DST = src_obj(cid, "uvcat_test", "uv_mask_x_dst")
COLS = [
    mc("email", "substitution", category="string",
       preserve_first_chars=1, mask_char="*"),
    mc("note", "lookup", exact=True,
       mapping=[{"from": "hello world", "to": "MASKED"}]),
    mc("secret", "hashing", algorithm="md5"),
]

# ---------- T1 dry_run ----------
print("\n[T1] dry_run 预览")
fill_mysql(cid, "uv_mask_x_dst", [(99, "keep@x.com", "Keep", "keep", "old")])
st, raw, r = xfer(SRC, DST, COLS, dry_run=True, truncate=True,
                  sample_limit=10, seed=42)
check("T1 dry_run ok:true",
      st == 200 and r.get("ok") is True, raw[:200])
check("T1 rows_read=4 rows_written=0",
      r.get("rows_read") == 4 and r.get("rows_written") == 0,
      f"{r.get('rows_read')}/{r.get('rows_written')}")
check("T1 columns=5 sample=4",
      r.get("columns") == 5 and len(r.get("sample") or []) == 4,
      f"{r.get('columns')}/{len(r.get('sample') or [])}")
s0 = (r.get("sample") or [{}])[0]
check("T1 样本 before/after：email 保首字符、其余 *",
      (s0.get("before") or {}).get("email") == "alice@example.com" and
      (s0.get("after") or {}).get("email") == "a" + "*" * 16,
      str(s0))
check("T1 样本 lookup：hello world → MASKED",
      (s0.get("after") or {}).get("note") == "MASKED")
check("T1 样本 hashing md5('s1') 与 hashlib 一致",
      (s0.get("after") or {}).get("secret") ==
      hashlib.md5(b"s1").hexdigest(), str(s0.get("after", {}).get("secret")))
check("T1 未指定列 id/name 原样复制",
      (s0.get("after") or {}).get("id") == "1" and
      (s0.get("after") or {}).get("name") == "Alice")
s2 = (r.get("sample") or [{}])[1:3]
check("T1 样本 NULL 保持 NULL（第三行 note）",
      len(s2) >= 2 and (s2[1].get("before") or {}).get("note") is None and
      (s2[1].get("after") or {}).get("note") is None, str(s2))
got = q(cid, "SELECT id, email FROM uvcat_test.uv_mask_x_dst ORDER BY id")
check("T1 dry_run 不改目标表（原 keep 行仍在）",
      got.get("rows") == [["99", "keep@x.com"]], str(got.get("rows")))

st, raw, r2 = xfer(SRC, DST, COLS, dry_run=True, sample_limit=10, seed=42)
check("T1 相同 seed 两次 dry_run 样本一致",
      r2.get("sample") == r.get("sample"))

# ---------- T2 参数校验 ----------
print("\n[T2] 参数校验")
st, raw, r = xfer(SRC, DST, [mc("no_such_col", "nulling")], dry_run=True)
check("T2 源表缺列 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:200])
st, raw, r = xfer(SRC, src_obj(cid, "uvcat_test", "uv_mask_x_dst_nope"),
                  COLS, dry_run=True)
check("T2 目标表不存在 → failed/bad_request",
      r.get("ok") is False and r.get("error"), raw[:200])
# 目标缺列：用 uv_mask_x_small 作为目标（没有 name/note/secret）
st, raw, r = xfer(SRC,
                  src_obj(cid, "uvcat_test", "uv_mask_x_small"),
                  [], dry_run=True)
check("T2 目标表缺列 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request" and
      "缺少列" in r.get("error", ""), raw[:200])
st, raw, r = xfer(SRC, DST, [mc("email", "substitution"), mc("email", "hashing")],
                  dry_run=True)
check("T2 重复掩码列 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = xfer(SRC, DST, [mc("email", "bogus")], dry_run=True)
check("T2 未知 technique → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = xfer(SRC, DST, [mc("name", "nulling")], dry_run=True)
check("T2 NOT NULL 列 nulling(null) → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:200])
st, raw, r = xfer(SRC, DST, COLS, dry_run=True, max_rows=2)
check("T2 超过 max_rows → ok:false + max_rows",
      r.get("ok") is False and r.get("code") == "max_rows", raw[:200])
st, raw, r = xfer({"connection_id": cid, "schema": "uvcat_test"},
                  DST, dry_run=True)
check("T2 source 缺 table → 400", st == 400, raw[:160])
st, raw, r = post("/api/mask/transfer", {"source": SRC})
check("T2 缺 target → 400", st == 400, raw[:160])
st, raw, r = post("/api/mask/transfer", {"target": DST})
check("T2 缺 source → 400", st == 400, raw[:160])
st, raw, _ = post("/api/mask/transfer", "{bad json")
check("T2 坏 JSON → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mask/transfer", [])
check("T2 非对象 JSON → 400", st == 400, raw[:140])
st, raw, r = xfer(src_obj("c-no-src", "s", "t"), DST, dry_run=True)
check("T2 未知源连接 → 400", st == 400, raw[:160])
st, raw, r = xfer(SRC, src_obj("c-no-dst", "s", "t"), dry_run=True)
check("T2 未知目标连接 → 400", st == 400, raw[:160])
st, raw, _ = xfer(SRC, DST, "not-array", dry_run=True)
check("T2 columns 非数组 → 400", st == 400, raw[:160])
st, raw, _ = xfer(SRC, DST, COLS, dry_run="yes")
check("T2 dry_run 非布尔 → 400", st == 400, raw[:140])
st, raw, _ = xfer(SRC, DST, COLS, batch_size=0)
check("T2 batch_size=0 → 400", st == 400, raw[:140])
st, raw, _ = xfer(SRC, DST, COLS, sample_limit=101)
check("T2 sample_limit 超上限 → 400", st == 400, raw[:140])
st, raw, _ = xfer(SRC, DST, COLS, max_rows=0)
check("T2 max_rows=0 → 400", st == 400, raw[:140])
st, raw, _ = xfer(SRC, DST, COLS, seed=-5)
check("T2 seed 负数 → 400", st == 400, raw[:140])

# ---------- T3 apply + truncate + where ----------
print("\n[T3] apply / truncate / where")
st, raw, r = xfer(SRC, DST, COLS, dry_run=False, truncate=True, seed=42)
check("T3 apply ok:true rows_written=4",
      st == 200 and r.get("ok") is True and r.get("rows_written") == 4 and
      r.get("rows_read") == 4, raw[:200])
got = q(cid, "SELECT id, email, name, note, secret FROM uvcat_test.uv_mask_x_dst "
             "ORDER BY id")
rows = got.get("rows") or []
check("T3 truncate 清掉旧行且落库 4 行",
      len(rows) == 4 and [x[0] for x in rows] == ["1", "2", "3", "4"],
      str(rows)[:200])
check("T3 email 脱敏、name 原样",
      rows and rows[0][1] == "a" + "*" * 16 and
      all(re.fullmatch(r"[a-z]\*+", x[1]) for x in rows) and
      [x[2] for x in rows] == ["Alice", "Bob", "Carol", "Dave"], str(rows)[:200])
check("T3 note lookup 生效且其它保持",
      rows and rows[0][3] == "MASKED" and rows[1][3] == "foo bar" and
      rows[2][3] == "\\N" and rows[3][3] == "foo hello", str([x[3] for x in rows]))
check("T3 secret md5 正确（逐行对照）",
      all(x[4] == hashlib.md5(("s%d" % int(x[0])).encode()).hexdigest()
          for x in rows), str([x[4] for x in rows]))

# where 只传输匹配行 + truncate
st, raw, r = xfer(SRC, DST, [mc("secret", "hashing", algorithm="sha256")],
                  where="id <= 2", dry_run=False, truncate=True)
got = q(cid, "SELECT id, secret FROM uvcat_test.uv_mask_x_dst ORDER BY id")
rows = got.get("rows") or []
check("T3 where 过滤 rows_read=2 rows_written=2",
      r.get("ok") is True and r.get("rows_read") == 2 and
      r.get("rows_written") == 2, raw[:200])
check("T3 where 后目标只有 id=1,2 且 sha256 正确",
      [x[0] for x in rows] == ["1", "2"] and
      rows[0][1] == hashlib.sha256(b"s1").hexdigest(), str(rows)[:200])

# ---------- T4 事务回滚 / continue_on_error ----------
print("\n[T4] 回滚与 continue_on_error")
st, raw, r = xfer(
    src_obj(cid, "uvcat_test", "uv_mask_x_src2"),
    src_obj(cid, "uvcat_test", "uv_mask_x_dst2"),
    [mc("code", "substitution", category="string", preserve_first_chars=0,
        mask_char="X", mask_length=10)],
    dry_run=False, truncate=True, use_transaction=True)
check("T4 写入失败 → ok:false + insert_failed",
      r.get("ok") is False and r.get("code") == "insert_failed", raw[:200])
got = q(cid, "SELECT id, code FROM uvcat_test.uv_mask_x_dst2")["rows"]
check("T4 事务回滚：truncate 与插入撤销，旧行仍在",
      got == [["9", "OLD"]], str(got))

st, raw, r = xfer(
    src_obj(cid, "uvcat_test", "uv_mask_x_src_u"),
    src_obj(cid, "uvcat_test", "uv_mask_x_dst_u"),
    [mc("code", "lookup", exact=True,
        mapping=[{"from": "A", "to": "X"}, {"from": "B", "to": "Y"},
                 {"from": "C", "to": "Z"}])],
    dry_run=False, continue_on_error=True)
check("T4 continue_on_error ok:true rows_written=2 errors=1",
      r.get("ok") is True and r.get("rows_written") == 2 and
      len(r.get("errors") or []) == 1,
      f"{r.get('rows_written')} {r.get('errors')} {raw[:160]}")
got = q(cid, "SELECT id, code FROM uvcat_test.uv_mask_x_dst_u ORDER BY id")["rows"]
check("T4 冲突行跳过，其它行写入",
      got == [["1", "X"], ["2", "Y"], ["3", "Z"]], str(got))

# ---------- T5 跨后端 MySQL → SQLite ----------
print("\n[T5] 跨后端传输（MySQL → SQLite）")
sc = post("/api/connect", SQLITE)[2]
if check("T5 连接 SQLite", sc.get("ok") is True, str(sc)[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_mask_x_dst")
    q(scid, "CREATE TABLE uv_mask_x_dst (id INT, email TEXT)")
    st, raw, r = xfer(
        src_obj(cid, "uvcat_test", "uv_mask_x_small"),
        src_obj(scid, "main", "uv_mask_x_dst"),
        [mc("email", "substitution", category="string",
            preserve_first_chars=1, mask_char="#")],
        dry_run=False, truncate=True)
    check("T5 MySQL→SQLite ok:true rows_written=2",
          r.get("ok") is True and r.get("rows_written") == 2, raw[:200])
    got = q(scid, "SELECT id, email FROM uv_mask_x_dst ORDER BY id")
    check("T5 SQLite 目标值已脱敏",
          got.get("rows") == [["1", "a######"], ["2", "b######"]],
          str(got.get("rows")))
    teardown(scid, "DROP TABLE IF EXISTS uv_mask_x_dst")

# ---------- T6 Redis / MongoDB → unsupported ----------
print("\n[T6] Redis / MongoDB → unsupported")
for name, spec in (("redis", REDIS), ("mongodb", MONGO)):
    c2 = post("/api/connect", spec)[2]
    if not (c2.get("ok") is True):
        print(f"  [SKIP] T6 连接 {name}（服务未启动）")
        continue
    check(f"T6 连接 {name}", True)
    rid = c2["connection_id"]
    st, raw, r = xfer(src_obj(rid, "s", "t"), DST, COLS, dry_run=True)
    check(f"T6 {name} 作源 → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    st, raw, r = xfer(SRC, src_obj(rid, "s", "t"), COLS, dry_run=True)
    check(f"T6 {name} 作目标 → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    teardown(rid)

teardown(cid, "DROP TABLE IF EXISTS uvcat_test.uv_mask_x_src; "
              "DROP TABLE IF EXISTS uvcat_test.uv_mask_x_dst; "
              "DROP TABLE IF EXISTS uvcat_test.uv_mask_x_src2; "
              "DROP TABLE IF EXISTS uvcat_test.uv_mask_x_dst2; "
              "DROP TABLE IF EXISTS uvcat_test.uv_mask_x_src_u; "
              "DROP TABLE IF EXISTS uvcat_test.uv_mask_x_dst_u; "
              "DROP TABLE IF EXISTS uvcat_test.uv_mask_x_small")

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
