#!/usr/bin/env python3
"""SQL 导出预览边界验收（/api/table/export_sql）。

覆盖：
  1. 预览（preview:true）跳过二进制/LOB 列：跳过列不出现在 SELECT/INSERT 清单，
     content 带 `-- 预览已跳过二进制/大字段列: ...` 注释。
  2. 预览总 content 预算 512 KiB：大量表时停止输出后续表，末尾带
     `-- 预览已截断：剩余 N 张表未在预览中展示；下载文件包含完整内容`，
     preview_truncated / preview_skipped_tables / rows 与 content 一致。
  3. 下载（preview:false）保持完整：临时表 1 MiB LONGBLOB 原值完整输出。
  4. 小表预览仍输出 <= 12 行 INSERT、结构完整、无多余截断注释。

默认对 UVCAT_API（缺省 http://127.0.0.1:8730）运行，连接名取
UVCAT_CONN_NAME（缺省 local-mysql），库名取 UVCAT_PREVIEW_SCHEMA（缺省 devdb）。
临时表/临时库用完即删。只依赖标准库。
"""
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request

from verify_creds import cred as _vc

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
CONN_NAME = os.environ.get("UVCAT_CONN_NAME", "local-mysql")
SCHEMA = os.environ.get("UVCAT_PREVIEW_SCHEMA", "devdb")
TMP_TABLE = "cc_prev_bound_tmp"
TMP_DB = "cc_prev_budget_tmp"
PREVIEW_LIMIT = 512 * 1024
PASS, FAIL = [], []


def post_raw(path, payload, timeout=120):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def post_json(path, payload, timeout=120):
    status, body = post_raw(path, payload, timeout)
    try:
        return status, json.loads(body)
    except Exception:
        return status, {"ok": False,
                        "error": body[:300].decode("utf-8", "replace")}


def get_json(path, timeout=60):
    try:
        with urllib.request.urlopen(API + path, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8"))
    except Exception as e:
        return {"ok": False, "error": str(e)}


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))


def skip_suite(reason):
    print(f"SKIP {reason}")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)


def q(cid, sql):
    status, j = post_json("/api/query", {"connection_id": cid, "sql": sql})
    return j


def exec_sql(cid, sql, what):
    j = q(cid, sql)
    if not j.get("ok"):
        raise RuntimeError(f"{what} 失败：{j.get('error') or j}")
    return j


def max_quoted_literal_len(text):
    return max((len(m.group(0)) for m in re.finditer(r"'(?:[^'\\]|\\.)*'", text)),
               default=0)


def insert_lines(text):
    return [l for l in text.splitlines() if l.startswith("INSERT INTO")]


print("=" * 70)
print("SQL 导出预览边界验收（/api/table/export_sql）")
print("=" * 70)

# ---------- 连接 ----------
status, r = post_json("/api/connections/open", {"name": CONN_NAME})
if not (r.get("ok") is True and r.get("connection_id")):
    # 临时实例没有预置 local-mysql 保存连接时，用同一套 MySQL 凭据直接连接；
    # 优先 devdb，缺失时退回测试库里已有的 uvcat_test（两者都缺才 SKIP）。
    try:
        mysql_pw = _vc("UVCAT_MYSQL_PASSWORD")
    except Exception:
        mysql_pw = ""
    for candidate in ([SCHEMA] if SCHEMA == "uvcat_test"
                      else [SCHEMA, "uvcat_test"]):
        if not mysql_pw:
            break
        status, r = post_json("/api/connect", {
            "kind": "mysql", "host": "127.0.0.1", "port": 3306,
            "user": "dev", "password": mysql_pw, "database": candidate})
        if r.get("ok") is True and r.get("connection_id"):
            SCHEMA = candidate
            break
    if not (r.get("ok") is True and r.get("connection_id")):
        skip_suite(f"连接 {CONN_NAME} 不可用且无法连接 MySQL：{r.get('error') or r}")
CID = r["connection_id"]
print(f"连接 {CONN_NAME} -> {CID} (HTTP {status})")

tables_resp = get_json(
    "/api/meta/tables?connection_id=" + CID + "&schema=" + SCHEMA)
if not tables_resp.get("ok"):
    skip_suite(f"读取库 {SCHEMA} 表列表失败：{tables_resp.get('error') or tables_resp}")
BASE = [t["name"] for t in tables_resp.get("tables", [])
        if t.get("type") in ("BASE TABLE", "TABLE")]
if not BASE:
    skip_suite(f"库 {SCHEMA} 没有基表")
print(f"库 {SCHEMA} 基表 {len(BASE)} 张")

