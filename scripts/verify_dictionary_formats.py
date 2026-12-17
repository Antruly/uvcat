#!/usr/bin/env python3
"""数据字典 JSON / CSV 格式验收

POST /api/dictionary format=json / csv / markdown / html（兼容 md 别名）
覆盖：JSON 结构（tables/columns/indexes 分组/foreign_keys/views、错误字段）、
CSV 行（table/column/index/foreign_key/view）与引号转义、output_file 0600、
PG 实测、非法格式 400。
"""
from verify_creds import cred as _vc
import csv
import io
import json
import os
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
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


def post(path, payload, timeout=60):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return st, raw, body


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def dict_call(cid, schema, fmt, **kw):
    p = {"connection_id": cid, "schema": schema, "format": fmt}
    p.update(kw)
    return post("/api/dictionary", p)[2]


print("=" * 66)
print("数据字典 JSON / CSV 格式验收")
print("=" * 66)

st, raw, mc = post("/api/connect", MYSQL)
if not check("D0 连接 MySQL", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
S = "uvcat_test"
P, C, V = "uv_df_parent", "uv_df_child", "uv_df_view"
for sql in [f"DROP VIEW IF EXISTS {S}.{V}", f"DROP TABLE IF EXISTS {S}.{C}",
            f"DROP TABLE IF EXISTS {S}.{P}",
            f"CREATE TABLE {S}.{P} (id INT PRIMARY KEY, code VARCHAR(16) COMMENT 'code')",
            f"CREATE TABLE {S}.{C} (id INT PRIMARY KEY, pid INT, "
            f"name VARCHAR(32) COMMENT 'a,b \"c\"', "
            f"CONSTRAINT fk_df_child FOREIGN KEY (pid) REFERENCES {P}(id) ON DELETE CASCADE)",
            f"CREATE INDEX ix_df_name ON {S}.{C} (name)",
            f"CREATE VIEW {S}.{V} AS SELECT id, name FROM {S}.{C}",
            f"INSERT INTO {S}.{P} VALUES (1,'p')",
            f"INSERT INTO {S}.{C} VALUES (1,1,'n')"]:
    q(cid, sql)

r = dict_call(cid, S, "json", tables=[P, C, V])
doc = None
try:
    doc = json.loads(r.get("content", ""))
except Exception:
    doc = None
check("D1 JSON 字典可解析且元信息正确",
      r.get("ok") is True and doc is not None and
      doc.get("schema") == S and doc.get("backend") == "mysql" and
      doc.get("format") == "uvcat-dictionary", str(r)[:260])
tm = {t["name"]: t for t in (doc or {}).get("tables", [])}
ct = tm.get(C, {})
cols = {c["name"]: c for c in ct.get("columns", [])}
check("D1 JSON tables/columns/comment 正确",
      list(tm.keys()) and P in tm and C in tm and
      cols.get("name", {}).get("comment") == 'a,b "c"' and
      cols.get("name", {}).get("column_type", "").startswith("varchar"),
      str(ct)[:300])
check("D1 JSON 索引按名分组且外键聚合",
      any(i["name"] == "ix_df_name" and i["columns"] == ["name"]
          for i in ct.get("indexes", [])) and
      any(f["name"] == "fk_df_child" and f["columns"] == ["pid"] and
          f["ref_table"] == P and str(f.get("on_delete", "")).upper() == "CASCADE"
          for f in ct.get("foreign_keys", [])),
      str(ct.get("indexes", []))[:180] + " " + str(ct.get("foreign_keys", []))[:180])
vnames = [v["name"] for v in (doc or {}).get("views", [])]
check("D1 JSON views 包含视图", V in vnames, str(vnames))

# CSV
r = dict_call(cid, S, "csv", tables=[P, C, V])
text = r.get("content", "")
rows_csv = list(csv.reader(io.StringIO(text)))
check("D2 CSV 头部正确",
      r.get("ok") is True and rows_csv and
      rows_csv[0] == ["object_type", "object_name", "sub_type", "sub_name",
                      "data_type", "nullable", "key", "default_value", "extra",
                      "comment_or_detail"], str(rows_csv[:1])[:260])
types = [x[0] for x in rows_csv[1:]]
check("D2 CSV 含 table/column/index/foreign_key/view 行",
      all(t in types for t in ("table", "column", "index", "foreign_key", "view")),
      str(sorted(set(types)))[:200])
colrow = [x for x in rows_csv if x[0] == "column" and x[1] == C and x[3] == "name"]
check("D2 CSV 列行转义引号/逗号正确",
      colrow and colrow[0][9] == 'a,b "c"', str(colrow[:1])[:220])
fkrow = [x for x in rows_csv if x[0] == "foreign_key" and x[3] == "fk_df_child"]
check("D2 CSV 外键行包含引用 info",
      fkrow and "uv_df_parent.id" in fkrow[0][9], str(fkrow[:1])[:220])

# output_file JSON
out_path = "/tmp/uvcat_dict_formats.json"
r = dict_call(cid, S, "json", tables=[C], output_file=out_path)
check("D3 output_file 写入 JSON 且权限 0600",
      r.get("ok") is True and os.path.exists(out_path) and
      (os.stat(out_path).st_mode & 0o777) == 0o600 and
      json.load(open(out_path, encoding="utf-8")).get("schema") == S,
      str(r)[:200])
if os.path.exists(out_path):
    os.unlink(out_path)

r = dict_call(cid, S, "md", tables=[C])
check("D4 md 别名仍输出 Markdown",
      r.get("ok") is True and "# 数据字典" in r.get("content", ""),
      r.get("content", "")[:80])
r = dict_call(cid, S, "html", tables=[C])
check("D4 html 仍输出 HTML 文档",
      r.get("ok") is True and "<html" in r.get("content", "").lower(),
      r.get("content", "")[:80])
st, raw, r = post("/api/dictionary", {"connection_id": cid, "schema": S,
                                      "format": "pdf"})
check("D5 非法格式 pdf → 400",
      st == 400 and "json" in r.get("error", ""), raw[:200])

# PG
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    q(pcid, "DROP VIEW IF EXISTS public.uv_df_pg_v")
    q(pcid, "DROP TABLE IF EXISTS public.uv_df_pg")
    q(pcid, "CREATE TABLE public.uv_df_pg (id int PRIMARY KEY, note text)")
    q(pcid, "CREATE VIEW public.uv_df_pg_v AS SELECT id, note FROM public.uv_df_pg")
    r = dict_call(pcid, "public", "json", tables=["uv_df_pg", "uv_df_pg_v"])
    d = json.loads(r.get("content", "{}"))
    check("P1 PG JSON 字典",
          r.get("ok") is True and d.get("backend") == "postgres" and
          any(t["name"] == "uv_df_pg" for t in d.get("tables", [])) and
          any(v["name"] == "uv_df_pg_v" for v in d.get("views", [])),
          str(d)[:220])
    q(pcid, "DROP VIEW IF EXISTS public.uv_df_pg_v")
    q(pcid, "DROP TABLE IF EXISTS public.uv_df_pg")
    post("/api/disconnect", {"connection_id": pcid})

for sql in [f"DROP VIEW IF EXISTS {S}.{V}", f"DROP TABLE IF EXISTS {S}.{C}",
            f"DROP TABLE IF EXISTS {S}.{P}"]:
    q(cid, sql)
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
