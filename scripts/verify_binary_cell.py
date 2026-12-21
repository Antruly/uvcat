#!/usr/bin/env python3
"""二进制单元格（BLOB）读写验收

覆盖：
  POST /api/cell/blob：
    1. json（默认）→ base64 + size / row / column / column_index / is_null；
    2. raw → application/octet-stream 原始字节 + Content-Disposition + X-Uvcat-Cell-Size；
    3. hex → text/plain 小写十六进制；
    4. column 支持列名（大小写不敏感兜底）与 0 基下标；row 选择多行结果；
    5. NULL 单元格：json 回 is_null:true，raw/hex 回 400 code:"null"；
    6. 错误：越界 row/column、查询失败、max_bytes 超限（413）、参数校验。
  POST /api/edit/blob：
    7. 写入二进制（base64）→ UPDATE 用后端原生字面量，读回字节一致；
    8. preview 只回 SQL 不改库；is_null:true 置 NULL；空值；
    9. 定位键缺失且 force=false 拒绝；列不存在 / base64 非法 / 键值不匹配 / 未知连接等校验；
 10. PostgreSQL bytea、SQLite BLOB 同样可读写；Redis/Mongo unsupported。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
"""
from verify_creds import cred as _vc
import base64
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
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_blob_test.db"}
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


def _raw_request(path, payload):
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(API + path, data=data,
                                 headers={"Content-Type": "application/json"},
                                 method="POST")
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, dict(r.headers.items()), r.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers.items()), e.read()
    except Exception as e:
        return 0, {}, str(e).encode()


def post(path, payload, timeout=60):
    st, hdr, raw = _raw_request(path, payload)
    text = raw.decode("utf-8", errors="replace")
    try:
        body = json.loads(text)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + text[:300]}
    return st, text, body