# ---------- 1. devdb 全表预览 ----------
print("\n[1] 全库多表预览边界")
payload = {"connection_id": CID, "schema": SCHEMA, "tables": BASE,
           "mode": "both", "drop": False, "preview": True}
t0 = time.time()
status, raw = post_raw("/api/table/export_sql", payload, timeout=180)
elapsed = time.time() - t0
j = json.loads(raw.decode("utf-8"))
content = j.get("content") or ""
rows_field = int(j.get("rows") or 0)
n_inserts = len(insert_lines(content))
skipped_cols = j.get("preview_skipped_columns") or []
check("all_preview_ok", status == 200 and j.get("ok") is True)
check("all_preview_elapsed_lt_2s", elapsed < 2.0, f"elapsed={elapsed:.3f}s")
check("all_preview_resp_lt_1MB", len(raw) < 1024 * 1024,
      f"response_bytes={len(raw)}")
check("all_preview_content_lt_512KiB", len(content.encode("utf-8")) <= PREVIEW_LIMIT,
      f"content_bytes={len(content.encode('utf-8'))}")
check("all_preview_rows_is_insert_count", rows_field == n_inserts,
      f"rows={rows_field} inserts={n_inserts}")
check("all_preview_fields", isinstance(j.get("preview_truncated"), bool)
      and isinstance(j.get("preview_skipped_tables"), int)
      and isinstance(j.get("preview_skipped_columns"), list),
      f"truncated={j.get('preview_truncated')} "
      f"skipped_tables={j.get('preview_skipped_tables')} "
      f"skipped_cols={len(skipped_cols)}")
if skipped_cols:
    check("all_preview_skip_comment",
          any(l.startswith("-- 预览已跳过二进制/大字段列:") for l in content.splitlines()),
          f"skipped={len(skipped_cols)}")
    skipped_names = set(str(x).rsplit(".", 1)[-1] for x in skipped_cols)
    bad_insert = False
    for line in insert_lines(content):
        m = re.match(r"INSERT INTO [^(]+ \(([^)]*)\) VALUES", line)
        if not m:
            continue
        col_tokens = [c.strip().strip("`\"[]") for c in m.group(1).split(",")]
        if any(c in skipped_names for c in col_tokens):
            bad_insert = True
            break
    check("all_preview_no_skipped_col_in_insert", not bad_insert)
max_lit = max_quoted_literal_len(content)
check("all_preview_no_huge_literal", max_lit < 8192,
      f"max_quoted_literal_len={max_lit}")

# ---------- 2. 临时表：预览跳 LOB，下载完整 ----------
print("\n[2] 临时表 1 MiB LONGBLOB：预览跳过、下载完整")
BIG = 1048576
try:
    exec_sql(CID, f"DROP TABLE IF EXISTS `{TMP_TABLE}`", "DROP 临时表")
    exec_sql(CID, f"CREATE TABLE `{TMP_TABLE}` "
                  f"(id INT PRIMARY KEY, note VARCHAR(64), bin LONGBLOB)",
             "CREATE 临时表")
    exec_sql(CID, f"INSERT INTO `{TMP_TABLE}` (id, note, bin) "
                  f"VALUES (1, 'one-mib', REPEAT('A', {BIG}))",
             "INSERT 1 MiB LONGBLOB")
    r = q(CID, f"SELECT LENGTH(bin) AS l FROM `{TMP_TABLE}`")
    got_len = int(r["rows"][0][0]) if r.get("ok") and r.get("rows") else -1
    check("tmp_insert_len", got_len == BIG, f"length={got_len}")

    t0 = time.time()
    status, raw_p = post_raw("/api/table/export_sql", {
        "connection_id": CID, "schema": SCHEMA, "tables": [TMP_TABLE],
        "mode": "both", "drop": False, "preview": True})
    el_p = time.time() - t0
    jp = json.loads(raw_p.decode("utf-8"))
    cp = jp.get("content") or ""
    ip = jp.get("preview_skipped_columns") or []
    check("tmp_preview_fast_ok", status == 200 and jp.get("ok") is True
          and el_p < 2.0, f"elapsed={el_p:.3f}s")
    check("tmp_preview_small_resp", len(raw_p) < 100 * 1024,
          f"response_bytes={len(raw_p)}")
    check("tmp_preview_skip_comment",
          "-- 预览已跳过二进制/大字段列: bin" in cp)
    check("tmp_preview_skipped_field",
          any(str(x).endswith(".bin") or x == "bin" for x in ip),
          f"skipped={ip}")
    tmp_ins = insert_lines(cp)
    check("tmp_preview_insert_cols",
          len(tmp_ins) == 1 and "`id`, `note`" in tmp_ins[0]
          and "`bin`" not in tmp_ins[0], tmp_ins[0][:120] if tmp_ins else "none")
    check("tmp_preview_no_lob_value",
          max((len(m.group(0)) for m in re.finditer(r"A+", cp)), default=0) < 100)

    t0 = time.time()
    status, raw_f = post_raw("/api/table/export_sql", {
        "connection_id": CID, "schema": SCHEMA, "tables": [TMP_TABLE],
        "mode": "both", "drop": False, "preview": False}, timeout=180)
    el_f = time.time() - t0
    jf = json.loads(raw_f.decode("utf-8"))
    cf = jf.get("content") or ""
    inf = insert_lines(cf)
    max_a = max((len(m.group(0)) for m in re.finditer(r"A+", cf)), default=0)
    check("tmp_download_ok", status == 200 and jf.get("ok") is True
          and jf.get("preview") is False, f"elapsed={el_f:.3f}s")
    check("tmp_download_insert_full_cols",
          len(inf) == 1 and "`id`, `note`, `bin`" in inf[0])
    check("tmp_download_1mib_value", max_a == BIG, f"max_A_run={max_a}")
    check("tmp_download_bytes_ge_1mib", len(raw_f) >= BIG,
          f"response_bytes={len(raw_f)}")
    check("tmp_download_rows", int(jf.get("rows") or 0) == 1,
          f"rows={jf.get('rows')}")
