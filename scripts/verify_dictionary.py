#!/usr/bin/env python3
"""数据字典导出验收（POST /api/dictionary）

判据：
  1. MySQL：指定表/视图导出 Markdown，含表注释、列（注释/键/默认值）、
     索引、外键（ON DELETE / ON UPDATE）、视图定义、目录；计数与 bytes 正确。
  2. tables 过滤只导出指定对象；未知名字 → ok:false + code:"not_found"。
  3. 省略 schema 时使用会话当前库。
  4. HTML 格式自包含（DOCTYPE / 内联 CSS / 表格 / <pre>），所有元数据做
     HTML 转义（< > & " 不会原样出现在标签里）。
  5. include_* 开关能关掉索引 / 外键 / 视图 / 存储过程 / 触发器。
  6. output_file 写盘（0600）且响应不回 content；写盘失败 → code:"write_failed"。
  7. 参数校验：坏 JSON / 缺 connection_id / 未知连接 / 非法 format /
     非数组 tables / 非布尔 include_* / 非字符串 output_file → 400。
  8. PostgreSQL、SQLite、SQL Server、Oracle 也能导出（元数据走各自 Provider）。
  9. Redis / MongoDB → ok:false + code:"unsupported"。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
口令一律打印成 ***。
"""
from verify_creds import cred as _vc
import json
import os
import stat
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_dict_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_dict"}
OUT_MD = "/tmp/uvcat-dict-test.md"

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


def dictionary(cid, **kw):
    payload = {"connection_id": cid}
    payload.update(kw)
    return post("/api/dictionary", payload)


def teardown(cid, sql=None):
    if cid:
        if sql:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("数据字典导出验收")
print("=" * 66)

