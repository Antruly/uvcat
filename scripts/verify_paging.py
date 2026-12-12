#!/usr/bin/env python3
"""结果分页（POST /api/query/page）验收。

覆盖 MySQL / PostgreSQL / Oracle / SQL Server / SQLite：
- 1000 行表按 limit=300 翻 4 页，行数 300/300/300/100，has_more 依次
  true/true/true/false；四页 id 集合无交叠，并集等于全表。
- count=true 的 total 与 SELECT COUNT(*) 一致。
- limit 超过 --max-rows 时截断并回 truncated:true。
- 末尾分号被剥掉后再包裹。
- 用户 params 与分页参数一起绑定。
- SQL Server 无 ORDER BY：ok:false，错误文本说明需要排序。
- Oracle 走 ROWNUM 包裹，多出的 uv_rn 列必须被去掉。

依赖与其它套件相同的容器：
  devdb-mysql 127.0.0.1:3306（dev/devpass, uvcat_test）
  devdb-postgres 127.0.0.1:5432（uvcat_pg）
  uvcat-oracle19c 127.0.0.1:1521（system/OraclePwd123, ORCLPDB）
  uvcat-mssql 127.0.0.1:1433（sa/Uvcat!2026, uvcat_sqlsrv）
"""
import json
import subprocess
import sys
import urllib.error
import urllib.request

API = "http://127.0.0.1:8730"
ROWS = 1000
PASS, FAIL, SKIP = [], [], []


def _reachable(host, port, timeout=1.5):
    import socket
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def post(path, payload):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=300) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return json.loads(raw)
        except json.JSONDecodeError:
            return {"ok": False, "error": f"HTTP {e.code}: {raw[:200]}"}


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    if cond:
        print(f"  [PASS] {name}" + (f"  {detail}" if detail else ""))
    else:
        print(f"  [FAIL] {name}  {detail}")


def page(cid, sql, limit=None, offset=None, count=None, params=None):
    p = {"connection_id": cid, "sql": sql}
    if limit is not None:
        p["limit"] = limit
    if offset is not None:
        p["offset"] = offset
    if count is not None:
        p["count"] = count
    if params is not None:
        p["params"] = params
    return post("/api/query/page", p)


