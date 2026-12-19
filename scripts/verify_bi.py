#!/usr/bin/env python3
"""BI 图表 / 仪表板持久化与查询验收

接口：
  GET  /api/bi/charts?name=            POST /api/bi/charts {name,spec}
  POST /api/bi/charts/delete {name}
  GET  /api/bi/dashboards?name=        POST /api/bi/dashboards {name,spec}
  POST /api/bi/dashboards/delete {name}
  POST /api/bi/query {connection_id, chart_name? | chart?, limit?}

覆盖：图表/仪表板 CRUD 与 bi.json 0600、结构化图表（group_by + metrics +
filter + order_by）经 Query Builder 生成 SQL 并聚合执行、sql 图表直接查询、
chart_name 复用与 limit 覆盖、未知/非法参数校验。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"]]
from lib.uvcat_test_env import managed_data_dir
BI_FILE = str(managed_data_dir(Path(__file__).resolve().parent.parent / "build" / "data") / "bi.json")
CHART = "uv-bi-sales"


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


def get(path):
    try:
        with urllib.request.urlopen(API + path, timeout=30) as r:
            raw = r.read().decode("utf-8", errors="replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        st = e.code
    try:
        return st, raw, json.loads(raw)
    except Exception:
        return st, raw, {"ok": False}


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def bi_get(kind, name=None):
    qs = ("?name=" + urllib.parse.quote(name)) if name else ""
    return get(f"/api/bi/{kind}" + qs)


def bi_save(kind, name, spec):
    return post(f"/api/bi/{kind}", {"name": name, "spec": spec})


def bi_del(kind, name):
    return post(f"/api/bi/{kind}/delete", {"name": name})


def bi_query(cid, **kw):
    p = {"connection_id": cid}
    p.update(kw)
    return post("/api/bi/query", p)


print("=" * 66)
print("BI 图表 / 仪表板持久化与查询验收")
print("=" * 66)

st, raw, cc = post("/api/connect", MYSQL)
if not check("B0 连接 MySQL", cc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = cc["connection_id"]
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_bi_sales")
q(cid, "CREATE TABLE uvcat_test.uv_bi_sales "
       "(id INT PRIMARY KEY, region VARCHAR(16), product VARCHAR(16), "
       "amount INT, qty INT)")
q(cid, "INSERT INTO uvcat_test.uv_bi_sales VALUES "
       "(1,'East','A',100,1),(2,'East','B',200,2),"
       "(3,'West','A',150,1),(4,'West','A',50,1)")

# 清理旧测试项
for k in ("charts", "dashboards"):
    for it in bi_get(k)[2].get("items", []):
        if it.get("name", "").startswith("uv-bi-"):
            bi_del(k, it["name"])

chart_spec = {
    "title": "按区域销售额", "chart_type": "bar",
    "schema": "uvcat_test", "table": "uv_bi_sales",
    "group_by": ["region"],
    "metrics": [
        {"function": "SUM", "column": "amount", "alias": "total"},
        {"function": "COUNT", "alias": "cnt"},
    ],
    "where": [{"column": "amount", "op": ">=", "value": 50}],
    "order_by": [{"column": "total", "dir": "DESC"}],
}
st, raw, r = bi_save("charts", CHART, chart_spec)
check("B1 保存图表 ok", st == 200 and r.get("ok") is True, raw[:200])
st, raw, r = bi_get("charts", CHART)
check("B1 GET charts?name 取回 spec 一致",
      st == 200 and r.get("ok") is True and
      r.get("item", {}).get("spec") == chart_spec, raw[:260])
lst = bi_get("charts")[2].get("items", [])
check("B1 charts 列表包含", any(x.get("name") == CHART for x in lst),
      str([x.get("name") for x in lst])[:200])
if os.path.exists(BI_FILE):
    mode = os.stat(BI_FILE).st_mode & 0o777
    check("B1 bi.json 权限 0600", mode == 0o600, oct(mode))
else:
    check("B1 bi.json 存在", False, BI_FILE)

# 结构化图表查询
st, raw, r = bi_query(cid, chart_name=CHART)
rows = r.get("rows", [])
cols = [c.get("name") for c in r.get("columns", [])]
check("B2 chart_name 结构化查询：GROUP BY region + SUM/COUNT",
      st == 200 and r.get("ok") is True and cols == ["region", "total", "cnt"]
      and rows == [["East", "300", "2"], ["West", "200", "2"]],
      raw[:360])
check("B2 返回生成 SQL（含 SUM/COUNT/GROUP BY/ORDER BY）",
      "SUM(" in r.get("sql", "").upper() and "GROUP BY" in r.get("sql", "").upper()
      and "ORDER BY" in r.get("sql", "").upper(), r.get("sql", "")[:220])

st, raw, r = bi_query(cid, chart={"schema": "uvcat_test", "table": "uv_bi_sales",
                                  "group_by": ["region"],
                                  "metrics": [{"function": "SUM",
                                               "column": "amount",
                                               "alias": "s"}],
                                  "limit": 1})
check("B2 inline chart + limit=1 只回 1 行",
      st == 200 and r.get("ok") is True and len(r.get("rows", [])) == 1 and
      r.get("rows", [])[0][0] in ("East", "West"), raw[:300])

st, raw, r = bi_query(cid, chart={"sql":
    "SELECT region, SUM(amount) AS total FROM uvcat_test.uv_bi_sales "
    "GROUP BY region ORDER BY total DESC"})
check("B2 直接 SQL 图表查询",
      st == 200 and r.get("ok") is True and
      r.get("rows") == [["East", "300"], ["West", "200"]], raw[:300])

st, raw, r = bi_query(cid, chart_name=CHART, limit=1)
check("B2 请求 limit 覆盖图表 spec",
      st == 200 and r.get("ok") is True and len(r.get("rows", [])) == 1,
      raw[:260])

# 仪表板
dash = {"title": "销售看板", "widgets": [
    {"chart": CHART, "x": 0, "y": 0, "w": 6, "h": 4}]}
st, raw, r = bi_save("dashboards", "uv-bi-dash", dash)
check("B3 保存仪表板 ok", st == 200 and r.get("ok") is True, raw[:200])
st, raw, r = bi_get("dashboards", "uv-bi-dash")
check("B3 GET dashboards?name 取回一致",
      st == 200 and r.get("item", {}).get("spec") == dash, raw[:240])
st, raw, r = bi_del("dashboards", "uv-bi-dash")
check("B3 删除仪表板 removed=true",
      st == 200 and r.get("removed") is True, raw[:180])
st, raw, r = bi_del("dashboards", "uv-bi-dash")
check("B3 再删 removed=false", st == 200 and r.get("removed") is False, raw[:180])

# 校验
for label, path, payload, status in [
    ("保存图表缺 name", "/api/bi/charts", {"spec": {}}, 400),
    ("保存图表 spec 非对象", "/api/bi/charts", {"name": "x", "spec": [1]}, 400),
    ("保存未知 kind", "/api/bi/bogus", {"name": "x", "spec": {}}, 404),
    ("query 缺 connection_id", "/api/bi/query", {"chart_name": CHART}, 400),
]:
    st, raw, _ = post(path, payload)
    check(f"B4 {label} → {status}", st == status, raw[:160])
st, raw, r = bi_get("charts", "no-such-chart")
check("B4 GET 不存在图表 → 404", st == 404, raw[:160])
st, raw, r = bi_query("c-nope", chart_name=CHART)
check("B4 query 未知连接 → 400", st == 400, raw[:160])
st, raw, r = bi_query(cid, chart_name="no-such-chart")
check("B4 query 未知 chart_name → 404",
      st == 404 and r.get("code") == "bi_not_found", raw[:200])
st, raw, r = bi_query(cid, chart={"group_by": ["region"]})
check("B4 chart 缺 table/sql → 400",
      st == 400 and "table" in raw, raw[:180])

# 删除图表 + 清理
st, raw, r = bi_del("charts", CHART)
check("B5 删除图表 removed=true",
      st == 200 and r.get("removed") is True, raw[:180])
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_bi_sales")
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
