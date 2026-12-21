#!/usr/bin/env python3
"""MongoDB 聚合管道验收（POST /api/mongo/aggregate）

对标 Navicat 的 Aggregation Pipeline 工具：把聚合管道 JSON 数组发给
MongoDB 执行，结果按文档逐行返回（与 /api/query 的 Mongo 形状一致）。

覆盖：
  1. $match + $group + $sort（计数与排序正确）。
  2. 空管道返回集合全部文档；$project + $limit + $sort。
  3. $unwind 数组字段。
  4. max_documents 截断并标 truncated（默认 10000，上限 100000）。
  5. allow_disk_use=true 可用；$out 写入目标集合后能查到。
  6. 非法管道阶段 → ok:false + error；不存在的集合 → ok:true count=0。
  7. 参数校验：坏 JSON / 非对象 / 缺 collection / pipeline 非数组 /
     未知连接 / 非 MongoDB 连接 → 400 unsupported / 参数范围。

只依赖标准库；需要本地 mongo:27017（容器不在时套件级 SKIP）。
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
COLL = "uv_mongo_agg"
COLL_OUT = "uv_mongo_agg_out"

PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def post(path, payload, timeout=60):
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


def agg(cid, collection, pipeline, **kw):
    payload = {"connection_id": cid, "collection": collection,
               "pipeline": pipeline}
    payload.update(kw)
    return post("/api/mongo/aggregate", payload)


def unwrap(v):
    """解 canonical Extended JSON 里的数值/对象包装。"""
    if isinstance(v, dict):
        if "$numberInt" in v:
            return int(v["$numberInt"])
        if "$numberLong" in v:
            return int(v["$numberLong"])
        if "$numberDouble" in v:
            return float(v["$numberDouble"])
        if "$numberDecimal" in v:
            return float(v["$numberDecimal"])
        if "$oid" in v:
            return str(v["$oid"])
    return v


def docs_of(resp):
    out = []
    for row in resp.get("rows") or []:
        out.append(json.loads(row[0]))
    return out


print("=" * 66)
print("MongoDB 聚合管道验收（/api/mongo/aggregate）")
print("=" * 66)

rc = post("/api/connect", MONGO)[2]
if not rc.get("ok"):
    print("  [SKIP] 无法连接 MongoDB（服务未启动）")
    print("SKIP 无法连接 MongoDB（服务未启动）")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
cid = rc["connection_id"]

# 准备数据
q(cid, 'command {"drop":"%s"}' % COLL)
q(cid, 'command {"drop":"%s"}' % COLL_OUT)
FIXTURES = [
    {"name": "alice", "city": "bj", "age": 20, "tags": ["a", "b"]},
    {"name": "bob", "city": "sh", "age": 30, "tags": ["b"]},
    {"name": "carol", "city": "bj", "age": 25, "tags": ["a"]},
    {"name": "dave", "city": "gz", "age": 40, "tags": ["c", "a"]},
    {"name": "eve", "city": "sh", "age": 18, "tags": []},
]
for d in FIXTURES:
    q(cid, "insert %s %s" % (COLL, json.dumps(d, ensure_ascii=False)))

# ---------- A1 基本管道 ----------
print("\n[A1] $match + $group + $sort")
st, raw, r = agg(cid, COLL, [
    {"$match": {"age": {"$gte": 20}}},
    {"$group": {"_id": "$city", "n": {"$sum": 1}}},
    {"$sort": {"_id": 1}},
])
check("A1 ok:true count=3", st == 200 and r.get("ok") is True and
      r.get("count") == 3, raw[:220])
docs = docs_of(r)
got = {unwrap(d.get("_id")): unwrap(d.get("n")) for d in docs}
check("A1 group 结果 bj=2 gz=1 sh=1",
      got == {"bj": 2, "gz": 1, "sh": 1}, str(got))
check("A1 rows 形状：每行一个文档 JSON 字符串",
      all(isinstance(row, list) and len(row) == 1 and
          isinstance(row[0], str) for row in r.get("rows") or []))
check("A1 columns 为 [document]",
      (r.get("columns") or [{}])[0].get("name") == "document",
      str(r.get("columns")))

st, raw, r = agg(cid, COLL, [
    {"$sort": {"age": 1}},
    {"$limit": 2},
    {"$project": {"_id": 0, "name": 1, "age": 1}},
])
docs = docs_of(r)
check("A1 $sort+$limit+$project → 2 条 age 最小文档",
      r.get("count") == 2 and
      [d.get("name") for d in docs] == ["eve", "alice"] and
      all("age" in d and "_id" not in d for d in docs), str(docs))

st, raw, r = agg(cid, COLL, [])
check("A1 空管道返回全部 5 条", r.get("ok") is True and r.get("count") == 5,
      raw[:160])

# ---------- A2 $unwind / max_documents ----------
print("\n[A2] $unwind 与 max_documents")
st, raw, r = agg(cid, COLL, [
    {"$unwind": "$tags"},
    {"$group": {"_id": "$tags", "n": {"$sum": 1}}},
    {"$sort": {"_id": 1}},
])
docs = docs_of(r)
got = {unwrap(d.get("_id")): unwrap(d.get("n")) for d in docs}
check("A2 $unwind tags：a=3 b=2 c=1",
      r.get("ok") is True and got == {"a": 3, "b": 2, "c": 1}, str(got))

st, raw, r = agg(cid, COLL, [], max_documents=2)
check("A2 max_documents=2 → count=2 且 truncated=true",
      r.get("ok") is True and r.get("count") == 2 and
      r.get("truncated") is True, raw[:180])
st, raw, r = agg(cid, COLL, [], max_documents=100)
check("A2 max_documents=100 → count=5 且 truncated=false",
      r.get("count") == 5 and r.get("truncated") is False, raw[:180])

st, raw, r = agg(cid, COLL, [{"$match": {"city": "bj"}}], allow_disk_use=True)
check("A2 allow_disk_use=true 正常执行",
      r.get("ok") is True and r.get("count") == 2, raw[:160])

# ---------- A3 $out / 错误 / 参数校验 ----------
print("\n[A3] $out、错误与参数校验")
st, raw, r = agg(cid, COLL, [
    {"$match": {"city": "bj"}},
    {"$out": COLL_OUT},
])
check("A3 $out ok:true", r.get("ok") is True, raw[:200])
st, raw, r = agg(cid, COLL_OUT, [])
check("A3 $out 目标集合可查询（2 条）",
      r.get("ok") is True and r.get("count") == 2, raw[:200])

st, raw, r = agg(cid, COLL, [{"$bogusStage": {}}])
check("A3 非法阶段 → ok:false + error",
      r.get("ok") is False and r.get("error"), raw[:240])

st, raw, r = agg(cid, "uv_mongo_no_such_coll", [])
check("A3 不存在的集合 → ok:true count=0",
      r.get("ok") is True and r.get("count") == 0, raw[:200])

st, raw, _ = post("/api/mongo/aggregate", "{bad json")
check("A3 坏 JSON → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/aggregate", [])
check("A3 非对象 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/aggregate", {"connection_id": cid})
check("A3 缺 collection → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/aggregate", {"connection_id": cid,
                                          "collection": COLL})
check("A3 缺 pipeline → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/aggregate", {"connection_id": cid,
                                          "collection": COLL,
                                          "pipeline": {}})
check("A3 pipeline 非数组 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/aggregate", {"connection_id": cid,
                                          "collection": 123,
                                          "pipeline": []})
check("A3 collection 非字符串 → 400", st == 400, raw[:140])
st, raw, _ = agg(cid, COLL, [], max_documents=0)
check("A3 max_documents=0 → 400", st == 400, raw[:140])
st, raw, _ = agg(cid, COLL, [], max_documents=100001)
check("A3 max_documents 超上限 → 400", st == 400, raw[:140])
st, raw, _ = agg(cid, COLL, [], allow_disk_use="yes")
check("A3 allow_disk_use 非布尔 → 400", st == 400, raw[:140])
st, raw, r = agg("c-no-such", COLL, [])
check("A3 未知连接 → 400", st == 400, raw[:140])

# 非 MongoDB 连接
mys = post("/api/connect", MYSQL)[2]
if check("A3 连接 MySQL", mys.get("ok") is True, str(mys)[:120]):
    st, raw, r = agg(mys["connection_id"], COLL, [])
    check("A3 非 MongoDB 连接 → 400 unsupported",
          st == 400 and r.get("ok") is False and
          r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": mys["connection_id"]})

# 清理
q(cid, 'command {"drop":"%s"}' % COLL)
q(cid, 'command {"drop":"%s"}' % COLL_OUT)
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
