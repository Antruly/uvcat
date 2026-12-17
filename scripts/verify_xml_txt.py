#!/usr/bin/env python3
"""XML / TXT 导入导出验收

覆盖：
  POST /api/export：
    format:txt（默认 tab 分隔）、tsv 别名、csv 自定义 delimiter、xml；
    XML 转义、NULL 用 null="true" 标记；非法 delimiter 400。
  POST /api/import/txt：
    tab 默认分隔、自定义 delimiter、file 导入、has_header、null_as_empty、
    dry_run、strict、max_rows、坏行跳过；MySQL/PG 实测。
  POST /api/import/xml：
    <value column="x"> / <col>text</col> 两种行格式、NULL(null="true")、
    空串、实体/CDATA 解码、columns 显式列顺序/子集与多余字段忽略、
    file 导入、dry_run、strict、max_rows、畸形 XML 与无 <row> 报错；
    MySQL/PG 实测。
  Redis 等非 SQL 后端 400 unsupported；参数校验。
"""
from verify_creds import cred as _vc
import csv
import io
import json
import os
import sys
import urllib.error
import urllib.request
import xml.etree.ElementTree as ET

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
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


def post(path, payload, timeout=60, raw=False):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            data = r.read()
            st = r.status
            headers = dict(r.headers.items())
    except urllib.error.HTTPError as e:
        data = e.read()
        st = e.code
        headers = dict(e.headers.items())
    if raw:
        return st, headers, data
    text = data.decode("utf-8", errors="replace")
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


def export(cid, sql, fmt, **kw):
    p = {"connection_id": cid, "sql": sql, "format": fmt, "bom": False}
    p.update(kw)
    return post("/api/export", p, raw=True)


def teardown(cid, drops):
    if cid:
        for sql in drops:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("XML / TXT 导入导出验收")
print("=" * 66)

# ======================= MySQL =======================
print("\n[M] MySQL")
st, raw, cc = post("/api/connect", MYSQL)
if not check("M0 连接 MySQL", cc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = cc["connection_id"]
S = "uvcat_test"
T = "uv_xtbl"
T2 = "uv_xtbl2"
T4 = "uv_xtbl4"
for sql in [f"DROP TABLE IF EXISTS {S}.{T}", f"DROP TABLE IF EXISTS {S}.{T2}",
            f"DROP TABLE IF EXISTS {S}.{T4}",
            f"CREATE TABLE {S}.{T} (id INT PRIMARY KEY, name VARCHAR(64), note VARCHAR(128))",
            f"CREATE TABLE {S}.{T2} (id INT PRIMARY KEY, name VARCHAR(64), note VARCHAR(64))",
            f"CREATE TABLE {S}.{T4} (id INT PRIMARY KEY, name VARCHAR(64), note VARCHAR(64))"]:
    q(cid, sql)
q(cid, f"INSERT INTO {S}.{T} VALUES (?,?,?)", ["1", "Alice", "hello"])
q(cid, f"INSERT INTO {S}.{T} VALUES (?,?,NULL)", ["2", "Bob"])
q(cid, f"INSERT INTO {S}.{T} VALUES (?,?,?)",
  ["3", '<a & "b">', "line1\nline2"])

SQL = f"SELECT id, name, note FROM {S}.{T} ORDER BY id"

# ---- TXT / CSV export ----
st, hdr, body = export(cid, SQL, "txt")
text = body.decode("utf-8")
rows_txt = list(csv.reader(io.StringIO(text), delimiter="\t"))
ct = hdr.get("Content-Type", hdr.get("content-type", ""))
cd = hdr.get("Content-Disposition", hdr.get("content-disposition", ""))
check("E1 TXT 导出：tab 分隔 + 头行 + 3 行",
      st == 200 and len(rows_txt) == 4 and
      rows_txt[0] == ["id", "name", "note"] and
      rows_txt[1] == ["1", "Alice", "hello"] and
      rows_txt[2] == ["2", "Bob", ""] and
      rows_txt[3] == ["3", '<a & "b">', "line1\nline2"], str(rows_txt)[:240])
check("E1 TXT 导出头和文件名",
      "tab-separated-values" in ct and "export.txt" in cd, f"{ct} | {cd}")

st, hdr, body = export(cid, SQL, "tsv")
check("E2 tsv 别名同 TXT 输出",
      st == 200 and body.decode("utf-8") == text, body.decode("utf-8")[:160])

st, hdr, body = export(cid, SQL, "csv", delimiter="|")
rows_pipe = list(csv.reader(io.StringIO(body.decode("utf-8")), delimiter="|"))
check("E3 CSV 自定义 delimiter=|",
      st == 200 and rows_pipe[0] == ["id", "name", "note"] and
      rows_pipe[1] == ["1", "Alice", "hello"] and
      rows_pipe[2] == ["2", "Bob", ""], str(rows_pipe)[:200])

st, hdr, body = export(cid, SQL, "txt", delimiter="ab")
check("E3 非法 delimiter（长度>1）→ 400", st == 400, body.decode()[:160])

# ---- XML export ----
st, hdr, body = export(cid, SQL, "xml")
xml_text = body.decode("utf-8")
root = ET.fromstring(xml_text)
cols = [c.attrib.get("name") for c in root.findall("./columns/column")]
xrows = root.findall("./rows/row")
vals = []
for row in xrows:
    d = {}
    for v in row.findall("value"):
        col = v.attrib.get("column")
        if v.attrib.get("null") == "true":
            d[col] = None
        else:
            d[col] = v.text if v.text is not None else ""
    vals.append(d)
check("E4 XML 导出：列清单 + 3 行 + 转义/文本",
      st == 200 and cols == ["id", "name", "note"] and len(vals) == 3 and
      vals[0] == {"id": "1", "name": "Alice", "note": "hello"} and
      vals[2]["name"] == '<a & "b">' and vals[2]["note"] == "line1\nline2",
      xml_text[:300])
check("E4 XML NULL 标记 null=\"true\"",
      vals[1].get("id") == "2" and vals[1].get("note") is None,
      str(vals[1])[:160])
check("E4 XML Content-Type/文件名",
      "xml" in hdr.get("Content-Type", hdr.get("content-type", "")).lower() and
      "export.xml" in hdr.get("Content-Disposition",
                              hdr.get("content-disposition", "")),
      str(hdr)[:180])

# ---- TXT import ----
st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2,
    "data": "id\tname\tnote\r\n1\tAlice\thello\r\n2\tBob\t\r\n"})