def query(cid, sql, params=None):
    p = {"connection_id": cid, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


def ids_of(resp, col=0):
    return {int(row[col]) for row in resp.get("rows", [])}


# ---------- 各后端的准备与清理 ----------

def sqlplus(sql):
    stmt = sql.strip()
    if not stmt.endswith(";"):
        stmt += ";"
    if stmt.upper().startswith("BEGIN") and not stmt.endswith("\n/"):
        stmt += "\n/"
    return subprocess.run(
        ["docker", "exec", "-i", "-e", "NLS_LANG=AMERICAN_AMERICA.AL32UTF8",
         "uvcat-oracle19c", "sqlplus", "-S",
         "system/OraclePwd123@//localhost:1521/ORCLPDB"],
        input=stmt + "\nEXIT\n", capture_output=True, text=True)


def sqlcmd(sql):
    return subprocess.run(
        ["docker", "exec", "uvcat-mssql", "/opt/mssql-tools18/bin/sqlcmd",
         "-S", "localhost", "-U", "sa", "-P", "Uvcat!2026", "-C",
         "-d", "uvcat_sqlsrv", "-b", "-Q", sql],
        capture_output=True, text=True)


def prepare_mysql(cid):
    query(cid, "DROP TABLE IF EXISTS uv_page_t")
    r = query(cid, "CREATE TABLE uv_page_t(id INT PRIMARY KEY, v VARCHAR(20))")
    r2 = query(cid,
               "INSERT INTO uv_page_t(id,v) WITH RECURSIVE seq(n) AS "
               "(SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<%d) "
               "SELECT n, CONCAT('v',n) FROM seq" % ROWS)
    return r["ok"] and r2["ok"] and r2.get("affected_rows") == ROWS


def prepare_pg(cid):
    query(cid, "DROP TABLE IF EXISTS uv_page_t")
    r = query(cid, "CREATE TABLE uv_page_t(id INT PRIMARY KEY, v TEXT)")
    r2 = query(cid,
               "INSERT INTO uv_page_t(id,v) "
               "SELECT g, 'v'||g FROM generate_series(1,%d) g" % ROWS)
    return r["ok"] and r2["ok"] and r2.get("affected_rows") == ROWS


def prepare_sqlite(cid):
    query(cid, "DROP TABLE IF EXISTS uv_page_t")
    r = query(cid, "CREATE TABLE uv_page_t(id INTEGER PRIMARY KEY, v TEXT)")
    r2 = query(cid,
               "INSERT INTO uv_page_t(id,v) WITH RECURSIVE seq(n) AS "
               "(SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<%d) "
               "SELECT n, 'v'||n FROM seq" % ROWS)
    return r["ok"] and r2["ok"] and r2.get("affected_rows") == ROWS


def prepare_oracle(cid):
    # 表在连接前已由 create_oracle_user 建好，这里只负责灌数据。
    # 先清空，避免上一次运行（DROP 因会话占用失败）留下重复主键。
    sqlplus("DELETE FROM UVPAGE.UV_PAGE_T")
    seeds = "\n".join(
        f"INSERT INTO UVPAGE.UV_PAGE_T(id,v) VALUES({i},'v{i}');"
        for i in range(1, ROWS + 1))
    r = sqlplus(seeds + "\nCOMMIT")
    return "ORA-" not in (r.stdout + r.stderr)


def create_oracle_user():
    """连接之前建好 schema 与空表（UVPAGE 用户本身也要先存在）。

    连接池里可能还留着上一次运行的 UVPAGE 会话；不先杀掉的话
    `DROP USER ... CASCADE` 会报 ORA-01940，后续建表全部带病运行。
    """
    sqlplus(
        "BEGIN "
        "  FOR s IN (SELECT sid, serial# FROM v$session "
        "            WHERE username='UVPAGE') LOOP "
        "    EXECUTE IMMEDIATE 'ALTER SYSTEM KILL SESSION ''' "
        "      || s.sid || ',' || s.serial# || ''' IMMEDIATE'; "
        "  END LOOP; "
        "END;")
    sqlplus("DROP USER UVPAGE CASCADE")
    r = sqlplus('CREATE USER UVPAGE IDENTIFIED BY "UvPage24" '
                "DEFAULT TABLESPACE USERS QUOTA UNLIMITED ON USERS")
    if "ORA-" in (r.stdout + r.stderr):
        return False
    r = sqlplus("GRANT CONNECT, RESOURCE TO UVPAGE")
    if "ORA-" in (r.stdout + r.stderr):
        return False
    r = sqlplus("CREATE TABLE UVPAGE.UV_PAGE_T "
                "(id NUMBER(10) PRIMARY KEY, v VARCHAR2(20))")
    return "ORA-" not in (r.stdout + r.stderr)


def prepare_mssql():
    sqlcmd("IF OBJECT_ID('uv_page_t') IS NOT NULL DROP TABLE uv_page_t")
    r = sqlcmd("CREATE TABLE uv_page_t(id INT PRIMARY KEY, v NVARCHAR(20))")
    r2 = sqlcmd(
        "WITH n AS (SELECT TOP (%d) ROW_NUMBER() OVER (ORDER BY (SELECT NULL)) "
        "AS id FROM sys.all_objects a CROSS JOIN sys.all_objects b) "
        "INSERT INTO uv_page_t(id,v) "
        "SELECT id, 'v'+CAST(id AS NVARCHAR(10)) FROM n" % ROWS)
    return r.returncode == 0 and r2.returncode == 0


# ---------- 单个后端的完整验收 ----------

def _run_backend_impl(label, connect_payload, prepare, sql_text, param_sql,
                      before_pages=None, before_connect=None):
    print(f"\n[{label}]")
    if before_connect:
        check(f"{label} 准备 schema", bool(before_connect()))
    r = post("/api/connect", connect_payload)
    if not r.get("ok"):
        check(f"{label} 连接", False, str(r.get("error", ""))[:200])
        return
    cid = r["connection_id"]
    check(f"{label} 连接", True, cid)
    check(f"{label} 准备 {ROWS} 行数据", prepare(cid))
    if before_pages:
        before_pages(cid)

    # 基准：全表 id（用于集合比较）与列名
    full = query(cid, "SELECT id, v FROM uv_page_t ORDER BY id")
    all_ids = ids_of(full) if full.get("ok") else set()
    check(f"{label} 基准全表行数", all_ids == set(range(1, ROWS + 1)),
          f"{len(all_ids)} 行")

    # ---- 4 页翻页 ----
    pages = [page(cid, sql_text, limit=300, offset=300 * i) for i in range(4)]
    lens = [len(p.get("rows", [])) if p.get("ok") else -1 for p in pages]
    check(f"{label} 各页行数 300/300/300/100", lens == [300, 300, 300, 100],
          str(lens))
    more = [p.get("has_more") for p in pages]
    check(f"{label} has_more true/true/true/false",
          more == [True, True, True, False], str(more))
    check(f"{label} 各页 limit/offset 回显",
          all(p.get("limit") == 300 and p.get("offset") == 300 * i
              for i, p in enumerate(pages) if p.get("ok")))

    page_ids = [ids_of(p) for p in pages]
    disjoint = all(not (page_ids[i] & page_ids[j])
                   for i in range(4) for j in range(i + 1, 4))
    check(f"{label} 四页 id 无交叠", disjoint,
          "交集=" + str(set.intersection(*page_ids)) if not disjoint else "")
    union = set().union(*page_ids)
    check(f"{label} 四页并集等于全表", union == all_ids,
          f"并集 {len(union)} / 全表 {len(all_ids)}")
    check(f"{label} 各页 id 顺序正确",
          page_ids == [set(range(300 * i + 1, 300 * i + 301 if i < 3 else ROWS + 1))
                       for i in range(4)])

    # 列名与直接查询一致（Oracle 不能多出 uv_rn）
    check(f"{label} 列名与直接查询一致",
          pages[0].get("ok") and
          [c["name"].lower() for c in pages[0]["columns"]] ==
          [c["name"].lower() for c in full["columns"]],
          f"{[c['name'] for c in pages[0].get('columns', [])]} vs "
          f"{[c['name'] for c in full.get('columns', [])]}")

    # ---- count ----
    pc = page(cid, sql_text, limit=300, offset=0, count=True)
    direct = query(cid, "SELECT COUNT(*) FROM uv_page_t")
    direct_total = int(direct["rows"][0][0]) if direct.get("ok") else -2
    check(f"{label} count=true total 与 COUNT(*) 一致",
          pc.get("ok") and pc.get("total") == direct_total == ROWS,
          f"total={pc.get('total')!r} COUNT(*)={direct_total}")
    pn = page(cid, sql_text, limit=300, offset=0)
    check(f"{label} count 未请求时不返回 total", "total" not in pn,
          str(sorted(pn.keys())))
    check(f"{label} 返回 limit/offset/has_more/elapsed_ms",
          all(k in pn for k in ("limit", "offset", "has_more", "elapsed_ms")))

    # ---- 末尾分号 ----
    ps = page(cid, sql_text + ";", limit=300, offset=0)
    check(f"{label} 末尾分号被剥掉", ps.get("ok") and len(ps.get("rows", [])) == 300,
          str(ps.get("error", ""))[:120])

    # ---- 用户参数 + 分页参数 ----
    pp = page(cid, param_sql, limit=10, offset=0, params=["100"])
    got = [int(row[0]) for row in pp.get("rows", [])] if pp.get("ok") else []
    check(f"{label} 用户参数与分页参数一起绑定",
          pp.get("ok") and got == list(range(101, 111)),
          f"{got[:3]}... 错误={pp.get('error', '')[:80]}")

    # ---- 超过 --max-rows 截断 ----
    pt = page(cid, sql_text, limit=20000, offset=0)
    check(f"{label} limit 超上限按 max-rows 截断",
          pt.get("ok") and pt.get("truncated") is True
          and pt.get("limit", 0) < 20000
          and len(pt.get("rows", [])) == min(ROWS, pt.get("limit", 0))
          and pt.get("has_more") is False,
          f"limit={pt.get('limit')} truncated={pt.get('truncated')} "
          f"rows={len(pt.get('rows', []))}")

    # ---- 越界偏移 ----
    pe = page(cid, sql_text, limit=100, offset=ROWS + 50)
    check(f"{label} offset 越界返回空页",
          pe.get("ok") and pe.get("rows") == [] and pe.get("has_more") is False,
          str(pe.get("rows"))[:60])

    post("/api/disconnect", {"connection_id": cid})


print("=" * 70)
print("结果分页（/api/query/page）验收")
print("=" * 70)

MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "dev", "password": "devpass", "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": "jS99ax82k69OjzHK0N3xbN547GXhJYt",
      "database": "uvcat_pg"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "UVPAGE", "password": "UvPage24", "database": "ORCLPDB"}
