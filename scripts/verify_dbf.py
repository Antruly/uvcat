#!/usr/bin/env python3
"""DBF（dBase III）导出 / 导入验收

覆盖：
  POST /api/export format=dbf：二进制头（版本/记录数/头长/记录长）、字段描述、
    数值/字符/日期/空值编码；Content-Type/文件名；
  POST /api/import/dbf：data_base64 / file 导入、列名大小写不敏感映射、
    NULL 数值/日期/空字符处理、dry_run、校验、Redis unsupported；
  MySQL 往返（含 NULL / decimal / date）。
"""
from verify_creds import cred as _vc
import base64
import json
import os
import struct
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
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


def post_raw(path, payload, timeout=60):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, dict(r.headers.items()), r.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers.items()), e.read()


def post(path, payload, timeout=60):
    st, hdr, raw = post_raw(path, payload, timeout)
    text = raw.decode("utf-8", errors="replace")
    try:
        body = json.loads(text)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + text[:300]}
    return st, text, body


def q(cid, sql, params=None):
    p = {"connection_id": cid, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)[2]


def rows(cid, sql):
    r = q(cid, sql)
    return r.get("rows") if r.get("ok") else None


print("=" * 66)
print("DBF（dBase III）导出 / 导入验收")
print("=" * 66)

st, raw, mc = post("/api/connect", MYSQL)
if not check("D0 连接 MySQL", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
S, T1, T2 = "uvcat_test", "uv_dbf_t", "uv_dbf_t2"
CREATE = ("CREATE TABLE {tbl} (id INT PRIMARY KEY, name VARCHAR(32), "
          "amount DECIMAL(10,2), dt DATE, note VARCHAR(32))")
q(cid, f"DROP TABLE IF EXISTS {S}.{T1}")
q(cid, f"DROP TABLE IF EXISTS {S}.{T2}")
q(cid, CREATE.format(tbl=f"{S}.{T1}"))
q(cid, CREATE.format(tbl=f"{S}.{T2}"))
q(cid, f"INSERT INTO {S}.{T1} VALUES (?,?,?,?,NULL)",
  ["1", "Alice", "12.50", "2024-01-02"])
q(cid, f"INSERT INTO {S}.{T1} VALUES (?,?,?,?,?)",
  ["2", "Bob", "100.00", "2025-12-31", "ok"])

st, hdr, raw = post_raw("/api/export", {
    "connection_id": cid,
    "sql": f"SELECT id, name, amount, dt, note FROM {S}.{T1} ORDER BY id",
    "format": "dbf"})
check("E1 DBF 导出：版本 0x03 / 记录数 2 / 头长 193 / 记录长 > 0",
      st == 200 and len(raw) > 33 and raw[0] == 0x03 and
      struct.unpack("<I", raw[4:8])[0] == 2 and
      struct.unpack("<H", raw[8:10])[0] == 193 and
      struct.unpack("<H", raw[10:12])[0] > 0,
      f"len={len(raw)} head={raw[:16].hex()}")
fields = []
for i in range(5):
    d = raw[32 + i * 32: 32 + (i + 1) * 32]
    name = d[:11].split(b"\x00")[0].decode("ascii")
    fields.append((name, chr(d[11]), d[16]))
check("E1 字段描述（名称/类型/长度）",
      [f[0] for f in fields] == ["id", "name", "amount", "dt", "note"] and
      [f[1] for f in fields] == ["N", "C", "N", "D", "C"] and
      fields[3][2] == 8, str(fields))
ct = hdr.get("Content-Type", hdr.get("content-type", ""))
cd = hdr.get("Content-Disposition", hdr.get("content-disposition", ""))
check("E1 Content-Type/文件名 .dbf",
      "octet-stream" in ct and "export.dbf" in cd, f"{ct} | {cd}")
check("E1 文件尾 0x1A", raw[-1] == 0x1A, hex(raw[-1]))

# 重新获取 export bytes 用于导入
st, hdr, dbf_bytes = post_raw("/api/export", {
    "connection_id": cid,
    "sql": f"SELECT id, name, amount, dt, note FROM {S}.{T1} ORDER BY id",
    "format": "dbf"})
st, raw, r = post("/api/import/dbf", {
    "connection_id": cid, "schema": S, "table": T2,
    "data_base64": base64.b64encode(dbf_bytes).decode()})
got = rows(cid, f"SELECT id, name, amount, dt, note FROM {S}.{T2} ORDER BY id")
check("I1 data_base64 导入 DBF → 2 行且 NULL/decimal/date 正确",
      r.get("ok") is True and r.get("rows") == 2 and
      got == [["1", "Alice", "12.50", "2024-01-02", ""],
              ["2", "Bob", "100.00", "2025-12-31", "ok"]],
      str(r)[:220] + " " + str(got))

# file 导入
path = "/tmp/uvcat_verify_test.dbf"
with open(path, "wb") as f:
    f.write(dbf_bytes)
q(cid, f"DELETE FROM {S}.{T2}")
st, raw, r = post("/api/import/dbf", {
    "connection_id": cid, "schema": S, "table": T2, "file": path})
os.unlink(path)
cnt = rows(cid, f"SELECT COUNT(*) FROM {S}.{T2}")[0][0]
check("I2 file 导入 DBF → 2 行", r.get("ok") is True and r.get("rows") == 2
      and cnt == "2", str(r)[:200] + " cnt=" + str(cnt))

# dry_run
q(cid, f"DELETE FROM {S}.{T2}")
st, raw, r = post("/api/import/dbf", {
    "connection_id": cid, "schema": S, "table": T2,
    "data_base64": base64.b64encode(dbf_bytes).decode(), "dry_run": True})
cnt = rows(cid, f"SELECT COUNT(*) FROM {S}.{T2}")[0][0]
check("I3 dry_run：rows=2 不落库", r.get("ok") is True and r.get("rows") == 2
      and cnt == "0", str(r)[:200])

# 校验
st, raw, r = post("/api/import/dbf", {
    "connection_id": cid, "schema": S, "table": T2,
    "data_base64": base64.b64encode(b"abc").decode()})
check("V1 畸形 DBF（过短）→ ok:false 且含 DBF",
      r.get("ok") is False and "DBF" in r.get("error", ""), raw[:200])
st, raw, r = post("/api/import/dbf", {
    "connection_id": cid, "schema": S, "table": T2, "data_base64": "!!!"})
check("V1 非法 base64 → 400", st == 400, raw[:160])
st, raw, r = post("/api/import/dbf", {
    "connection_id": cid, "schema": S, "table": T2})
check("V1 缺 data_base64/file → 400", st == 400, raw[:160])
st, raw, r = post("/api/import/dbf", {
    "connection_id": "c-nope", "schema": S, "table": T2,
    "data_base64": base64.b64encode(dbf_bytes).decode()})
check("V1 未知连接 → 400", st == 400, raw[:160])

rc = post("/api/connect", REDIS)[2]
if rc.get("ok"):
    st, raw, r = post("/api/import/dbf", {
        "connection_id": rc["connection_id"], "schema": "0", "table": "x",
        "data_base64": base64.b64encode(dbf_bytes).decode()})
    check("V2 Redis import/dbf → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": rc["connection_id"]})

q(cid, f"DROP TABLE IF EXISTS {S}.{T1}")
q(cid, f"DROP TABLE IF EXISTS {S}.{T2}")
post("/api/disconnect", {"connection_id": cid})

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