db_rows = rows(cid, f"SELECT id, name, ISNULL(note), note FROM {S}.{T2} ORDER BY id")
check("T1 导入 TXT（默认 tab）：2 行，未加引号空字段→NULL",
      r.get("ok") is True and r.get("rows") == 2 and
      db_rows == [["1", "Alice", "0", "hello"], ["2", "Bob", "1", "\\N"]],
      str(r)[:200] + " " + str(db_rows))

st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2, "delimiter": "|",
    "data": "id|name|note\n3|Carol|hi\n"})
db_rows = rows(cid, f"SELECT id, name, note FROM {S}.{T2} WHERE id=3")
check("T2 自定义分隔符 | 导入成功",
      r.get("ok") is True and r.get("rows") == 1 and
      db_rows == [["3", "Carol", "hi"]], str(r)[:180] + " " + str(db_rows))

st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2, "delimiter": "|",
    "data": "id|name|note\n4|Dave|\n", "null_as_empty": True})
db_rows = rows(cid, f"SELECT id, name, ISNULL(note), note FROM {S}.{T2} WHERE id=4")
check("T2 null_as_empty=true：空字段为空串而非 NULL",
      r.get("ok") is True and db_rows == [["4", "Dave", "0", ""]],
      str(db_rows))

st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2,
    "data": "id\tname\tnote\n5\tEve\te\n6\tF\te\n", "dry_run": True})
cnt = rows(cid, f"SELECT COUNT(*) FROM {S}.{T2}")[0][0]
check("T3 dry_run：rows=2 且不落库",
      r.get("ok") is True and r.get("rows") == 2 and cnt == "4",
      str(r)[:180] + " count=" + str(cnt))

st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2,
    "data": "id\tname\tnote\n7\tOnlyTwo\n", "strict": True})
check("T4 strict 坏行（列数不匹配）→ 失败并回滚",
      r.get("ok") is False and r.get("error"), str(r)[:220])

st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2,
    "data": "id\tname\tnote\n7\tOnlyTwo\n8\tGood\tg\n", "strict": True})
cnt = rows(cid, f"SELECT COUNT(*) FROM {S}.{T2} WHERE id=8")[0][0]
check("T4 strict 回滚：合法行 8 也未写入",
      r.get("ok") is False and cnt == "0", str(r)[:180] + " cnt=" + str(cnt))

st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2,
    "data": "id\tname\tnote\n7\tOnlyTwo\n8\tGood\tg\n"})
cnt = rows(cid, f"SELECT COUNT(*) FROM {S}.{T2} WHERE id=8")[0][0]
check("T4 非 strict 跳过坏行，好行写入",
      r.get("ok") is True and r.get("rows") == 1 and r.get("skipped") == 1 and
      cnt == "1", str(r)[:200])

st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2,
    "data": "id\tname\tnote\n9\tA\ta\n10\tB\tb\n", "max_rows": 1})