MSSQL = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
         "user": "sa", "password": "Uvcat!2026",
         "database": "uvcat_sqlsrv"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_paging_test.db"}

def run_backend(label, connect_payload, prepare, sql_text, param_sql,
                before_pages=None, before_connect=None):
    """可达的后端照常跑；不可达的记 SKIP —— CI 里没有 Oracle/SQL Server
    容器，判 FAIL 只会把「环境缺件」和「代码坏了」混在一起。"""
    host = connect_payload.get("host", "127.0.0.1")
    port = connect_payload.get("port", 0)
    if port and not _reachable(host, port):
        SKIP.append("%s：%s:%s 不可达" % (label, host, port))
        print("  [SKIP] %s  %s:%s 不可达" % (label, host, port))
        return
    return _run_backend_impl(label, connect_payload, prepare, sql_text,
                             param_sql, before_pages, before_connect)


run_backend("MySQL", MYSQL, prepare_mysql,
            "SELECT id, v FROM uv_page_t ORDER BY id",
            "SELECT id, v FROM uv_page_t WHERE id > ? ORDER BY id")
run_backend("PostgreSQL", PG, prepare_pg,
            "SELECT id, v FROM uv_page_t ORDER BY id",
            "SELECT id, v FROM uv_page_t WHERE id > $1 ORDER BY id")