def get(path):
    req = urllib.request.Request(API + path, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            raw = r.read().decode()
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        status = e.code
    try:
        return status, raw, json.loads(raw)
    except Exception:
        return status, raw, {"ok": False}


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def fetch(cid, sql, column="b", **kw):
    payload = {"connection_id": cid, "sql": sql, "column": column}
    payload.update(kw)
    return post("/api/cell/blob", payload)


def fetch_raw(cid, sql, column="b", **kw):
    payload = {"connection_id": cid, "sql": sql, "column": column,
               "format": "raw"}
    payload.update(kw)
    return _raw_request("/api/cell/blob", payload)


def put_blob(cid, schema, table, column, key_cols, key_vals, data,
             **kw):
    payload = {"connection_id": cid, "schema": schema, "table": table,
               "column": column, "key_columns": key_cols,
               "key_values": key_vals,
               "value_base64": base64.b64encode(data).decode()}
    payload.update(kw)
    return post("/api/edit/blob", payload)


def teardown(cid, sql=None):
    if cid:
        if sql:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("二进制单元格（BLOB）读写验收")
print("=" * 66)

# ---------- B0 准备 ----------
print("\n[B0] 准备表")
c = post("/api/connect", MYSQL)[2]
if not check("B0 连接 MySQL", c.get("ok") is True, str(c)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = c["connection_id"]
T = "uv_blob_t"
q(cid, "DROP TABLE IF EXISTS uvcat_test." + T)
r = q(cid, "CREATE TABLE uvcat_test.%s (id INT PRIMARY KEY, b BLOB, note VARCHAR(32))" % T)
check("B0 建表", r.get("ok") is True, str(r)[:120])
q(cid, "INSERT INTO uvcat_test.%s VALUES "
       "(1, UNHEX('00FF4142'), 'bin1'), (2, NULL, 'nullrow'), "
       "(3, UNHEX('68656C6C6F'), 'hello')" % T)

# ---------- B1 json base64 ----------
print("\n[B1] 取二进制：json/base64")
SQL1 = "SELECT b FROM uvcat_test.%s WHERE id=1" % T
st, raw, r = fetch(cid, SQL1)
check("B1 ok:true 且 base64 与原字节一致",
      st == 200 and r.get("ok") is True and
      base64.b64decode(r.get("base64", "")) == bytes([0, 0xFF, 0x41, 0x42]),
      raw[:240])
check("B1 元数据：size=4 row=0 column=b column_index=0 is_null=false",
      r.get("size") == 4 and r.get("row") == 0 and r.get("column") == "b" and
      r.get("column_index") == 0 and r.get("is_null") is False, raw[:240])

st, raw, r = fetch(cid, SQL1, column="B")
check("B1 列名大小写不敏感兜底", r.get("ok") is True and r.get("size") == 4,
      raw[:160])
st, raw, r = fetch(cid, SQL1, column=0)
check("B1 column 用 0 基下标", r.get("ok") is True and r.get("column") == "b",
      raw[:160])

# 多行 + row 选择
SQLM = "SELECT id, b FROM uvcat_test.%s ORDER BY id" % T
st, raw, r = fetch(cid, SQLM, column="b", row=2)
check("B1 多行结果 row=2 → hello",
      r.get("ok") is True and base64.b64decode(r.get("base64", "")) == b"hello",
      raw[:200])

# ---------- B2 raw / hex ----------
print("\n[B2] 取二进制：raw / hex")
st, hdr, body = fetch_raw(cid, SQL1, filename="bin.dat")
ct = hdr.get("Content-Type", hdr.get("content-type", ""))
cd = hdr.get("Content-Disposition", hdr.get("content-disposition", ""))
size_h = hdr.get("X-Uvcat-Cell-Size", hdr.get("x-uvcat-cell-size", ""))
check("B2 raw 返回原始字节 00 FF 41 42",
      st == 200 and body == bytes([0, 0xFF, 0x41, 0x42]), f"{st} {body!r}")
check("B2 raw 头：application/octet-stream + 文件名 + 大小",
      "application/octet-stream" in ct and 'filename="bin.dat"' in cd and
      size_h == "4", f"{ct} | {cd} | {size_h}")

st, hdr, body = fetch_raw(cid, SQL1, filename='evil"\r\nX: y')
check("B2 raw 文件名去除引号/CR/LF",
      st == 200 and "evilX: y" in hdr.get("Content-Disposition",
                                          hdr.get("content-disposition", "")),
      str(hdr.get("Content-Disposition", hdr.get("content-disposition", ""))))

st, raw, r = fetch(cid, SQL1, format="hex")
check("B2 hex 返回小写十六进制文本",
      st == 200 and raw == "00ff4142", raw[:120])

# ---------- B3 NULL / 越界 / 错误 ----------
print("\n[B3] NULL / 越界 / 查询错误")
st, raw, r = fetch(cid, "SELECT b FROM uvcat_test.%s WHERE id=2" % T)
check("B3 NULL → json is_null:true size=0 base64=''",
      st == 200 and r.get("ok") is True and r.get("is_null") is True and
      r.get("size") == 0 and r.get("base64") == "", raw[:220])
st, hdr, body = fetch_raw(cid, "SELECT b FROM uvcat_test.%s WHERE id=2" % T)
j = json.loads(body.decode())
check("B3 NULL → raw 400 code:null",
      st == 400 and j.get("ok") is False and j.get("code") == "null", str(j)[:200])
st, raw, r = fetch(cid, "SELECT b FROM uvcat_test.%s WHERE id=2" % T,
                   format="hex")
check("B3 NULL → hex 400 code:null",
      st == 400 and r.get("code") == "null", raw[:200])

st, raw, r = fetch(cid, SQL1, row=9)
check("B3 row 越界 → 404 row_out_of_range",
      st == 404 and r.get("code") == "row_out_of_range", raw[:200])
st, raw, r = fetch(cid, SQL1, column="nope")
check("B3 列不存在 → 404 column_not_found",
      st == 404 and r.get("code") == "column_not_found", raw[:200])
st, raw, r = fetch(cid, SQL1, column=5)
check("B3 列下标越界 → 404", st == 404 and r.get("code") == "column_not_found",
      raw[:200])
st, raw, r = fetch(cid, "SELECT * FROM no_such_table_xyz")
check("B3 查询失败 → 400 query_failed",
      st == 400 and r.get("code") == "query_failed", raw[:200])
st, raw, r = fetch(cid, SQL1, max_bytes=2)
check("B3 超过 max_bytes → 413 too_large",
      st == 413 and r.get("code") == "too_large", raw[:200])
st, raw, r = fetch(cid, SQL1, max_bytes=4)
check("B3 恰好等于 max_bytes 允许", st == 200 and r.get("size") == 4, raw[:160])

# ---------- B4 参数校验 (cell/blob) ----------
print("\n[B4] cell/blob 参数校验")
st, raw, _ = post("/api/cell/blob", {"sql": SQL1, "column": "b"})
check("B4 缺 connection_id → 400", st == 400, raw[:140])
st, raw, _ = post("/api/cell/blob", {"connection_id": cid, "column": "b"})
check("B4 缺 sql → 400", st == 400, raw[:140])
st, raw, _ = post("/api/cell/blob", {"connection_id": cid, "sql": SQL1})
check("B4 缺 column → 400", st == 400, raw[:140])
st, raw, _ = post("/api/cell/blob", {"connection_id": "c-nope", "sql": SQL1,
                                     "column": "b"})
check("B4 未知连接 → 400", st == 400, raw[:140])
st, raw, _ = fetch(cid, SQL1, format="pdf")
check("B4 非法 format → 400", st == 400, raw[:140])
st, raw, _ = fetch(cid, SQL1, row=-1)
check("B4 负数 row → 400", st == 400, raw[:140])
st, raw, _ = fetch(cid, SQL1, params="x")
check("B4 params 非数组 → 400", st == 400, raw[:140])
st, raw, _ = fetch(cid, SQL1, params=[1])
check("B4 params 元素非字符串 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/cell/blob", "{bad json")
check("B4 坏 JSON → 400", st == 400, raw[:140])

# ---------- B5 edit/blob 写入 / preview / null ----------
print("\n[B5] edit/blob 写入")
DATA = bytes([0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x7F])
st, raw, r = put_blob(cid, "uvcat_test", T, "b", ["id"], ["3"], DATA)
check("B5 写入 ok:true affected=1 sql 含 X'..'",
      st == 200 and r.get("ok") is True and r.get("affected") == 1 and
      "X'" in r.get("sql", ""), raw[:240])
got = q(cid, "SELECT HEX(b) FROM uvcat_test.%s WHERE id=3" % T)["rows"]
check("B5 库内为 DEADBEEF007F", got == [["DEADBEEF007F"]], str(got))
st, hdr, body = fetch_raw(cid, SQL1.replace("id=1", "id=3"))
check("B5 读回原始字节一致", st == 200 and body == DATA, repr(body))

st, raw, r = put_blob(cid, "uvcat_test", T, "b", ["id"], ["3"], b"NEWVAL",
                      preview=True)
got = q(cid, "SELECT HEX(b) FROM uvcat_test.%s WHERE id=3" % T)["rows"]
check("B5 preview 只回 SQL 不改库",
      r.get("ok") is True and r.get("affected") == 0 and
      "X'4e455756414c'" in r.get("sql", "") and got == [["DEADBEEF007F"]],
      raw[:240] + " " + str(got))

st, raw, r = post("/api/edit/blob", {
    "connection_id": cid, "schema": "uvcat_test", "table": T,
    "column": "b", "key_columns": ["id"], "key_values": ["1"],
    "is_null": True})
got = q(cid, "SELECT COUNT(*) FROM uvcat_test.%s WHERE id=1 AND b IS NULL" % T)["rows"]
check("B5 is_null:true 置 NULL",
      r.get("ok") is True and r.get("affected") == 1 and got == [["1"]],
      raw[:220] + " " + str(got))

# 空内容
st, raw, r = put_blob(cid, "uvcat_test", T, "b", ["id"], ["1"], b"")
st2, raw2, r2 = fetch(cid, SQL1)
check("B5 写入空字节 → size=0 is_null=false",
      r.get("ok") is True and r2.get("ok") is True and r2.get("size") == 0 and
      r2.get("is_null") is False, raw[:160] + " " + raw2[:160])

# ---------- B6 edit/blob 校验 ----------
print("\n[B6] edit/blob 校验")
st, raw, r = post("/api/edit/blob", {
    "connection_id": cid, "schema": "uvcat_test", "table": T, "column": "b",
    "key_columns": ["id"], "key_values": ["1"],
    "value_base64": "!!!not-base64"})
check("B6 非法 base64 → 400", st == 400, raw[:180])
st, raw, r = post("/api/edit/blob", {
    "connection_id": cid, "schema": "uvcat_test", "table": T, "column": "b",
    "key_columns": ["id"], "key_values": ["1"]})
check("B6 缺 value_base64 → 400", st == 400, raw[:160])
st, raw, r = post("/api/edit/blob", {
    "connection_id": "c-nope", "schema": "uvcat_test", "table": T,
    "column": "b", "key_columns": ["id"], "key_values": ["1"],
    "is_null": True})
check("B6 未知连接 → 400", st == 400, raw[:160])
st, raw, r = post("/api/edit/blob", {
    "connection_id": cid, "schema": "uvcat_test", "table": T, "column": "b",
    "value_base64": base64.b64encode(b"x").decode()})
check("B6 缺定位键且 force=false → ok:false 定位键",
      r.get("ok") is False and "定位键" in r.get("error", ""), raw[:200])
st, raw, r = post("/api/edit/blob", {
    "connection_id": cid, "schema": "uvcat_test", "table": T, "column": "b",
    "key_columns": ["id"], "key_values": [],
    "value_base64": base64.b64encode(b"x").decode()})
check("B6 key_columns/key_values 数量不一致 → ok:false",
      r.get("ok") is False and "数量不一致" in r.get("error", ""), raw[:200])
st, raw, r = post("/api/edit/blob", {
    "connection_id": cid, "schema": "uvcat_test", "table": T,
    "column": "no_such_col", "key_columns": ["id"], "key_values": ["1"],
    "is_null": True})
check("B6 列不存在 → ok:false",
      r.get("ok") is False and "列不存在" in r.get("error", ""), raw[:200])
st, raw, _ = post("/api/edit/blob", {"connection_id": cid, "schema": "uvcat_test",
                                     "table": T})
check("B6 缺 column → 400", st == 400, raw[:160])

# ---------- B7 PostgreSQL / SQLite ----------
print("\n[B7] PostgreSQL / SQLite")
pc = post("/api/connect", PG)[2]
if check("B7 连接 PG", pc.get("ok") is True, str(pc)[:160]):
    pcid = pc["connection_id"]
    q(pcid, "DROP TABLE IF EXISTS public.uv_blob_pg")
    q(pcid, "CREATE TABLE public.uv_blob_pg (id INT PRIMARY KEY, b BYTEA)")
    q(pcid, "INSERT INTO public.uv_blob_pg VALUES (1, decode('00ff4142','hex'))")
    st, hdr, body = fetch_raw(pcid, "SELECT b FROM public.uv_blob_pg WHERE id=1",
                              filename="pg.bin")
    check("B7 PG raw 读回字节一致",
          st == 200 and body == bytes([0, 0xFF, 0x41, 0x42]), f"{st} {body!r}")
    st, raw, r = put_blob(pcid, "public", "uv_blob_pg", "b", ["id"], ["1"],
                          bytes([0xCA, 0xFE]))
    hexv = q(pcid, "SELECT encode(b,'hex') FROM public.uv_blob_pg WHERE id=1")["rows"]
    check("B7 PG 写入 decode('cafe','hex') 生效",
          r.get("ok") is True and "decode('cafe','hex')" in r.get("sql", "") and
          hexv == [["cafe"]], raw[:200] + " " + str(hexv))
    st, raw, r = post("/api/edit/blob", {
        "connection_id": pcid, "schema": "public", "table": "uv_blob_pg",
        "column": "b", "key_columns": ["id"], "key_values": ["1"],
        "is_null": True})
    is_null = q(pcid, "SELECT b IS NULL FROM public.uv_blob_pg WHERE id=1")["rows"]
    check("B7 PG 置 NULL", r.get("ok") is True and is_null in ([["true"]], [["t"]], [["1"]]),
          str(is_null))
    teardown(pcid, "DROP TABLE IF EXISTS public.uv_blob_pg")

sc = post("/api/connect", SQLITE)[2]
if check("B7 连接 SQLite", sc.get("ok") is True, str(sc)[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_blob_sqlite")
    q(scid, "CREATE TABLE uv_blob_sqlite (id INTEGER PRIMARY KEY, b BLOB)")
    q(scid, "INSERT INTO uv_blob_sqlite VALUES (1, X'00ff4142')")
    st, hdr, body = fetch_raw(scid, "SELECT b FROM uv_blob_sqlite WHERE id=1")
    check("B7 SQLite raw 读回字节一致",
          st == 200 and body == bytes([0, 0xFF, 0x41, 0x42]), f"{st} {body!r}")
    st, raw, r = put_blob(scid, "main", "uv_blob_sqlite", "b", ["id"], ["1"],
                          b"SQLiteBlob")
    hexv = q(scid, "SELECT hex(b) FROM uv_blob_sqlite WHERE id=1")["rows"]
    check("B7 SQLite 写入生效",
          r.get("ok") is True and "X'" in r.get("sql", "") and
          hexv == [[b"SQLiteBlob".hex().upper()]], raw[:200] + " " + str(hexv))
    teardown(scid, "DROP TABLE IF EXISTS uv_blob_sqlite")

# ---------- B7b SQL Server / Oracle（ODBC，容器不在则 SKIP）----------
print("\n[B7b] SQL Server / Oracle")
ODBC_CASES = [
    ("sqlserver", {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                   "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"),
                   "database": "master"}, "dbo", "uv_blob_odbc",
     "VARBINARY(MAX)"),
    ("oracle", {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
                "database": "ORCLPDB"}, "SYSTEM", "UV_BLOB_ODBC", "BLOB"),
]
for name, spec, schema, tbl, btype in ODBC_CASES:
    cc = post("/api/connect", spec)[2]
    if not cc.get("ok"):
        print(f"  [SKIP] B7b 连接 {name}（容器未启动）")
        continue
    ocid = cc["connection_id"]
    q(ocid, f"DROP TABLE {schema}.{tbl}")
    r = q(ocid, f"CREATE TABLE {schema}.{tbl} (id INT PRIMARY KEY, b {btype})")
    if not check(f"B7b 建表 {name}", r.get("ok") is True, str(r)[:140]):
        teardown(ocid)
        continue
    q(ocid, f"INSERT INTO {schema}.{tbl} (id, b) VALUES (1, NULL)")
    st, raw, r = put_blob(ocid, schema, tbl, "b", ["id"], ["1"],
                          bytes([0, 0xFF, 0x41, 0x42]))
    check(f"B7b {name} 写入二进制成功",
          r.get("ok") is True and r.get("affected") == 1, raw[:200])
    st, hdr, body = fetch_raw(
        ocid, f"SELECT b FROM {schema}.{tbl} WHERE id=1", column="b")
    check(f"B7b {name} 读回原始字节一致",
          st == 200 and body == bytes([0, 0xFF, 0x41, 0x42]), f"{st} {body!r}")
    q(ocid, f"DROP TABLE {schema}.{tbl}")
    teardown(ocid)

# ---------- B8 Redis / Mongo unsupported ----------
print("\n[B8] Redis / MongoDB")
for name, spec in (("redis", REDIS), ("mongodb", MONGO)):
    cc = post("/api/connect", spec)[2]
    if not (cc.get("ok") is True):
        print(f"  [SKIP] B8 连接 {name}（服务未启动）")
        continue
    check(f"B8 连接 {name}", True)
    rc = cc["connection_id"]
    st, raw, r = post("/api/cell/blob", {
        "connection_id": rc, "sql": "SELECT 1", "column": 0})
    check(f"B8 {name} cell/blob → ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    st, raw, r = post("/api/edit/blob", {
        "connection_id": rc, "schema": "s", "table": "t", "column": "b",
        "is_null": True})
    check(f"B8 {name} edit/blob → ok:false",
          r.get("ok") is False and r.get("error"), raw[:200])
    teardown(rc)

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
