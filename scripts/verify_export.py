#!/usr/bin/env python3
"""XLSX 导出验收（POST /api/export/xlsx）。

依赖与其它套件相同的 MySQL 容器：
  devdb-mysql 127.0.0.1:3306（dev / ***, uvcat_test）

覆盖：
  1. 1000 行 × 5 列导出：解包断言 sheet1.xml 的 row 计数 = 1001，表头单元格
     文本与查询列名逐字相同；Content-Type / Content-Disposition 正确
     （文件名形如 <schema>_<table|query>_<时间戳>.xlsx）。
  2. 中文列名与中文值：XML 里是 UTF-8 原文，不是实体转义。
  3. 空结果集：导出成功、只有表头行。
  4. NULL 留空（不写 <v>，也不写成字符串 "NULL"）、数字写 <v>。
  5. 超过 32767 字符的单元格截断到 32767，并带 X-Uvcat-Truncated-Cells 计数。
  6. 表名模式（schema+table）与 columns 投影、未知列报错。
  7. 内存峰值：1000 行 × 5 列（每格 ~1.2 KB 文本）导出期间进程 RSS 增量
     不超过 32 MiB —— 验证 sheet 是分批生成/压缩的，不是整张表拼成一个串。
  8. openpyxl 能打开导出的文件；本机没装 openpyxl 时这一条 SKIP 并打印原因。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
"""
from verify_creds import cred as _vc
import io
import json
import re
import sys
import threading
import time
import urllib.error
import urllib.request
import zipfile

try:
    import openpyxl  # noqa: F401  （只用来决定第 8 组用例跑不跑）
    HAVE_OPENPYXL = True
    OPENPYXL_ERR = ""
except Exception as e:  # ImportError 及其它（比如依赖坏了）都按「没装」处理
    HAVE_OPENPYXL = False
    OPENPYXL_ERR = f"{type(e).__name__}: {e}"

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
CONN = None
PASS, FAIL, SKIP = [], [], []

CT = ("application/vnd.openxmlformats-officedocument"
      ".spreadsheetml.sheet")


def post_raw(path, payload):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=300) as r:
            return r.status, dict(r.headers), r.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def post_json(path, payload):
    status, _, body = post_raw(path, payload)
    try:
        return status, json.loads(body)
    except json.JSONDecodeError:
        return status, {"ok": False, "error": body[:200].decode("utf-8", "replace")}


def q(sql):
    return post_json("/api/query", {"connection_id": CONN, "sql": sql})[1]


def xlsx(payload):
    """导出并解包；返回 (status, headers, zipfile 或 None, 原始 body)。"""
    status, headers, body = post_raw("/api/export/xlsx", payload)
    zf = None
    if status == 200 and body[:2] == b"PK":
        zf = zipfile.ZipFile(io.BytesIO(body))
    return status, headers, zf, body


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))


def skip(name, reason):
    SKIP.append(name)
    print(f"  [SKIP] {name}  {reason}")


def cells(xml):
    """把 sheet1.xml 解析成 {ref: text}（数字单元格取 <v> 原文；空单元格为 ""）。"""
    out = {}
    # `[^>]*?` 必须惰性：贪婪时自闭合的 `<c r="B2"/>` 会吞掉下一个单元格的开头，
    # 把它的内容算到 B2 名下。
    pattern = re.compile(
        r"<c r=\"([A-Z]+\d+)\"[^>]*?(/>|>(.*?)</c>)", re.S)
    for m in pattern.finditer(xml):
        ref, inner = m.group(1), m.group(3) or ""
        tm = re.search(r"<t[^>]*>(.*?)</t>", inner, re.S)
        if tm:
            out[ref] = tm.group(1)
            continue
        vm = re.search(r"<v>(.*?)</v>", inner, re.S)
        out[ref] = vm.group(1) if vm else ""
    return out


def row_count(xml):
    return len(re.findall(r"<row [^>]*>", xml))


def one_line(text, limit=200):
    text = " ".join(str(text).split())
    return text if len(text) <= limit else text[:limit] + "…"


def skip_suite(reason):
    print(f"SKIP {reason}")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)


print("=" * 70)
print("XLSX 导出验收")
print("=" * 70)

# ---------- 连接（MySQL 不在时整条套件 SKIP） ----------
status, r = post_json("/api/connect", MYSQL)
if not (r.get("ok") is True and r.get("connection_id")):
    skip_suite(f"MySQL 不可用（{MYSQL['host']}:{MYSQL['port']}）："
               f"{one_line(r.get('error', '连接失败'))}")
CONN = r["connection_id"]