# ---------- D1–D10 MySQL ----------
print("\n[D1] MySQL 建测试对象")
mc = post("/api/connect", MYSQL)[2]
if not check("D1 连接 MySQL", mc.get("ok") is True, str(mc)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
q(cid, "DROP VIEW IF EXISTS uvcat_test.uv_dict_v")
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_dict_child")
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_dict_parent")
r = q(cid, """
CREATE TABLE uvcat_test.uv_dict_parent (
  id INT PRIMARY KEY COMMENT '主键',
  name VARCHAR(50) NOT NULL DEFAULT 'x' COMMENT 'tag <b>&"q"',
  amount DECIMAL(10,2),
  created_at DATETIME DEFAULT CURRENT_TIMESTAMP
) ENGINE=InnoDB COMMENT='父表'
""")
check("D1 建父表", r.get("ok") is True, str(r)[:160])
r = q(cid, """
CREATE TABLE uvcat_test.uv_dict_child (
  id INT PRIMARY KEY,
  parent_id INT NULL,
  note VARCHAR(20),
  KEY idx_uv_dict_parent (parent_id),
  CONSTRAINT fk_uv_dict_parent FOREIGN KEY (parent_id)
    REFERENCES uvcat_test.uv_dict_parent(id)
    ON DELETE SET NULL ON UPDATE CASCADE
) ENGINE=InnoDB
""")
check("D1 建子表", r.get("ok") is True, str(r)[:160])
r = q(cid, "CREATE VIEW uvcat_test.uv_dict_v AS SELECT id, name FROM uvcat_test.uv_dict_parent")
check("D1 建视图", r.get("ok") is True, str(r)[:160])

# ---- D2 默认 Markdown 导出（指定表+视图）----
print("\n[D2] Markdown 导出")
st, raw, r = dictionary(
    cid, schema="uvcat_test",
    tables=["uv_dict_parent", "uv_dict_child", "uv_dict_v"])
check("D2 返回 ok:true", st == 200 and r.get("ok") is True, raw[:200])
check("D2 format=markdown", r.get("format") == "markdown", str(r.get("format")))
check("D2 schema=uvcat_test", r.get("schema") == "uvcat_test", str(r.get("schema")))
check("D2 tables=2", r.get("tables") == 2, str(r.get("tables")))
check("D2 views=1", r.get("views") == 1, str(r.get("views")))
check("D2 columns=9（父 4 + 子 3 + 视图 2）",
      r.get("columns") == 9, str(r.get("columns")))
check("D2 indexes>=3", (r.get("indexes") or 0) >= 3, str(r.get("indexes")))
check("D2 foreign_keys=1", r.get("foreign_keys") == 1, str(r.get("foreign_keys")))
content = r.get("content") or ""
check("D2 含标题", "# 数据字典 · uvcat_test" in content)
check("D2 含目录", "## 目录" in content)
check("D2 含父表名与表注释", "### uv_dict_parent" in content and "父表" in content)
check("D2 含子表名", "### uv_dict_child" in content)
check("D2 含列名与列注释", "主键" in content and "amount" in content and "created_at" in content)
check("D2 含索引名", "idx_uv_dict_parent" in content)
check("D2 含外键名与动作", "fk_uv_dict_parent" in content and
      "SET NULL" in content and "CASCADE" in content)
check("D2 含视图名与定义", "### uv_dict_v" in content and "uv_dict_parent" in content)
check("D2 含存储过程/触发器小节", "## 存储过程与函数" in content and "## 触发器" in content)
check("D2 含默认值与列注释", "| x |" in content and "CURRENT_TIMESTAMP" in content and
      "tag <b>&\"q\"" in content)
check("D2 bytes 等于 UTF-8 字节数",
      r.get("bytes") == len(content.encode("utf-8")),
      f"{r.get('bytes')} vs {len(content.encode('utf-8'))}")
check("D2 elapsed_ms 是数字", isinstance(r.get("elapsed_ms"), int))

# ---- D3 tables 过滤 ----
print("\n[D3] tables 过滤 / 默认 schema")
st, raw, r3 = dictionary(cid, schema="uvcat_test", format="markdown",
                         tables=["uv_dict_parent"])
check("D3 只导出 1 张表", r3.get("ok") is True and r3.get("tables") == 1,
      raw[:200])
check("D3 views=0 / columns=4",
      r3.get("views") == 0 and r3.get("columns") == 4,
      f"{r3.get('views')}/{r3.get('columns')}")
c3 = r3.get("content") or ""
check("D3 含父表不含子表/视图",
      "### uv_dict_parent" in c3 and "### uv_dict_child" not in c3 and
      "### uv_dict_v" not in c3)

st, raw, r3b = dictionary(cid, schema="uvcat_test", tables=["no_such_dict_tbl"])
check("D3 未知表 → ok:false + not_found",
      r3b.get("ok") is False and r3b.get("code") == "not_found", raw[:200])

st, raw, r3c = dictionary(cid, tables=["uv_dict_parent"])
check("D3 省略 schema 用会话库 uvcat_test",
      r3c.get("ok") is True and r3c.get("schema") == "uvcat_test", raw[:200])

# ---- D4 不指定 tables（schema 全量）----
print("\n[D4] schema 全量导出")
st, raw, r4 = dictionary(cid, schema="uvcat_test")
check("D4 全量导出成功", r4.get("ok") is True and r4.get("tables", 0) >= 2,
      raw[:200])
c4 = r4.get("content") or ""
check("D4 含子表与视图", "### uv_dict_child" in c4 and "### uv_dict_v" in c4)

# ---- D5 HTML ----
print("\n[D5] HTML 导出与转义")
st, raw, r5 = dictionary(
    cid, schema="uvcat_test", format="html",
    tables=["uv_dict_parent", "uv_dict_child", "uv_dict_v"])
check("D5 HTML ok:true", r5.get("ok") is True and r5.get("format") == "html",
      raw[:200])
h = r5.get("content") or ""
check("D5 自包含 HTML", h.startswith("<!DOCTYPE html>") and "</html>" in h and
      "<style>" in h and 'charset="utf-8"' in h)
check("D5 含标题与目录锚点",
      "<h1>数据字典 · uvcat_test</h1>" in h and 'href="#t0"' in h and
      'id="t1"' in h and 'href="#v0"' in h)
check("D5 含表格结构", "<table>" in h and "<th>列名</th>" in h)
check("D5 含索引/外键表", "idx_uv_dict_parent" in h and
      "fk_uv_dict_parent" in h and "SET NULL" in h)
check("D5 含视图 pre 定义", "<h3 id=\"v0\">uv_dict_v</h3>" in h and
      "<pre>" in h)
check("D5 元数据已 HTML 转义",
      "tag &lt;b&gt;&amp;&quot;q&quot;" in h and 'tag <b>&"q"' not in h)
check("D5 bytes 一致", r5.get("bytes") == len(h.encode("utf-8")))

# ---- D6 include_* 开关 ----
print("\n[D6] include_* 开关")
st, raw, r6 = dictionary(
    cid, schema="uvcat_test", format="markdown",
    tables=["uv_dict_parent", "uv_dict_child", "uv_dict_v"],
    include_views=False, include_routines=False, include_triggers=False,
    include_indexes=False, include_foreign_keys=False)
check("D6 开关生效计数为 0",
      r6.get("ok") is True and r6.get("views") == 0 and
      r6.get("indexes") == 0 and r6.get("foreign_keys") == 0 and
      r6.get("routines") == 0 and r6.get("triggers") == 0,
      f"{r6.get('views')}/{r6.get('indexes')}/{r6.get('foreign_keys')}")
c6 = r6.get("content") or ""
check("D6 不出现被关闭的小节",
      "#### 索引" not in c6 and "#### 外键" not in c6 and
      "## 视图" not in c6 and "## 存储过程与函数" not in c6 and
      "## 触发器" not in c6)
check("D6 列小节仍在", "#### 列" in c6 and "### uv_dict_parent" in c6)

st, raw, r6b = dictionary(cid, schema="uvcat_test", include_views=False,
                          include_routines=False, include_triggers=False,
                          tables=["uv_dict_parent"])
check("D6 部分开关（仅关视图等）仍 ok", r6b.get("ok") is True and
      r6b.get("views") == 0 and r6b.get("indexes", 0) >= 1, raw[:200])

# ---- D7 output_file ----
print("\n[D7] 写盘 output_file")
if os.path.exists(OUT_MD):
    os.remove(OUT_MD)
st, raw, r7 = dictionary(cid, schema="uvcat_test", format="markdown",
                         tables=["uv_dict_parent"], output_file=OUT_MD)
check("D7 返回 ok:true 与 output_file",
      r7.get("ok") is True and r7.get("output_file") == OUT_MD, raw[:200])
check("D7 响应不回 content", "content" not in r7, str(sorted(r7.keys())))
ok_file = os.path.exists(OUT_MD)
check("D7 文件已写入", ok_file)
if ok_file:
    data = open(OUT_MD, "rb").read()
    check("D7 文件字节数等于 bytes", len(data) == r7.get("bytes"),
          f"{len(data)} vs {r7.get('bytes')}")
    text = data.decode("utf-8")
    check("D7 文件内容含表与列", "### uv_dict_parent" in text and "主键" in text)
    mode = stat.S_IMODE(os.stat(OUT_MD).st_mode)
    check("D7 文件权限 600", mode == 0o600, oct(mode))

st, raw, r7b = dictionary(cid, schema="uvcat_test",
                          tables=["uv_dict_parent"],
                          output_file="/no-such-dir-uvcat/dict.md")
check("D7 写盘失败 → ok:false + write_failed",
      r7b.get("ok") is False and r7b.get("code") == "write_failed", raw[:200])

# ---- D8 参数校验 ----
print("\n[D8] 参数校验")
st, raw, _ = post("/api/dictionary", "{bad json")
check("D8 坏 JSON → 400", st == 400, raw[:160])
st, raw, _ = post("/api/dictionary", [1, 2])
check("D8 非对象 JSON → 400", st == 400, raw[:160])
st, raw, _ = post("/api/dictionary", {"schema": "uvcat_test"})
check("D8 缺 connection_id → 400", st == 400, raw[:160])
st, raw, _ = dictionary("cid-does-not-exist")
check("D8 未知连接 → 400", st == 400, raw[:160])
st, raw, _ = dictionary(cid, format="pdf")
check("D8 format=pdf → 400", st == 400, raw[:160])
st, raw, _ = dictionary(cid, tables="uv_dict_parent")
check("D8 tables 非数组 → 400", st == 400, raw[:160])
st, raw, _ = dictionary(cid, tables=[123])
check("D8 tables 元素非字符串 → 400", st == 400, raw[:160])
st, raw, _ = dictionary(cid, include_views="yes")
check("D8 include_views 非布尔 → 400", st == 400, raw[:160])
st, raw, _ = dictionary(cid, include_indexes=1)
check("D8 include_indexes 非布尔 → 400", st == 400, raw[:160])
st, raw, _ = dictionary(cid, output_file=123)
check("D8 output_file 非字符串 → 400", st == 400, raw[:160])

teardown(cid, "DROP VIEW IF EXISTS uvcat_test.uv_dict_v; "
              "DROP TABLE IF EXISTS uvcat_test.uv_dict_child; "
              "DROP TABLE IF EXISTS uvcat_test.uv_dict_parent")

# ---- D9 PostgreSQL ----
print("\n[D9] PostgreSQL 数据字典")
pc = post("/api/connect", PG)[2]
if check("D9 连接 PG", pc.get("ok") is True, str(pc)[:160]):
    pcid = pc["connection_id"]
    q(pcid, "DROP VIEW IF EXISTS public.uv_dict_pg_v")
    q(pcid, "DROP TABLE IF EXISTS public.uv_dict_pg_child")
    q(pcid, "DROP TABLE IF EXISTS public.uv_dict_pg")
    q(pcid, "CREATE TABLE public.uv_dict_pg (id INT PRIMARY KEY, label VARCHAR(30) NOT NULL)")
    q(pcid, "CREATE TABLE public.uv_dict_pg_child (id INT PRIMARY KEY, "
            "pid INT REFERENCES public.uv_dict_pg(id), memo TEXT)")
    q(pcid, "CREATE VIEW public.uv_dict_pg_v AS SELECT id, label FROM public.uv_dict_pg")
    st, raw, pr = dictionary(pcid, schema="public",
                             tables=["uv_dict_pg", "uv_dict_pg_child", "uv_dict_pg_v"])
    check("D9 PG ok:true tables=2 views=1",
          pr.get("ok") is True and pr.get("tables") == 2 and pr.get("views") == 1,
          raw[:200])
    pc_content = pr.get("content") or ""
    check("D9 PG 内容含表/列/视图",
          "### uv_dict_pg" in pc_content and "label" in pc_content and
          "### uv_dict_pg_v" in pc_content)
    check("D9 PG 外键被识别", pr.get("foreign_keys", 0) >= 1,
          str(pr.get("foreign_keys")))
    teardown(pcid, "DROP VIEW IF EXISTS public.uv_dict_pg_v; "
                   "DROP TABLE IF EXISTS public.uv_dict_pg_child; "
                   "DROP TABLE IF EXISTS public.uv_dict_pg")

# ---- D10 SQLite ----
print("\n[D10] SQLite 数据字典")
sc = post("/api/connect", SQLITE)[2]
if check("D10 连接 SQLite", sc.get("ok") is True, str(sc)[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP VIEW IF EXISTS uv_dict_sqlite_v")
    q(scid, "DROP TABLE IF EXISTS uv_dict_sqlite")
    q(scid, "CREATE TABLE uv_dict_sqlite (id INTEGER PRIMARY KEY, val TEXT, n INT)")
    q(scid, "CREATE VIEW uv_dict_sqlite_v AS SELECT id, val FROM uv_dict_sqlite")
    st, raw, sr = dictionary(scid, schema="main",
                             tables=["uv_dict_sqlite", "uv_dict_sqlite_v"])
    check("D10 SQLite ok:true tables=1 views=1",
          sr.get("ok") is True and sr.get("tables") == 1 and sr.get("views") == 1,
          raw[:200])
    sc_content = sr.get("content") or ""
    check("D10 SQLite 内容含表与列",
          "### uv_dict_sqlite" in sc_content and "val" in sc_content)
    teardown(scid, "DROP VIEW IF EXISTS uv_dict_sqlite_v; "
                   "DROP TABLE IF EXISTS uv_dict_sqlite")

# ---- D11 SQL Server / Oracle（ODBC，容器不在则 SKIP）----
print("\n[D11] SQL Server / Oracle 数据字典")
ODBC_CASES = [
    ("sqlserver", {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                   "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"),
                   "database": "master"}, "dbo", "uv_dict_t"),
    ("oracle", {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
                "database": "ORCLPDB"}, "SYSTEM", "UV_DICT_T"),
]
for name, spec, schema, tbl in ODBC_CASES:
    c = post("/api/connect", spec)[2]
    if not c.get("ok"):
        print(f"  [SKIP] D11 连接 {name}（容器未启动）")
        continue
    odcid = c["connection_id"]
    q(odcid, f"DROP TABLE {schema}.{tbl}")
    r = q(odcid, f"CREATE TABLE {schema}.{tbl} (id INT PRIMARY KEY, label VARCHAR(32))")
    if not check(f"D11 建表 {name}", r.get("ok") is True, str(r)[:160]):
        teardown(odcid)
        continue
    st, raw, dr = dictionary(odcid, schema=schema, format="markdown",
                             tables=[tbl])
    check(f"D11 {name} ok:true 且含表名",
          dr.get("ok") is True and (tbl in (dr.get("content") or "") or
                                    tbl.lower() in (dr.get("content") or "")),
          raw[:200])
    check(f"D11 {name} 含列名",
          "label" in (dr.get("content") or "") or
          "LABEL" in (dr.get("content") or ""))
    q(odcid, f"DROP TABLE {schema}.{tbl}")
    teardown(odcid)

# ---- D12 Redis / MongoDB → unsupported ----
print("\n[D12] Redis / MongoDB → unsupported")
for name, spec in (("redis", REDIS), ("mongodb", MONGO)):
    c = post("/api/connect", spec)[2]
    if not (c.get("ok") is True):
        print(f"  [SKIP] D12 连接 {name}（服务未启动）")
        continue
    check(f"D12 连接 {name}", True)
    st, raw, r = dictionary(c["connection_id"])
    check(f"D12 {name} → ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    check(f"D12 {name} 不返回空 content 冒充成功",
          "content" not in r, str(sorted(r.keys())))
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