check("T5 超过 max_rows → ok:false",
      r.get("ok") is False and "max_rows" in r.get("error", ""), str(r)[:200])

path = "/tmp/uvcat_verify_txt.tsv"
with open(path, "w", encoding="utf-8") as f:
    f.write("id\tname\tnote\n11\tFileA\ta\n12\tFileB\tb\n")
st, raw, r = post("/api/import/txt", {
    "connection_id": cid, "schema": S, "table": T2, "file": path})
os.unlink(path)
cnt = rows(cid, f"SELECT COUNT(*) FROM {S}.{T2} WHERE id IN (11,12)")[0][0]
check("T6 文件导入 TXT：2 行", r.get("ok") is True and r.get("rows") == 2 and cnt == "2",
      str(r)[:180] + " cnt=" + str(cnt))

# ---- XML import ----
st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4, "data": xml_text})
db_rows = rows(cid, f"SELECT id, name, ISNULL(note), note FROM {S}.{T4} ORDER BY id")
check("X1 导入本服务导出的 XML：3 行、转义文本、NULL",
      r.get("ok") is True and r.get("rows") == 3 and
      db_rows == [["1", "Alice", "0", "hello"], ["2", "Bob", "1", "\\N"],
                  ["3", '<a & "b">', "0", "line1\nline2"]],
      str(r)[:200] + " " + str(db_rows))

elem_xml = ("<result><rows>"
            "<row><id>10</id><name>Elem</name></row>"
            "<row><id>11</id><name>Elem2</name><note>hello</note></row>"
            "</rows></result>")
st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4, "data": elem_xml,
    "columns": ["id", "name", "note"]})
db_rows = rows(cid, f"SELECT id, name, ISNULL(note), note FROM {S}.{T4} "
                    f"WHERE id IN (10,11) ORDER BY id")
check("X2 元素名作列 + columns 显式顺序：缺字段→NULL",
      r.get("ok") is True and r.get("rows") == 2 and
      db_rows == [["10", "Elem", "1", "\\N"], ["11", "Elem2", "0", "hello"]],
      str(r)[:200] + " " + str(db_rows))

extra_xml = ("<result><rows>"
             "<row><id>12</id><name>N</name><extra>x</extra></row>"
             "<row><id>13</id><name>M</name><extra>y</extra></row>"
             "</rows></result>")
st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4, "data": extra_xml,
    "columns": ["id", "name"]})
cnt = rows(cid, f"SELECT COUNT(*) FROM {S}.{T4} WHERE id IN (12,13)")[0][0]
check("X3 显式 columns 时多余字段忽略", r.get("ok") is True and r.get("rows") == 2
      and cnt == "2", str(r)[:200])

# 隐式列：首行定义列，后续出现未知字段 → skipped
bad_extra = ("<rows><row><id>14</id><name>K</name></row>"
             "<row><id>15</id><name>L</name><unknown>z</unknown></row></rows>")
st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4, "data": bad_extra})
db_rows = rows(cid, f"SELECT id, name FROM {S}.{T4} WHERE id IN (14,15) ORDER BY id")
check("X4 隐式列：第二行多出未知字段→跳过",
      r.get("ok") is True and r.get("rows") == 1 and r.get("skipped") == 1 and
      db_rows == [["14", "K"]], str(r)[:220] + " " + str(db_rows))

st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4,
    "data": "<row><id>16</id><name>P</name></row>", "dry_run": True})
cnt = rows(cid, f"SELECT COUNT(*) FROM {S}.{T4} WHERE id=16")[0][0]
check("X5 dry_run：rows=1 且不落库", r.get("ok") is True and r.get("rows") == 1
      and cnt == "0", str(r)[:180])

st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4,
    "data": "<rows><row><id>17</id><name>Q</name></row>"
            "<row><id>18</id><name>R</name></row></rows>", "max_rows": 1})
check("X6 超过 max_rows → ok:false",
      r.get("ok") is False and "max_rows" in r.get("error", ""), str(r)[:180])

st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4,
    "data": "<result><rows><row><id>19</id><name>Entity &amp; &lt;x&gt;</name>"
            "<note><![CDATA[<raw & text>]]></note></row></rows></result>"})
db_rows = rows(cid, f"SELECT id, name, note FROM {S}.{T4} WHERE id=19")
check("X7 实体与 CDATA 解码",
      r.get("ok") is True and db_rows == [["19", "Entity & <x>", "<raw & text>"]],
      str(r)[:180] + " " + str(db_rows))

st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4,
    "data": "<result><rows><row><id>20</id>"})
check("X8 畸形 XML（未闭合）→ ok:false 且含 XML",
      r.get("ok") is False and "XML" in r.get("error", ""), str(r)[:220])

