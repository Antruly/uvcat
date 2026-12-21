#!/usr/bin/env python3
"""MongoDB count / distinct 验收

接口：
  POST /api/mongo/count    {connection_id, collection, filter?}
  POST /api/mongo/distinct {connection_id, collection, field, filter?}
覆盖计数（全量/过滤）、distinct（全量/过滤/排序比较）、校验、非 Mongo 400 unsupported。
"""
from verify_creds import cred as _vc
import json
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_test"}
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"]]
COLL = "uv_mongo_extra"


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


def q(cid, cmd):
    return post("/api/query", {"connection_id": cid, "sql": cmd})[2]


print("=" * 66)
print("MongoDB count / distinct 验收")
print("=" * 66)

try:
    st, raw, cc = post("/api/connect", MONGO)
except Exception as _e:
    st, raw, cc = 0, str(_e), {"ok": False, "error": str(_e)}
if not (cc.get("ok") is True):
    print("  [SKIP] M1 连接 MongoDB（服务未启动）")
    print("SKIP MongoDB 服务未启动")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
cid = cc["connection_id"]
q(cid, 'command {"drop":"' + COLL + '"}')
post("/api/mongo/insert", {
    "connection_id": cid, "collection": COLL, "documents": [
        {"name": "A", "age": 10, "city": "X"},
        {"name": "B", "age": 20, "city": "Y"},
        {"name": "C", "age": 20, "city": "X"},
    ]})

st, raw, r = post("/api/mongo/count", {"connection_id": cid,
                                       "collection": COLL})
check("C1 count 全量 = 3",
      st == 200 and r.get("ok") is True and r.get("count") == 3, raw[:200])
st, raw, r = post("/api/mongo/count", {"connection_id": cid,
                                       "collection": COLL,
                                       "filter": {"age": 20}})
check("C1 count 带 filter age=20 → 2",
      r.get("ok") is True and r.get("count") == 2, raw[:200])

st, raw, r = post("/api/mongo/distinct", {"connection_id": cid,
                                          "collection": COLL, "field": "city"})
check("C2 distinct city → X/Y",
      st == 200 and r.get("ok") is True and sorted(r.get("values", [])) == ["X", "Y"]
      and r.get("count") == 2, raw[:220])
st, raw, r = post("/api/mongo/distinct", {"connection_id": cid,
                                          "collection": COLL, "field": "city",
                                          "filter": {"age": 10}})
check("C2 distinct city + filter age=10 → X",
      r.get("ok") is True and r.get("values") == ["X"], raw[:200])
st, raw, r = post("/api/mongo/distinct", {"connection_id": cid,
                                          "collection": COLL, "field": "name",
                                          "filter": {"city": "X"}})
check("C2 distinct name + filter city=X → A/C",
      r.get("ok") is True and sorted(r.get("values", [])) == ["A", "C"], raw[:200])

# 校验
st, raw, r = post("/api/mongo/count", {"connection_id": cid,
                                       "collection": COLL, "filter": "x"})
check("M2 count filter 非对象 → 400", st == 400, raw[:160])
st, raw, r = post("/api/mongo/distinct", {"connection_id": cid,
                                          "collection": COLL, "field": ""})
check("M2 distinct 空 field → 400", st == 400, raw[:160])
st, raw, r = post("/api/mongo/distinct", {"connection_id": cid,
                                          "collection": COLL, "field": "city",
                                          "filter": [1]})
check("M2 distinct filter 非对象 → 400", st == 400, raw[:160])

mc = post("/api/connect", MYSQL)[2]
if mc.get("ok"):
    st, raw, r = post("/api/mongo/count", {"connection_id": mc["connection_id"],
                                           "collection": COLL})
    check("M2 非 Mongo count → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:180])
    st, raw, r = post("/api/mongo/distinct",
                      {"connection_id": mc["connection_id"],
                       "collection": COLL, "field": "x"})
    check("M2 非 Mongo distinct → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:180])
    post("/api/disconnect", {"connection_id": mc["connection_id"]})

q(cid, 'command {"drop":"' + COLL + '"}')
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