except Exception as e:
    check("tmp_table_flow", False, str(e))
finally:
    try:
        q(CID, f"DROP TABLE IF EXISTS `{TMP_TABLE}`")
    except Exception:
        pass
    r = q(CID, f"SELECT COUNT(*) FROM information_schema.tables "
               f"WHERE table_schema='{SCHEMA}' AND table_name='{TMP_TABLE}'")
    gone = r.get("ok") and (r.get("rows") or [["1"]])[0][0] == "0"
    check("tmp_table_dropped", gone)

# ---------- 2b. 大文本列：预览 SQL 层截断并注明，下载完整 ----------
print("\n[2b] 临时表 100 KB LONGTEXT：预览截断并注明、下载完整")
TMP_TEXT = "cc_prev_text_tmp"
TEXT_LEN = 100000
try:
    exec_sql(CID, f"DROP TABLE IF EXISTS `{TMP_TEXT}`", "DROP 文本临时表")
    exec_sql(CID, f"CREATE TABLE `{TMP_TEXT}` "
                  f"(id INT PRIMARY KEY, content LONGTEXT)", "CREATE 文本临时表")
    exec_sql(CID, f"INSERT INTO `{TMP_TEXT}` (id, content) "
                  f"VALUES (1, REPEAT('B', {TEXT_LEN}))", "INSERT 100 KB 文本")
    status, raw_tp = post_raw("/api/table/export_sql", {
        "connection_id": CID, "schema": SCHEMA, "tables": [TMP_TEXT],
        "mode": "both", "drop": False, "preview": True})
    jtp = json.loads(raw_tp.decode("utf-8"))
    ctp = jtp.get("content") or ""
    max_bp = max((len(m.group(0)) for m in re.finditer(r"B+", ctp)), default=0)
    check("text_preview_trunc_comment",
          "-- 预览已截断大文本列（最多 256 字符）: content" in ctp)
    check("text_preview_value_capped_256", max_bp == 256,
          f"max_B_run={max_bp}")
    check("text_preview_small_resp", len(raw_tp) < 10 * 1024,
          f"response_bytes={len(raw_tp)}")
    status, raw_tf = post_raw("/api/table/export_sql", {
        "connection_id": CID, "schema": SCHEMA, "tables": [TMP_TEXT],
        "mode": "both", "drop": False, "preview": False})
    jtf = json.loads(raw_tf.decode("utf-8"))
    ctf = jtf.get("content") or ""
    max_bf = max((len(m.group(0)) for m in re.finditer(r"B+", ctf)), default=0)
    check("text_download_full_value", jtf.get("ok") is True and max_bf == TEXT_LEN,
          f"max_B_run={max_bf}")
except Exception as e:
    check("tmp_text_flow", False, str(e))
finally:
    try:
        q(CID, f"DROP TABLE IF EXISTS `{TMP_TEXT}`")
    except Exception:
        pass
    r = q(CID, f"SELECT COUNT(*) FROM information_schema.tables "
               f"WHERE table_schema='{SCHEMA}' AND table_name='{TMP_TEXT}'")
    check("tmp_text_table_dropped",
          r.get("ok") and (r.get("rows") or [["1"]])[0][0] == "0")

