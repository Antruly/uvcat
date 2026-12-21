#!/usr/bin/env python3
"""导入 CSV / SQL（POST /api/import/csv、/api/import/sql）验收。

覆盖（MySQL 与 PostgreSQL 各跑一遍同样的语义用例）：
  1. 1000 行 CSV（含字段内逗号、双引号、跨行换行、空字段、中文）→ 导入 →
     SELECT COUNT(*) = 1000，抽查两条特殊字符行逐字节一致。
  2. 混入 3 行列数不匹配 → rows=997 / skipped=3，错误行号正确，库里只进 997。
  3. SQL 脚本：`INSERT ... VALUES ('a;b')`、`-- 注释;`、`/* 块注释 ; */`
     都不参与切分，执行条数与结果行正确。
  4. dry_run=true 时库不变（行数与内容都不变）。
  5. max_rows 超限 → ok:false（不是静默截断），且一行都没写进去。
  6. 空字段默认按 NULL；null_as_empty=true 时按空串；`""` 恒为空串。
  7. 单请求超过 max_body → ok:false 且提示分片（用一个更小的服务实例验证）。
  8. 参数校验：未知连接、缺少 table、非法 JSON、非 SQL 后端（Redis）可读错误。

依赖与其它套件相同的容器：
  devdb-mysql 127.0.0.1:3306（dev/***, uvcat_test）
  devdb-postgres 127.0.0.1:5432（uvcat_pg）
"""
from verify_creds import cred as _vc
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PG = {"host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
MYSQL = {"host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PASS, FAIL = [], []


def post(path, payload, timeout=300):
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return json.loads(raw)
        except json.JSONDecodeError:
            return {"ok": False, "error": f"HTTP {e.code}: {raw[:300]}"}


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def q(cid, sql, params=None):
    p = {"connection_id": cid, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


def imp_csv(cid, schema, table, csv, **kw):
    return post("/api/import/csv",
                dict(connection_id=cid, schema=schema, table=table, csv=csv,
                     **kw))


def imp_sql(cid, sql, **kw):
    return post("/api/import/sql", dict(connection_id=cid, sql=sql, **kw))


def rows_of(res, col=0):
    return [r[col] for r in res.get("rows", [])]


# ---------------- 夹具构造 ----------------

def build_1000_rows():
    """返回 (csv_text, expected_rows)。

    expected_rows[i] 是 (name, note) 两列的期望文本，None 表示 NULL。
    第 0 行与第 1 行放特殊字符：逗号、双引号、换行、中文。
    """
    out = ["id,name,note"]
    expected = []
    for i in range(1000):
        if i == 0:
            name = 'comma,inside'
            note = 'line1\nline2'
            cell_name = '"comma,inside"'
            cell_note = '"line1\nline2"'
        elif i == 1:
            name = 'say "hi"'
            note = '中文,逗号'
            cell_name = '"say ""hi"""'
            cell_note = '"中文,逗号"'
        elif i == 2:
            name = None
            note = ''
            cell_name = ''
            cell_note = '""'
        else:
            name = f"name{i}"
            note = f"note{i}"
            cell_name = name
            cell_note = note
        out.append(f"{i + 1},{cell_name},{cell_note}")
        expected.append((name, note))
    return "\r\n".join(out) + "\r\n", expected


def fetch_rows(cid, schema, table, start_id, end_id):
    cols = "id, name, note"
    sql = (f"SELECT {cols} FROM {quote_table(schema, table)} "
           f"WHERE id >= {start_id} AND id <= {end_id} ORDER BY id")
    return q(cid, sql)


def quote_table(schema, table):
    # 两套夹具的标识符都是小写普通名，直接用点号即可
    return f"{schema}.{table}"


def count(cid, schema, table):
    res = q(cid, f"SELECT COUNT(*) FROM {quote_table(schema, table)}")
    if not res.get("ok") or not res.get("rows"):
        return None
    try:
        return int(res["rows"][0][0])
    except (ValueError, TypeError):
        return None


# ---------------- 通用语义用例 ----------------

def run_suite(label, cid, schema, table, is_pg):
    print(f"\n[{label}]")
    q(cid, f"DROP TABLE IF EXISTS {quote_table(schema, table)}")
    pk = "SERIAL PRIMARY KEY" if is_pg else "INT PRIMARY KEY"
    create = (f"CREATE TABLE {quote_table(schema, table)} ("
              f"id {pk}, name VARCHAR(200), note VARCHAR(300))")
    r = q(cid, create)
    check(f"{label}-0 建表", r.get("ok") is True, str(r.get("error", ""))[:120])

    csv_text, expected = build_1000_rows()

    # 用例 1：1000 行特殊字符导入
    r = imp_csv(cid, schema, table, csv_text)
    check(f"{label}-1 导入 1000 行 ok", r.get("ok") is True, str(r.get("error", ""))[:160])
    check(f"{label}-1 rows=1000 skipped=0",
          r.get("rows") == 1000 and r.get("skipped") == 0,
          f"rows={r.get('rows')} skipped={r.get('skipped')} errors={r.get('errors')}")
    check(f"{label}-1 SELECT COUNT(*) = 1000", count(cid, schema, table) == 1000,
          str(count(cid, schema, table)))

    # 抽查 id=1（字段内换行）与 id=2（双引号 + 中文逗号）
    special = fetch_rows(cid, schema, table, 1, 2)
    ok = special.get("ok") is True and len(special.get("rows", [])) == 2
    if ok:
        want0 = ("1", expected[0][0], expected[0][1])
        want1 = ("2", expected[1][0], expected[1][1])
        got0 = tuple(special["rows"][0])
        got1 = tuple(special["rows"][1])
        ok = got0 == want0 and got1 == want1
    else:
        want0 = want1 = got0 = got1 = None
    check(f"{label}-1 抽查两条特殊字符行逐字节一致", ok,
          f"got0={got0!r} want0={want0!r} got1={got1!r} want1={want1!r}")

    # 空字段语义：第 3 行 name 未加引号的空 → NULL，note 为 "" → 空串
    nullrow = fetch_rows(cid, schema, table, 3, 3)
    got = tuple(nullrow["rows"][0]) if nullrow.get("rows") else ()
    check(f"{label}-1 未加引号的空字段按 NULL、\"\" 按空串",
          got == ("3", "\\N", ""),
          f"got={got!r}")

    # 用例 4：dry_run 不改库
    before = count(cid, schema, table)
    r = imp_csv(cid, schema, table,
                "id,name,note\n2001,x,y\n2002,z,w\n", dry_run=True)
    after = count(cid, schema, table)
    check(f"{label}-4 dry_run=true 返回 ok 且 rows=2",
          r.get("ok") is True and r.get("rows") == 2,
          f"ok={r.get('ok')} rows={r.get('rows')}")
    check(f"{label}-4 dry_run=true 库不变", before == after == 1000,
          f"before={before} after={after}")

    # 用例 2：3 条坏行 → rows=997 skipped=3，错误行号正确
    q(cid, f"DROP TABLE IF EXISTS {quote_table(schema, table)}")
    q(cid, create)
    lines = ["id,name,note"]
    for i in range(1000):
        if i == 100:
            lines.append(f"{i + 1},only-two-cols")            # 2 列（第 102 行）
        elif i == 500:
            lines.append(f"{i + 1},a,b,extra")                 # 4 列（第 502 行）
        elif i == 900:
            lines.append("")                                    # 空白行会被忽略，不是坏行
            lines.append(f"{i + 1},x")                          # 2 列（第 903 行）
        else:
            lines.append(f"{i + 1},n{i},d{i}")
    bad_csv = "\n".join(lines) + "\n"
    r = imp_csv(cid, schema, table, bad_csv)
    errs = r.get("errors", [])
    err_lines = [e.get("line") for e in errs]
    check(f"{label}-2 rows=997 skipped=3",
          r.get("ok") is True and r.get("rows") == 997 and r.get("skipped") == 3,
          f"rows={r.get('rows')} skipped={r.get('skipped')} errors={errs}")
    # 行号：空白行所在行不产生记录但行号照走，所以 3 条坏行是 102 / 502 / 903
    check(f"{label}-2 错误行号 102/502/903 正确",
          err_lines == [102, 502, 903], f"got={err_lines}")
    check(f"{label}-2 库里只进了 997 行",
          count(cid, schema, table) == 997, str(count(cid, schema, table)))

    # 用例 3：SQL 脚本按顶层分号切，字面量与注释里的分号不切
    q(cid, f"DROP TABLE IF EXISTS {quote_table(schema, table)}")
    q(cid, create)
    script = (
        "INSERT INTO {t} (id,name,note) VALUES (1,'a;b','x;y');\n"
        "-- 这是注释; 里面的分号不分句\n"
        "INSERT INTO {t} (id,name,note) VALUES (2,'c','d'); -- 行尾注释;\n"
        "/* 块注释; 也不分句 */\n"
        "INSERT INTO {t} (id,name,note) VALUES (3,'e','has;\"quote\"');\n"
    ).format(t=quote_table(schema, table))
    r = imp_sql(cid, script)
    check(f"{label}-3 SQL 脚本切分执行 3 条",
          r.get("ok") is True and r.get("executed") == 3 and r.get("failed") == 0,
          f"executed={r.get('executed')} failed={r.get('failed')} "
          f"err={r.get('error')} first={r.get('first_error')}")
    got = fetch_rows(cid, schema, table, 1, 3).get("rows", [])
    check(f"{label}-3 字面量里的分号未被切开 (1,'a;b','x;y')",
          len(got) == 3 and got[0] == ["1", "a;b", "x;y"], f"got={got}")
    check(f"{label}-3 第三条带分号与引号的值完整",
          len(got) == 3 and got[2] == ["3", "e", 'has;"quote"'], f"got={got}")

    # 用例 5：max_rows 超限 → ok:false，且一行都不写
    q(cid, f"DROP TABLE IF EXISTS {quote_table(schema, table)}")
    q(cid, create)
    r = imp_csv(cid, schema, table,
                "id,name,note\n1,a,b\n2,c,d\n3,e,f\n", max_rows=2)
    check(f"{label}-5 max_rows 超限返回 ok:false（不截断）",
          r.get("ok") is False and "max_rows" in r.get("error", ""),
          f"ok={r.get('ok')} error={r.get('error', '')[:160]}")
    check(f"{label}-5 超限时一行都没写", count(cid, schema, table) == 0,
          str(count(cid, schema, table)))

    # 用例 6：null_as_empty
    q(cid, f"DROP TABLE IF EXISTS {quote_table(schema, table)}")
    q(cid, create)
    r = imp_csv(cid, schema, table, "id,name,note\n1,,\n2,\"\",\n",
                null_as_empty=True)
    check(f"{label}-6 null_as_empty 导入成功", r.get("ok") is True,
          str(r.get("error", ""))[:120])
    got = fetch_rows(cid, schema, table, 1, 2).get("rows", [])
    check(f"{label}-6 null_as_empty=true 时空字段为空串",
          len(got) == 2 and got[0][1:] == ["", ""] and got[1][1:] == ["", ""],
          f"got={got}")

    # 用例 8：参数校验
    r = imp_csv(cid, schema, table, "id,name,note\n1,a,b\n")
    check(f"{label}-8.1 重复主键记为 skipped 不中断整批",
          r.get("ok") is True and r.get("skipped") == 1,
          f"skipped={r.get('skipped')} errors={r.get('errors')}")

    r = imp_csv("c_no_such", schema, table, "id,name,note\n1,a,b\n")
    check(f"{label}-8.2 未知连接 → ok:false",
          r.get("ok") is False and "connection" in r.get("error", ""),
          r.get("error", "")[:120])

    r = imp_csv(cid, schema, "", "id,name,note\n1,a,b\n")
    check(f"{label}-8.3 缺少 table → ok:false",
          r.get("ok") is False and "table" in r.get("error", ""),
          r.get("error", "")[:120])

    r = imp_csv(cid, schema, table, "")
    check(f"{label}-8.4 空 csv → ok:false",
          r.get("ok") is False and "csv" in r.get("error", ""),
          r.get("error", "")[:120])

    # 非法 JSON body
    try:
        req = urllib.request.Request(
            API + "/api/import/csv", data=b"{bad json",
            headers={"Content-Type": "application/json"}, method="POST")
        with urllib.request.urlopen(req, timeout=30) as resp:
            r = json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        try:
            r = json.loads(e.read().decode("utf-8"))
        except json.JSONDecodeError:
            r = {"ok": False, "error": "non-json"}
    check(f"{label}-8.5 非法 JSON → HTTP 400 + ok:false",
          r.get("ok") is False, str(r.get("error", ""))[:120])

    # 表头列不存在
    r = imp_csv(cid, schema, table, "id,no_such_col,note\n1,a,b\n")
    check(f"{label}-8.6 表头列不存在 → ok:false 并指出列名",
          r.get("ok") is False and "no_such_col" in r.get("error", ""),
          r.get("error", "")[:160])

    # 用例 8.7：text/plain —— body 是脚本文本，参数走查询串
    q(cid, f"DROP TABLE IF EXISTS {quote_table(schema, table)}")
    q(cid, create)

    def plain_post(path, body):
        req = urllib.request.Request(
            API + path, data=body.encode("utf-8"),
            headers={"Content-Type": "text/plain; charset=utf-8"},
            method="POST")
        try:
            with urllib.request.urlopen(req, timeout=60) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            raw = e.read().decode("utf-8", "replace")
            try:
                return json.loads(raw)
            except json.JSONDecodeError:
                return {"ok": False, "error": f"HTTP {e.code}: {raw[:200]}"}

    url = (f"/api/import/csv?connection_id={cid}"
           f"&schema={schema}&table={table}")
    r = plain_post(url, "id,name,note\n1,plain,text/plain\n")
    check(f"{label}-8.7 text/plain CSV 导入成功",
          r.get("ok") is True and r.get("rows") == 1,
          f"ok={r.get('ok')} rows={r.get('rows')} err={str(r.get('error', ''))[:120]}")
    got = fetch_rows(cid, schema, table, 1, 1).get("rows", [])
    check(f"{label}-8.7 text/plain CSV 内容正确",
          got == [["1", "plain", "text/plain"]], f"got={got}")

    url = f"/api/import/sql?connection_id={cid}"
    r = plain_post(url, "INSERT INTO {t} (id,name,note) "
                        "VALUES (2,'a;b','c;d');\n-- 注释; 分号\n"
                        .format(t=quote_table(schema, table)))
    check(f"{label}-8.7 text/plain SQL 导入成功",
          r.get("ok") is True and r.get("executed") == 1,
          f"ok={r.get('ok')} executed={r.get('executed')} "
          f"err={str(r.get('error', ''))[:120]}")
    got = fetch_rows(cid, schema, table, 2, 2).get("rows", [])
    check(f"{label}-8.7 text/plain SQL 字面量分号未被切开",
          got == [["2", "a;b", "c;d"]], f"got={got}")

    q(cid, f"DROP TABLE IF EXISTS {quote_table(schema, table)}")


def run_max_body_case():
    """用 UVCAT_MAX_BODY=2048 起一个独立实例，验证超限回 ok:false + 提示分片。

    默认上限是 256 MiB，造那么大的请求不现实；配置层支持把上限压小，验收
    脚本借它把「超限」这条路径真正跑一遍。
    """
    print("\n[max_body]")
    port = 8798
    env = dict(os.environ)
    env["UVCAT_MAX_BODY"] = "2048"
    # 本机开发环境的 LD_LIBRARY_PATH 常指向另一版 libuvcpp，直接起新二进制会
    # 段错误（与 verify_connections.py 同一个坑）。显式给全依赖路径。
    libs = [
        "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
        os.path.join(ROOT, "third_party/mysql-client/lib"),
        "/home/zwy/.local/opt/pg-client/lib",
        "/home/zwy/.local/opt/sqlite-client/lib",
        "/home/zwy/.local/opt/odbc-client/lib",
        "/home/zwy/.local/opt/mongo-client/lib",
        "/home/zwy/.local/opt/oracle-client/lib",
    ]
    env["LD_LIBRARY_PATH"] = ":".join(
        [p for p in libs if p] + ([env["LD_LIBRARY_PATH"]] if env.get("LD_LIBRARY_PATH") else []))
    env["MARIADB_PLUGIN_DIR"] = os.path.join(
        ROOT, "third_party/mysql-client/lib/libmariadb3/plugin")
    binary = os.path.join(ROOT, "build", "uvcat")
    if not os.path.exists(binary):
        check("B0 build/uvcat 存在", False, binary)
        return
    proc = subprocess.Popen(
        [binary, "--port", str(port), "--data-dir", "/tmp/uvcat-import-maxbody"],
        cwd=os.path.join(ROOT, "build"), env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True)
    try:
        base = f"http://127.0.0.1:{port}"
        ok = False
        for _ in range(100):
            if proc.poll() is not None:
                break
            try:
                with urllib.request.urlopen(base + "/api/health", timeout=1) as r:
                    ok = r.status == 200
                    break
            except Exception:
                time.sleep(0.1)
        if not check("B1 独立实例启动（UVCAT_MAX_BODY=2048）", ok,
                     f"rc={proc.poll()}"):
            return

        _own_token = [""]

        def bpost(path, payload):
            data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            h = {"Content-Type": "application/json; charset=utf-8"}
            if not _own_token[0] and path not in ("/api/auth/local-login",
                                                  "/api/auth/login"):
                try:
                    lr = urllib.request.Request(
                        base + "/api/auth/local-login", data=b"{}",
                        headers={"Content-Type": "application/json"},
                        method="POST")
                    with urllib.request.urlopen(lr, timeout=10) as rr:
                        _own_token[0] = (json.loads(rr.read().decode("utf-8")) or {}).get("token") or ""
                except Exception:
                    _own_token[0] = ""
            if _own_token[0]:
                h["Authorization"] = "Bearer " + _own_token[0]
            req = urllib.request.Request(
                base + path, data=data, headers=h, method="POST")
            try:
                with urllib.request.urlopen(req, timeout=60) as r:
                    return json.loads(r.read().decode("utf-8"))
            except urllib.error.HTTPError as e:
                raw = e.read().decode("utf-8", "replace")
                try:
                    return json.loads(raw)
                except json.JSONDecodeError:
                    return {"ok": False, "error": f"HTTP {e.code}: {raw[:200]}"}

        r = bpost("/api/connect", dict(kind="mysql", **MYSQL))
        cid = r.get("connection_id")
        if not check("B2 连上 MySQL", r.get("ok") is True, str(r.get("error", ""))[:120]):
            return
        q2 = lambda sql: bpost("/api/query", {"connection_id": cid, "sql": sql})
        q2("DROP TABLE IF EXISTS uvcat_test.uv_import_maxbody")
        q2("CREATE TABLE uvcat_test.uv_import_maxbody "
           "(id INT PRIMARY KEY, name VARCHAR(100))")
        big = "id,name\n" + ("1," + "x" * 60 + "\n") * 200  # > 2048 字节
        r = bpost("/api/import/csv",
                  {"connection_id": cid, "schema": "uvcat_test",
                   "table": "uv_import_maxbody", "csv": big})
        check("B3 超过 max_body → ok:false", r.get("ok") is False,
              str(r.get("error", ""))[:160])
        check("B4 错误文本提示分片", "分片" in r.get("error", ""),
              str(r.get("error", ""))[:160])
        cnt = q2("SELECT COUNT(*) FROM uvcat_test.uv_import_maxbody")
        n = cnt.get("rows", [[None]])[0][0] if cnt.get("ok") else None
        check("B5 超限时一行都没写", n == "0", f"count={n}")
        q2("DROP TABLE IF EXISTS uvcat_test.uv_import_maxbody")
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            proc.kill()


# ---------------- 主流程 ----------------

print("=" * 66)
print("导入 CSV / SQL 验收")
print("=" * 66)

r = post("/api/connect", dict(kind="mysql", **MYSQL))
MY = r.get("connection_id")
check("M0 MySQL 连接", r.get("ok") is True, str(r.get("error", ""))[:120])

r = post("/api/connect", dict(kind="postgres", **PG))
PGID = r.get("connection_id")
check("P0 PostgreSQL 连接", r.get("ok") is True, str(r.get("error", ""))[:120])

if MY:
    run_suite("M", MY, "uvcat_test", "uv_import_verify", False)
if PGID:
    run_suite("P", PGID, "public", "uv_import_verify", True)

# 非 SQL 后端：Redis 不支持导入时应给出可读错误，而不是崩
print("\n[非 SQL 后端]")
r = post("/api/connect", {"kind": "redis", "host": "127.0.0.1", "port": 6379})
RD = r.get("connection_id")
if r.get("ok") and RD:
    r = imp_csv(RD, "0", "x", "a,b\n1,2\n")
    check("R1 导入到 Redis → ok:false 且说明不支持",
          r.get("ok") is False and "不支持" in r.get("error", ""),
          str(r.get("error", ""))[:160])
    post("/api/disconnect", {"connection_id": RD})

run_max_body_case()

# 清理
for cid in (MY, PGID):
    if cid:
        post("/api/disconnect", {"connection_id": cid})

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
