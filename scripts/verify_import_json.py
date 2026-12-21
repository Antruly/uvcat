#!/usr/bin/env python3
"""JSON 导入验收（POST /api/import/json）

覆盖：
  1. 对象数组文本（显式 columns）：null→NULL、数字/字符串/布尔/对象/数组映射、
     空串保留、缺键→NULL、Unicode。
  2. data 直接传 JSON 数组（非字符串）；显式 columns 忽略多余字段。
  3. NDJSON / 连续对象流；跨块（chunk_bytes 很小）解析。
  4. 未给 columns：首条记录键决定列顺序；后续出现列外键跳过（strict 失败回滚）。
  5. 坏 JSON 记录：非 strict 跳过并记 errors；strict 失败并回滚整批。
  6. dry_run 只解析不写；max_rows 硬上限且不写一行；唯一冲突逐行隔离。
  7. async:true + import_id，GET /api/import/status 进度到 done，数据落库。
  8. file 参数按块流式读文件（NDJSON/数组）。
  9. PostgreSQL / SQLite 同样可导入；Redis / Mongo unsupported。
 10. 参数校验（缺参数/类型错误/文件不存在/未知连接）。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。口令打印 ***。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_import_json.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_test"}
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


def get(path, timeout=30):
    req = urllib.request.Request(API + path, method="GET")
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


def imp(cid, table, **kw):
    payload = {"connection_id": cid, "schema": "uvcat_test", "table": table}
    payload.update(kw)
    return post("/api/import/json", payload)


def teardown(cid, sql=None):
    if cid:
        if sql:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("JSON 导入验收（/api/import/json）")
print("=" * 66)

# ---------- J0 准备 ----------
print("\n[J0] 准备表")
c = post("/api/connect", MYSQL)[2]
if not check("J0 连接 MySQL", c.get("ok") is True, str(c)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = c["connection_id"]
T = "uv_ijson_t"
q(cid, "DROP TABLE IF EXISTS uvcat_test." + T)
r = q(cid, "CREATE TABLE uvcat_test." + T + " (id INT PRIMARY KEY, "
           "name VARCHAR(64), age INT, active TINYINT, score DOUBLE, "
           "meta TEXT, note VARCHAR(32))")
check("J0 建表", r.get("ok") is True, str(r)[:140])
COLS = ["id", "name", "age", "active", "score", "meta", "note"]
ROWS1 = [
    {"id": 1, "name": "alice", "age": 30, "active": True, "score": 1.5,
     "meta": {"a": [1, 2]}, "note": ""},
    {"id": 2, "name": "bob", "age": None, "active": False, "score": 2.25,
     "meta": [1, 2, 3], "note": None},
    {"id": 3, "name": "奥利弗", "age": 40, "active": 1, "score": 3.5,
     "meta": "plain"},
]

# ---------- J1 数组文本 + 显式 columns ----------
print("\n[J1] 数组文本与值映射")
st, raw, r = imp(cid, T, data=json.dumps(ROWS1, ensure_ascii=False),
                 columns=COLS)
check("J1 ok:true rows=3 skipped=0",
      st == 200 and r.get("ok") is True and r.get("rows") == 3 and
      r.get("skipped") == 0, raw[:240])
check("J1 响应含 import_id", bool(r.get("import_id")), raw[:160])
got = q(cid, "SELECT id,name,age,active,score,meta,note FROM uvcat_test.%s "
             "ORDER BY id" % T)
rows = got.get("rows") or []
check("J1 写入 3 行", len(rows) == 3, str(rows)[:200])
if len(rows) == 3:
    r1, r2, r3 = rows
    check("J1 布尔 true/false → 1/0，空串保留",
          r1[0] == "1" and r1[3] == "1" and r1[6] == "" and
          r2[3] == "0", str(r1) + " " + str(r2))
    check("J1 null → NULL；数字/浮点/Unicode 正常",
          r2[2] == "\\N" and r2[6] == "\\N" and r1[4] == "1.5" and
          r3[1] == "奥利弗" and r3[2] == "40" and r3[4] == "3.5", str(rows))
    check("J1 对象/数组 → 紧凑 JSON 文本",
          r1[5] == '{"a":[1,2]}' and r2[5] == "[1,2,3]" and r3[5] == "plain",
          f"{r1[5]} {r2[5]} {r3[5]}")
    check("J1 立即缺键 → NULL（id=3 无 note）", r3[6] == "\\N", str(r3))

# ---------- J2 inline data 数组 + 多余键忽略 ----------
print("\n[J2] data 直接传数组 / 多余字段")
st, raw, r = imp(cid, T, data=[
    {"id": 10, "name": "x", "note": "y", "extra_field": 999},
    {"id": 11, "name": "z", "note": "w"},
], columns=["id", "name", "note"])
check("J2 inline 数组 ok rows=2",
      r.get("ok") is True and r.get("rows") == 2, raw[:200])
got = q(cid, "SELECT id,name,note,age FROM uvcat_test.%s WHERE id>=10 "
             "ORDER BY id" % T)["rows"]
check("J2 显式 columns 忽略 extra_field，未指定列 NULL",
      got == [["10", "x", "y", "\\N"], ["11", "z", "w", "\\N"]], str(got))

# ---------- J3 NDJSON & 自动列/未知键 ----------
print("\n[J3] NDJSON 与自动列")
ndjson = "\n".join([
    json.dumps({"id": 20, "name": "n1", "age": 5}),
    "",
    json.dumps({"id": 21, "name": "n2"}),
])
st, raw, r = imp(cid, T, data=ndjson, columns=["id", "name", "age"])
check("J3 NDJSON ok rows=2",
      r.get("ok") is True and r.get("rows") == 2, raw[:200])
got = q(cid, "SELECT id,name,age FROM uvcat_test.%s WHERE id IN (20,21) "
             "ORDER BY id" % T)["rows"]
check("J3 NDJSON 写入正确（缺键 NULL）",
      got == [["20", "n1", "5"], ["21", "n2", "\\N"]], str(got))

auto_text = json.dumps([
    {"id": 30, "name": "a", "age": 7},
    {"id": 31, "name": "b", "age": 8, "bogus_field": 1},
    {"id": 32, "name": "c"},
])
st, raw, r = imp(cid, T, data=auto_text)
check("J3 自动列：列外键跳过、缺键 NULL",
      r.get("ok") is True and r.get("rows") == 2 and r.get("skipped") == 1 and
      len(r.get("errors") or []) >= 1, raw[:240])
got = q(cid, "SELECT id,name,age FROM uvcat_test.%s WHERE id IN (30,31,32) "
             "ORDER BY id" % T)["rows"]
check("J3 自动列写入 30/32，缺 age 为 NULL，31 被跳过",
      got == [["30", "a", "7"], ["32", "c", "\\N"]], str(got))

st, raw, r2 = imp(cid, T, data=auto_text, columns=COLS, strict=True)
got2 = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id IN (30,31,32)" % T)
check("J3 strict 下未知字段失败并回滚（已存在行不变）",
      r2.get("ok") is False and r2.get("error") and
      got2.get("rows") == [["2"]], raw[:240])

# ---------- J4 坏 JSON 记录 / strict 回滚 / dry_run / max_rows ----------
print("\n[J4] 坏记录、strict、dry_run、max_rows")
bad = '[{"id":101,"name":"ok"}, {"id":102,"name":}, {"id":103,"name":"ok3"}]'
st, raw, r = imp(cid, T, data=bad, columns=["id", "name"])
check("J4 坏 JSON 对象跳过并继续（rows=2 skipped=1）",
      r.get("ok") is True and r.get("rows") == 2 and r.get("skipped") == 1 and
      len(r.get("errors") or []) >= 1, raw[:240])
got = q(cid, "SELECT id,name FROM uvcat_test.%s WHERE id IN (101,103) "
             "ORDER BY id" % T)["rows"]
check("J4 好行已写入", got == [["101", "ok"], ["103", "ok3"]], str(got))

st, raw, r = imp(cid, T, data=bad, columns=["id", "name"], strict=True)
got = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id IN (111)" % T)
st2, raw2, r2 = imp(
    cid, T, data='[{"id":111,"name":"a"},{"id":112,"name":}]',
    columns=["id", "name"], strict=True)
cnt = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id IN (111,112)" % T)
check("J4 strict 坏 JSON 失败且整批回滚",
      r2.get("ok") is False and r2.get("error") and
      cnt.get("rows") == [["0"]], raw2[:220])

st, raw, r = imp(cid, T, data=json.dumps([
    {"id": 120, "name": "dry1"}, {"id": 121, "name": "dry2"}]),
    columns=["id", "name"], dry_run=True)
cnt = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id IN (120,121)" % T)
check("J4 dry_run 不写库", r.get("ok") is True and r.get("rows") == 2 and
      cnt.get("rows") == [["0"]], raw[:200])

st, raw, r = imp(cid, T, data=json.dumps([
    {"id": 130, "name": "a"}, {"id": 131, "name": "b"},
    {"id": 132, "name": "c"}, {"id": 133, "name": "d"}]),
    columns=["id", "name"], max_rows=3)
cnt = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id BETWEEN 130 AND 133" % T)
check("J4 超过 max_rows 直接失败且不写入",
      r.get("ok") is False and "max_rows" in (r.get("error") or "") and
      cnt.get("rows") == [["0"]], raw[:240])

# ---------- J5 唯一冲突隔离 ----------
print("\n[J5] 唯一冲突逐行隔离")
dup = json.dumps([{"id": 140, "name": "first"},
                  {"id": 140, "name": "dup"},
                  {"id": 141, "name": "third"}])
st, raw, r = imp(cid, T, data=dup, columns=["id", "name"])
got = q(cid, "SELECT id,name FROM uvcat_test.%s WHERE id IN (140,141) "
             "ORDER BY id" % T)["rows"]
check("J5 非 strict：重复主键跳过坏行，其它行保留",
      r.get("ok") is True and r.get("rows") == 2 and r.get("skipped") == 1 and
      got == [["140", "first"], ["141", "third"]], raw[:240] + " " + str(got))

dup2 = json.dumps([{"id": 150, "name": "a"},
                   {"id": 150, "name": "b"}])
st, raw, r = imp(cid, T, data=dup2, columns=["id", "name"], strict=True)
got = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id=150" % T)
check("J5 strict：冲突整批回滚",
      r.get("ok") is False and r.get("error") and got.get("rows") == [["0"]],
      raw[:240])

# ---------- J6 async + status ----------
print("\n[J6] async 与进度")
st, raw, r = imp(cid, T, data=json.dumps([
    {"id": 160, "name": "a"}, {"id": 161, "name": "b"},
    {"id": 162, "name": "c"}]), columns=["id", "name"],
    **{"async": True}, import_id="impjson-async-1")
check("J6 async 立即 accepted",
      st == 200 and r.get("ok") is True and r.get("accepted") is True and
      r.get("import_id") == "impjson-async-1", raw[:200])
state = ""
last = {}
for _ in range(100):
    _, _, last = get("/api/import/status?id=impjson-async-1")
    state = last.get("state") or ""
    if state in ("done", "failed", "cancelled"):
        break
    time.sleep(0.05)
cnt = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id IN (160,161,162)" % T)
check("J6 status 到 done 且 rows_written=3",
      state == "done" and last.get("rows_written") == 3 and
      last.get("rows_read") == 3, str(last)[:240])
check("J6 数据已落库", cnt.get("rows") == [["3"]], str(cnt.get("rows")))

# ---------- J7 file 参数流式（小 chunk_bytes） ----------
print("\n[J7] file 流式导入")
PATH = "/tmp/uvcat-import-json-test.json"
with open(PATH, "w") as f:
    f.write("[\n")
    for i in range(300):
        if i:
            f.write(",\n")
        f.write(json.dumps({"id": 200 + i, "name": "n%d" % i}))
    f.write("\n]\n")
st, raw, r = imp(cid, T, file=PATH, columns=["id", "name"], chunk_bytes=64)
cnt = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id BETWEEN 200 AND 499" % T)
check("J7 文件 300 行导入成功", r.get("ok") is True and r.get("rows") == 300,
      raw[:220])
check("J7 库内 300 行", cnt.get("rows") == [["300"]], str(cnt.get("rows")))
check("J7 bytes_read 统计了文件字节数", r.get("bytes_read") == 8593,
      str(r.get("bytes_read")))
st, raw, r = imp(cid, T, file=PATH, columns=["id", "name"], max_rows=10)
check("J7 文件 max_rows=10 拒绝", r.get("ok") is False and
      "max_rows" in (r.get("error") or ""), raw[:220])
try:
    os.unlink(PATH)
except OSError:
    pass

# ---------- J8 顶层错误 ----------
print("\n[J8] 顶层 JSON 错误")
for label, data in (
        ("非 JSON 文本", "not json"),
        ("数组元素非对象", "[1,2]"),
        ("对象未闭合", '{"id":1,"name":"x"'),
):
    st, raw, r = imp(cid, T, data=data, columns=["id", "name"])
    check(f"J8 {label} → ok:false + error",
          r.get("ok") is False and r.get("error"), raw[:220])

# ---------- J9 参数校验 ----------
print("\n[J9] 参数校验")
st, raw, _ = post("/api/import/json", {"schema": "uvcat_test", "table": T,
                                      "data": "[]"})
check("J9 缺 connection_id → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": cid, "table": T,
                                      "data": "[]"})
check("J9 缺 schema → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": cid, "schema": "uvcat_test",
                                      "data": "[]"})
check("J9 缺 table → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": cid,
                                      "schema": "uvcat_test", "table": T})
check("J9 缺 data/file → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": cid,
                                      "schema": "uvcat_test", "table": T,
                                      "data": "[]", "file": PATH})
check("J9 data 与 file 同时给 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": "c-nope",
                                      "schema": "uvcat_test", "table": T,
                                      "data": "[]"})
check("J9 未知连接 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": cid,
                                      "schema": "uvcat_test", "table": T,
                                      "data": "[]", "columns": "id"})
check("J9 columns 非数组 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": cid,
                                      "schema": "uvcat_test", "table": T,
                                      "data": "[]", "columns": [""]})
check("J9 columns 空列名 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": cid,
                                      "schema": "uvcat_test", "table": T,
                                      "data": "[]", "columns": ["id", "id"]})
check("J9 columns 重复 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", {"connection_id": cid,
                                      "schema": "uvcat_test", "table": T,
                                      "data": "[]", "dry_run": "yes"})
check("J9 选项类型错误 → 400", st == 400, raw[:160])
st, raw, r = imp(cid, T, data="[]", columns=["no_such_col"])
check("J9 列不存在 → ok:false",
      r.get("ok") is False and "不存在" in (r.get("error") or ""), raw[:220])
st, raw, _ = imp(cid, T, file="/no/such/uvcat.json", columns=["id"])
check("J9 文件不存在 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/import/json", "{bad json")
check("J9 请求体坏 JSON → 400", st == 400, raw[:160])

# ---------- J10 PostgreSQL / SQLite / Redis / Mongo ----------
print("\n[J10] 其它后端")
pc = post("/api/connect", PG)[2]
if check("J10 连接 PG", pc.get("ok") is True, str(pc)[:160]):
    pcid = pc["connection_id"]
    q(pcid, "DROP TABLE IF EXISTS public.uv_ijson_pg")
    q(pcid, "CREATE TABLE public.uv_ijson_pg (id INT PRIMARY KEY, name TEXT, active BOOLEAN, meta TEXT)")
    st, raw, r = post("/api/import/json", {
        "connection_id": pcid, "schema": "public", "table": "uv_ijson_pg",
        "data": json.dumps([
            {"id": 1, "name": "pg", "active": True, "meta": {"k": 1}},
            {"id": 2, "name": "pg2", "active": False, "meta": None},
        ]),
        "columns": ["id", "name", "active", "meta"]})
    check("J10 PG 导入 ok rows=2",
          r.get("ok") is True and r.get("rows") == 2, raw[:220])
    got = q(pcid, "SELECT id,name,active,meta FROM public.uv_ijson_pg ORDER BY id")
    focus = got.get("rows") or []
    check("J10 PG 写入正确（布尔/JSON 文本/空）",
          len(focus) == 2 and focus[0][0] == "1" and focus[0][2] in ("true", "t", "1") and
          focus[0][3] == '{"k":1}' and focus[1][2] in ("false", "f", "0") and
          focus[1][3] == "\\N", str(focus))
    teardown(pcid, "DROP TABLE IF EXISTS public.uv_ijson_pg")

sc = post("/api/connect", SQLITE)[2]
if check("J10 连接 SQLite", sc.get("ok") is True, str(sc)[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_ijson_sqlite")
    q(scid, "CREATE TABLE uv_ijson_sqlite (id INTEGER PRIMARY KEY, name TEXT, active INT, meta TEXT)")
    st, raw, r = post("/api/import/json", {
        "connection_id": scid, "schema": "main", "table": "uv_ijson_sqlite",
        "data": json.dumps([{"id": 1, "name": "sq", "active": True, "meta": [1, 2]}]),
        "columns": ["id", "name", "active", "meta"]})
    check("J10 SQLite 导入 ok rows=1",
          r.get("ok") is True and r.get("rows") == 1, raw[:220])
    got = q(scid, "SELECT id,name,active,meta FROM uv_ijson_sqlite")["rows"]
    check("J10 SQLite 写入正确", got == [["1", "sq", "1", "[1,2]"]], str(got))
    teardown(scid, "DROP TABLE IF EXISTS uv_ijson_sqlite")

for name, spec in (("redis", REDIS), ("mongodb", MONGO)):
    cc = post("/api/connect", spec)[2]
    if not (cc.get("ok") is True):
        print(f"  [SKIP] J10 连接 {name}（服务未启动）")
        continue
    check(f"J10 连接 {name}", True)
    st, raw, r = imp(cc["connection_id"], T, data="[{}]", columns=[])
    check(f"J10 {name} → ok:false",
          r.get("ok") is False and r.get("error"), raw[:220])
    teardown(cc["connection_id"])

teardown(cid, "DROP TABLE IF EXISTS uvcat_test." + T)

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