run_backend("Oracle", ORACLE, prepare_oracle,
            "SELECT id, v FROM UV_PAGE_T ORDER BY id",
            "SELECT id, v FROM UV_PAGE_T WHERE id > :1 ORDER BY id",
            before_connect=create_oracle_user)
run_backend("SQLite", SQLITE, prepare_sqlite,
            "SELECT id, v FROM uv_page_t ORDER BY id",
            "SELECT id, v FROM uv_page_t WHERE id > ? ORDER BY id")

# ---------- SQL Server：必须有 ORDER BY ----------
def mssql_no_order(cid):
    no_order = page(cid, "SELECT id, v FROM uv_page_t", limit=300, offset=0)
    check("SQL Server 无 ORDER BY 返回 ok:false", no_order.get("ok") is False,
          str(no_order.get("error", ""))[:120])
    check("SQL Server 无 ORDER BY 错误文本说明需要排序",
          "ORDER BY" in no_order.get("error", "").upper(),
          no_order.get("error", "")[:160])

    # 计数语句失败时（CTE 不能放进派生表），分页结果照常返回、total 为 null
    cte = ("WITH cte AS (SELECT id, v FROM uv_page_t) "
           "SELECT * FROM cte ORDER BY id")
    pcf = page(cid, cte, limit=10, offset=0, count=True)
    check("SQL Server 计数失败不影响分页，total=null",
          pcf.get("ok") is True and pcf.get("total") is None
          and len(pcf.get("rows", [])) == 10,
          f"ok={pcf.get('ok')} total={pcf.get('total')!r} "
          f"rows={len(pcf.get('rows', []))}")


run_backend("SQL Server", MSSQL, lambda cid: prepare_mssql(),
            "SELECT id, v FROM uv_page_t ORDER BY id",
            "SELECT id, v FROM uv_page_t WHERE id > ? ORDER BY id",
            before_pages=mssql_no_order)

# 清理
sqlcmd("IF OBJECT_ID('uv_page_t') IS NOT NULL DROP TABLE uv_page_t")

# Oracle 清理（保留容器）
sqlplus("DROP USER UVPAGE CASCADE")

print("\n" + "=" * 70)
if SKIP:
    for why in SKIP: print("  - " + why)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 70)
sys.exit(1 if FAIL else 0)