# ---------- 1. 1000 行 × 5 列 ----------
print("\n[1] 1000 行 × 5 列")
r = q("DROP TABLE IF EXISTS xlsx_big")
check("big_setup_drop", r.get("ok") is True, one_line(r.get("error", "")))
r = q("CREATE TABLE xlsx_big (id INT PRIMARY KEY, name VARCHAR(64), "
      "amount DECIMAL(12,2), note VARCHAR(128), qty INT)")
check("big_setup_create", r.get("ok") is True, one_line(r.get("error", "")))

# 用一条递归 CTE 一次插入 1000 行（MySQL 8 默认 recursion depth 1000）。
r = q("SET SESSION cte_max_recursion_depth = 2000")
check("big_setup_cte_flag", r.get("ok") is True, one_line(r.get("error", "")))
r = q("""
INSERT INTO xlsx_big (id, name, amount, note, qty)
WITH RECURSIVE seq AS (SELECT 1 AS n UNION ALL SELECT n+1 FROM seq WHERE n<1000)
SELECT n, CONCAT('行', n), n*1.25, CONCAT('备注', n), n*2 FROM seq
""")
check("big_setup_insert", r.get("ok") is True and r.get("affected_rows") == 1000,
      f"affected={r.get('affected_rows')} {one_line(r.get('error', ''))}")

cols = ["id", "name", "amount", "note", "qty"]
sql1000 = "SELECT id,name,amount,note,qty FROM xlsx_big ORDER BY id"
status, headers, zf, body = xlsx({"connection_id": CONN, "sql": sql1000})
check("big_status", status == 200 and zf is not None,
      f"status={status} bytes={len(body)}")
if zf is not None:
    sheet = zf.read("xl/worksheets/sheet1.xml").decode("utf-8")
    check("big_row_count", row_count(sheet) == 1001, f"{row_count(sheet)} 行（含表头）")
    cs = cells(sheet)
    header = [cs.get(f"{chr(65+i)}1") for i in range(5)]
    check("big_header_exact", header == cols, str(header))
    check("big_first_row", cs.get("A2") == "1" and cs.get("B2") == "行1"
          and cs.get("C2") == "1.25" and cs.get("D2") == "备注1"
          and cs.get("E2") == "2", f"{cs.get('A2')},{cs.get('B2')},{cs.get('C2')}")
    check("big_last_row", cs.get("A1001") == "1000" and cs.get("B1001") == "行1000",
          f"{cs.get('A1001')},{cs.get('B1001')}")
    check("big_frozen_header",
          'ySplit="1"' in sheet and 'topLeftCell="A2"' in sheet
          and 'state="frozen"' in sheet)
    check("big_parts", set(zf.namelist()) >= {
        "[Content_Types].xml", "_rels/.rels", "xl/workbook.xml",
        "xl/_rels/workbook.xml.rels", "xl/worksheets/sheet1.xml",
        "xl/styles.xml"}, str(zf.namelist()))
    check("big_zip_intact", zf.testzip() is None)
    check("big_numeric_cells", "<c r=\"A2\" s=\"2\"><v>1</v></c>" in sheet,
          "数字单元格写 <v> 并右对齐（样式 2）")

check("big_content_type", headers.get("Content-Type", "").startswith(CT),
      headers.get("Content-Type", ""))
disp = headers.get("Content-Disposition", "")
check("big_disposition", disp.startswith("attachment;") and
      re.search(r'filename="query_\d{8}-\d{6}\.xlsx"', disp) is not None,
      disp)

# ---------- 2. 中文列名与中文值：UTF-8 原文 ----------
print("\n[2] 中文往返")
r = q("DROP TABLE IF EXISTS xlsx_cn")
r = q("CREATE TABLE xlsx_cn (`编号` INT PRIMARY KEY, `名称` VARCHAR(32), "
      "`备注` VARCHAR(64))")
check("cn_setup_create", r.get("ok") is True, one_line(r.get("error", "")))
r = q("INSERT INTO xlsx_cn VALUES (1, '张三', '中文值 A&B <测试>'), "
      "(2, '李四', NULL)")
check("cn_setup_insert", r.get("ok") is True, one_line(r.get("error", "")))
status, headers, zf, body = xlsx({
    "connection_id": CONN,
    "sql": "SELECT `编号`,`名称`,`备注` FROM xlsx_cn ORDER BY `编号`"})