st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4,
    "data": "<result><rows></rows></result>"})
check("X8 无 <row> → ok:false 且提示",
      r.get("ok") is False and "row" in r.get("error", "").lower(), str(r)[:220])

path = "/tmp/uvcat_verify_xml.xml"
with open(path, "w", encoding="utf-8") as f:
    f.write("<row><id>21</id><name>FileX</name><note>fx</note></row>")
st, raw, r = post("/api/import/xml", {
    "connection_id": cid, "schema": S, "table": T4, "file": path})
os.unlink(path)
db_rows = rows(cid, f"SELECT id, name, note FROM {S}.{T4} WHERE id=21")
check("X9 文件导入 XML", r.get("ok") is True and r.get("rows") == 1 and
      db_rows == [["21", "FileX", "fx"]], str(r)[:180] + " " + str(db_rows))

# ---- 参数校验 ----
st, raw, _ = post("/api/import/txt", {"schema": S, "table": T2, "data": "x"})
check("V1 import/txt 缺 connection_id → 400", st == 400, raw[:140])
st, raw, _ = post("/api/import/txt", {"connection_id": cid, "schema": S,
                                      "table": T2})
check("V1 import/txt 缺 data/file → 400", st == 400, raw[:140])
st, raw, _ = post("/api/import/txt", {"connection_id": cid, "schema": S,
                                      "table": T2, "data": "x",
                                      "delimiter": "too-long"})
check("V1 非法 delimiter → 400", st == 400, raw[:140])
st, raw, _ = post("/api/import/xml", {"connection_id": cid, "schema": S,
                                      "table": T4})
check("V1 import/xml 缺 data/file → 400", st == 400, raw[:140])
st, raw, _ = post("/api/import/xml", {"connection_id": "c-nope", "schema": S,
                                      "table": T4, "data": "<row/>"})
check("V1 未知连接 → 400", st == 400, raw[:140])

rc = post("/api/connect", REDIS)[2]
if rc.get("ok"):
    rcid = rc["connection_id"]
    st, raw, r = post("/api/import/txt", {"connection_id": rcid, "schema": "0",
                                          "table": "x", "data": "a\tb\n"})
    check("V2 Redis import/txt → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    st, raw, r = post("/api/import/xml", {"connection_id": rcid, "schema": "0",
                                          "table": "x", "data": "<row/>"})
    check("V2 Redis import/xml → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": rcid})

teardown(cid, [f"DROP TABLE IF EXISTS {S}.{T}", f"DROP TABLE IF EXISTS {S}.{T2}",
               f"DROP TABLE IF EXISTS {S}.{T4}"])

# ======================= PostgreSQL =======================
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    for sql in ["DROP TABLE IF EXISTS public.uv_xtbl_pg",
                "DROP TABLE IF EXISTS public.uv_xtbl_pg2",
                "CREATE TABLE public.uv_xtbl_pg (id int PRIMARY KEY, name text, note text)",
                "CREATE TABLE public.uv_xtbl_pg2 (id int PRIMARY KEY, name text, note text)",
                "INSERT INTO public.uv_xtbl_pg VALUES (1,'Alice','hello'),"
                "(2,'Bob',NULL)"]:
        q(pcid, sql)
    st, hdr, body = export(pcid, "SELECT id, name, note FROM public.uv_xtbl_pg ORDER BY id", "xml")
    pxml = body.decode("utf-8")
    st2, raw2, r2 = post("/api/import/xml", {
        "connection_id": pcid, "schema": "public", "table": "uv_xtbl_pg2",
        "data": pxml})
    db_rows = rows(pcid, "SELECT id, name, note FROM public.uv_xtbl_pg2 ORDER BY id")
    check("P1 PG XML 导出→导入（NULL 保留）",
          st == 200 and r2.get("ok") is True and r2.get("rows") == 2 and
          db_rows == [["1", "Alice", "hello"], ["2", "Bob", "\\N"]],
          str(r2)[:200] + " " + str(db_rows))
    st, hdr, body = export(pcid, "SELECT id, name FROM public.uv_xtbl_pg ORDER BY id", "txt")
    q(pcid, "TRUNCATE public.uv_xtbl_pg2")
    st2, raw2, r2 = post("/api/import/txt", {
        "connection_id": pcid, "schema": "public", "table": "uv_xtbl_pg2",
        "data": body.decode("utf-8")})
    check("P2 PG TXT 导出→导入", st == 200 and r2.get("ok") is True and
          r2.get("rows") == 2, raw2[:200])
    teardown(pcid, ["DROP TABLE IF EXISTS public.uv_xtbl_pg",
                    "DROP TABLE IF EXISTS public.uv_xtbl_pg2"])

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