# ---------- 3. 普通小表预览 ----------
print("\n[3] 普通小表预览（<=12 行 / 结构完整 / 无多余截断注释）")
for tname in ("dup1", "uvcpp_db_types"):
    if tname not in BASE:
        print(f"  [SKIP] 表 {tname} 不存在于 {SCHEMA}")
        continue
    t0 = time.time()
    status, raw_s = post_raw("/api/table/export_sql", {
        "connection_id": CID, "schema": SCHEMA, "tables": [tname],
        "mode": "both", "drop": False, "preview": True})
    el_s = time.time() - t0
    js = json.loads(raw_s.decode("utf-8"))
    cs = js.get("content") or ""
    ins = insert_lines(cs)
    check(f"small_{tname}_ok", status == 200 and js.get("ok") is True
          and el_s < 2.0, f"elapsed={el_s:.3f}s")
    check(f"small_{tname}_rows_le_12",
          0 < len(ins) <= 12 and int(js.get("rows") or 0) == len(ins),
          f"inserts={len(ins)} rows={js.get('rows')}")
    check(f"small_{tname}_structure",
          "CREATE TABLE" in cs and f"`{tname}`" in cs and "PRIMARY KEY" in cs)
    check(f"small_{tname}_no_budget_trunc_comment",
          "-- 预览已截断：剩余" not in cs and not js.get("preview_truncated"),
          f"preview_truncated={js.get('preview_truncated')}")
    if tname == "dup1":
        check("small_dup1_no_extra_comments",
              "-- 预览已跳过" not in cs and "-- 预览已截断" not in cs)

# ---------- 4. 预览总量预算截断 ----------
print("\n[4] 预览总量预算（512 KiB 上限）")
try:
    exec_sql(CID, f"DROP DATABASE IF EXISTS `{TMP_DB}`", "DROP 临时库")
    exec_sql(CID, f"CREATE DATABASE `{TMP_DB}`", "CREATE 临时库")
    coldefs = ", ".join(f"c{i} VARCHAR(300)" for i in range(20))
    colnames = ", ".join(f"c{i}" for i in range(20))
    vals = ", ".join(["REPEAT('x',300)"] * 20)
    for ti in range(10):
        exec_sql(CID, f"CREATE TABLE `{TMP_DB}`.`t{ti}` "
                      f"(id INT PRIMARY KEY, {coldefs})", f"CREATE t{ti}")
        tuples = ", ".join(f"({ri}, {vals})" for ri in range(1, 13))
        exec_sql(CID, f"INSERT INTO `{TMP_DB}`.`t{ti}` (id, {colnames}) "
                      f"VALUES {tuples}", f"INSERT t{ti}")
    t0 = time.time()
    status, raw_b = post_raw("/api/table/export_sql", {
        "connection_id": CID, "schema": TMP_DB, "mode": "both",
        "drop": False, "preview": True}, timeout=180)
    el_b = time.time() - t0
    jb = json.loads(raw_b.decode("utf-8"))
    cb = jb.get("content") or ""
    check("budget_ok", status == 200 and jb.get("ok") is True
          and el_b < 2.0, f"elapsed={el_b:.3f}s")
    check("budget_truncated_flag", jb.get("preview_truncated") is True
          and int(jb.get("preview_skipped_tables") or 0) > 0,
          f"truncated={jb.get('preview_truncated')} "
          f"skipped_tables={jb.get('preview_skipped_tables')}")
    check("budget_content_le_512KiB",
          len(cb.encode("utf-8")) <= PREVIEW_LIMIT,
          f"content_bytes={len(cb.encode('utf-8'))}")
    check("budget_trunc_comment",
          "-- 预览已截断：剩余 " in cb
          and "张表未在预览中展示；下载文件包含完整内容" in cb)
    check("budget_text_trunc_note",
          "-- 预览已截断大文本列（最多 256 字符）: " in cb)
    check("budget_rows_is_insert_count",
          int(jb.get("rows") or 0) == len(insert_lines(cb)),
          f"rows={jb.get('rows')} inserts={len(insert_lines(cb))}")
except Exception as e:
    check("budget_flow", False, str(e))
finally:
    try:
        q(CID, f"DROP DATABASE IF EXISTS `{TMP_DB}`")
    except Exception:
        pass
    r = q(CID, "SELECT COUNT(*) FROM information_schema.schemata "
               f"WHERE schema_name='{TMP_DB}'")
    gone = r.get("ok") and (r.get("rows") or [["1"]])[0][0] == "0"
    check("budget_db_dropped", gone)

print()
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败项：" + ", ".join(FAIL))
sys.exit(1 if FAIL else 0)