check("cn_status", status == 200 and zf is not None, f"status={status}")
if zf is not None:
    sheet = zf.read("xl/worksheets/sheet1.xml").decode("utf-8")
    cs = cells(sheet)
    check("cn_header_utf8", cs.get("A1") == "编号" and cs.get("B1") == "名称"
          and cs.get("C1") == "备注",
          f"{cs.get('A1')},{cs.get('B1')},{cs.get('C1')}")
    check("cn_value_utf8", cs.get("B2") == "张三" and cs.get("B3") == "李四",
          f"{cs.get('B2')},{cs.get('B3')}")
    # 中文必须是原文：既不能是 &#NNNN; 实体，也不能是 mojibake
    check("cn_not_entity", "&#" not in sheet and "编号" in sheet, "XML 里无数字实体")
    # & < > 仍需转义（这是 XML 语法要求，不属于「中文转义」）
    check("cn_xml_escape_only", cs.get("C2") == "中文值 A&amp;B &lt;测试&gt;",
          str(cs.get("C2")))
    check("cn_null_blank", "<c r=\"C3\"/>" in sheet, "NULL 留空")

# ---------- 3. 空结果集 ----------
print("\n[3] 空结果集")
status, headers, zf, body = xlsx({
    "connection_id": CONN,
    "sql": "SELECT id, name FROM xlsx_big WHERE 1=0"})
check("empty_status", status == 200 and zf is not None, f"status={status}")
if zf is not None:
    sheet = zf.read("xl/worksheets/sheet1.xml").decode("utf-8")
    cs = cells(sheet)
    check("empty_rows", row_count(sheet) == 1, f"{row_count(sheet)} 行")
    check("empty_header", cs.get("A1") == "id" and cs.get("B1") == "name",
          f"{cs.get('A1')},{cs.get('B1')}")

# ---------- 4. NULL 与数字 ----------
print("\n[4] NULL / 数字")
status, headers, zf, body = xlsx({
    "connection_id": CONN,
    "sql": "SELECT id, NULL AS missing, amount FROM xlsx_big WHERE id=3"})
if zf is not None:
    sheet = zf.read("xl/worksheets/sheet1.xml").decode("utf-8")
    cs = cells(sheet)
    check("null_blank_not_text", "<c r=\"B2\"/>" in sheet and "NULL" not in sheet,
          "NULL 是空单元格")
    check("decimal_numeric", cs.get("C2") == "3.75", f"{cs.get('C2')}")
else:
    check("null_blank_not_text", False, f"status={status}")

# ---------- 5. 超长文本截断 ----------
print("\n[5] 超长文本截断")
status, headers, zf, body = xlsx({
    "connection_id": CONN, "sql": "SELECT REPEAT('a', 40000) AS big, 7 AS n"})
check("trunc_status", status == 200 and zf is not None, f"status={status}")
if zf is not None:
    sheet = zf.read("xl/worksheets/sheet1.xml").decode("utf-8")
    m = re.search(r'<c r="A2"[^>]*><is><t[^>]*>(a+)</t>', sheet)
    check("trunc_length", m is not None and len(m.group(1)) == 32767,
          f"长度={len(m.group(1)) if m else 'N/A'}")
check("trunc_header_count", headers.get("X-Uvcat-Truncated-Cells") == "1",
      headers.get("X-Uvcat-Truncated-Cells", ""))

# ---------- 6. 表名模式 / 投影 / 未知列 ----------
print("\n[6] schema+table / columns")
status, headers, zf, body = xlsx({
    "connection_id": CONN, "schema": "uvcat_test", "table": "xlsx_big",
    "limit": 2, "columns": ["name", "qty"]})
check("table_status", status == 200 and zf is not None, f"status={status}")
disp = headers.get("Content-Disposition", "")
check("table_filename",
      re.search(r'filename="uvcat_test_xlsx_big_\d{8}-\d{6}\.xlsx"', disp)
      is not None, disp)
if zf is not None:
    sheet = zf.read("xl/worksheets/sheet1.xml").decode("utf-8")
    cs = cells(sheet)
    check("table_limit", row_count(sheet) == 3, f"{row_count(sheet)} 行（表头+2）")
    check("table_projection", cs.get("A1") == "name" and cs.get("B1") == "qty"
          and "C1" not in cs, f"{cs.get('A1')},{cs.get('B1')}")

status, _, _, body = xlsx({
    "connection_id": CONN, "sql": "SELECT id FROM xlsx_big",
    "columns": ["no_such_col"]})
check("unknown_column", status == 400 and "no_such_col" in body.decode(
    "utf-8", "replace"), f"status={status}")

# ---------- 7. 内存峰值 ----------
print("\n[7] 内存峰值（分批发 sheet）")
# 结果集本身要经过驱动一次性取回，这一条量的是「生成 + 压缩」这一段：
# 4 列 × ~1.2 KB × 1000 行，若整张表先拼成一个字符串再压缩，增量至少有
# 十几 MiB；分批时只有一个批次（≤ 256 KiB XML）在内存里。
r = q("DROP TABLE IF EXISTS xlsx_mem")
r = q("CREATE TABLE xlsx_mem (id INT PRIMARY KEY, a TEXT, b TEXT, c TEXT, d TEXT)")
r = q("""
INSERT INTO xlsx_mem (id, a, b, c, d)
WITH RECURSIVE seq AS (SELECT 1 AS n UNION ALL SELECT n+1 FROM seq WHERE n<1000)
SELECT n, REPEAT('x',1200), REPEAT('y',1200), REPEAT('z',1200), REPEAT('w',1200)
FROM seq
""")
check("mem_setup", r.get("ok") is True, one_line(r.get("error", "")))


def server_pid():
    """找到监听 8730 的 uvcat 进程；找不到返回 None（这一条按 SKIP）。"""
    try:
        from lib.uvcat_test_env import managed_server_pid
        pid = managed_server_pid()
        if pid:
            return pid
    except Exception:
        pass
    import glob
    import os
    for p in glob.glob("/proc/[0-9]*/status"):
        try:
            with open(p, encoding="utf-8", errors="replace") as f:
                head = f.read(2000)
        except OSError:
            continue
        if "Name:\tuvcat" not in head:
            continue
        pid = int(p.split("/")[2])
        try:
            cmdline = open(f"/proc/{pid}/cmdline", "rb").read()
        except OSError:
            continue
        if b"--port" in cmdline and b"8730" not in cmdline:
            continue
        return pid
    return None


def rss_kb(pid):
    with open(f"/proc/{pid}/status", encoding="utf-8") as f:
        for line in f:
            if line.startswith("VmRSS:"):
                return int(line.split()[1])
    return 0


pid = server_pid()
if pid is None:
    skip("mem_peak", "找不到 uvcat 进程（/proc 里没有 Name:uvcat），无法量 RSS")
else:
    peak = [0]
    stop = [False]

    def monitor():
        while not stop[0]:
            peak[0] = max(peak[0], rss_kb(pid))
            time.sleep(0.005)

    base = rss_kb(pid)
    mon = threading.Thread(target=monitor, daemon=True)
    mon.start()
    st, hd, zf2, body2 = xlsx({"connection_id": CONN, "sql":
                               "SELECT id,a,b,c,d FROM xlsx_mem ORDER BY id"})
    stop[0] = True
    mon.join(timeout=5)
    delta_mb = (peak[0] - base) / 1024.0
    check("mem_export_ok", st == 200 and zf2 is not None,
          f"status={st} bytes={len(body2)}")
    # 32 MiB 是宽松上限：结果集（~5 MB 文本）+ 批次 + zlib 工作区，正常远低于
    # 这个数；整张表拼串会撞到几百 MiB（见任务里的实测）。
    check("mem_peak_under_32mb", delta_mb < 32.0,
          f"峰值增量 {delta_mb:.1f} MiB（baseline {base} KB）")

# ---------- 8. openpyxl ----------
print("\n[8] openpyxl 打开")
if not HAVE_OPENPYXL:
    skip("openpyxl_roundtrip",
         f"本机没装 openpyxl（python3 -c 'import openpyxl' 报 {OPENPYXL_ERR}），"
         "跳过这一条；装法：python3 -m pip install --user openpyxl")
else:
    import openpyxl
    status, headers, zf, body = xlsx({
        "connection_id": CONN, "sql": "SELECT id,name,amount FROM xlsx_big "
                                      "ORDER BY id"})
    wb = openpyxl.load_workbook(io.BytesIO(body), read_only=True)
    ws = wb.active
    rows = list(ws.iter_rows(values_only=True))
    check("openpyxl_sheet", ws.title == "Sheet1", ws.title)
    check("openpyxl_header", list(rows[0]) == ["id", "name", "amount"], str(rows[0]))
    check("openpyxl_rows", len(rows) == 1001, f"{len(rows)} 行")
    check("openpyxl_values", rows[1][0] == 1 and rows[1][1] == "行1"
          and float(rows[1][2]) == 1.25, f"{rows[1]}")
    wb.close()

# ---------- 清理 ----------
for t in ("xlsx_big", "xlsx_cn", "xlsx_mem"):
    q(f"DROP TABLE IF EXISTS {t}")
post_json("/api/disconnect", {"connection_id": CONN})

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
if SKIP:
    print("跳过项:")
    for s in SKIP:
        print("  -", s)
print("=" * 70)
sys.exit(1 if FAIL else 0)
