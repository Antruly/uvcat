#!/usr/bin/env python3
"""MongoDB 文档 CRUD / 集合与索引管理验收

接口（均为 POST，除列表为 GET 或 POST 二选一，这里约定）：
  POST /api/mongo/find     {connection_id, collection, filter?, projection?,
                            sort?, skip?, limit?}
  POST /api/mongo/insert   {connection_id, collection, document | documents[]}
  POST /api/mongo/update   {connection_id, collection, filter, update,
                            upsert?, multi?}
  POST /api/mongo/delete   {connection_id, collection, filter?, multi?}
  GET  /api/mongo/collections?connection_id=
  POST /api/mongo/collection {connection_id, collection, action:create|drop}
  GET  /api/mongo/indexes?connection_id=&collection=
  POST /api/mongo/index     {connection_id, collection, action:create|drop,
                             key?, name?, unique?}

覆盖插入/查询（filter/projection/sort/skip/limit/truncated）/更新（单条/多条/
upsert）/删除（单条/multi）/集合创建列表删除/索引创建列表删除/约束生效/
参数校验/非 Mongo 连接 unsupported。
"""
from verify_creds import cred as _vc
import json
import sys
import urllib.error
import urllib.parse
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_test"}
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"]]
COLL = "uv_mongo_crud"
COLL2 = "uv_mongo_coll"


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


def q(cid, cmd):
    return post("/api/query", {"connection_id": cid, "sql": cmd})[2]


def mfind(cid, coll, **kw):
    p = {"connection_id": cid, "collection": coll}
    p.update(kw)
    return post("/api/mongo/find", p)


def m_insert(cid, coll, **kw):
    p = {"connection_id": cid, "collection": coll}
    p.update(kw)
    return post("/api/mongo/insert", p)


def m_update(cid, coll, flt, upd, **kw):
    p = {"connection_id": cid, "collection": coll, "filter": flt,
         "update": upd}
    p.update(kw)
    return post("/api/mongo/update", p)


def m_delete(cid, coll, flt=None, **kw):
    p = {"connection_id": cid, "collection": coll}
    if flt is not None:
        p["filter"] = flt
    p.update(kw)
    return post("/api/mongo/delete", p)


print("=" * 66)
print("MongoDB 文档 CRUD / 集合 / 索引验收")
print("=" * 66)

try:
    st, raw, cc = post("/api/connect", MONGO)
except Exception as _e:
    st, raw, cc = 0, str(_e), {"ok": False, "error": str(_e)}
if not (cc.get("ok") is True):
    print("  [SKIP] M0 连接 MongoDB（服务未启动）")
    print("SKIP MongoDB 服务未启动")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
cid = cc["connection_id"]
q(cid, "command {\"drop\":\"" + COLL + "\"}")
q(cid, "command {\"drop\":\"" + COLL2 + "\"}")

# C1 插入
st, raw, r = m_insert(cid, COLL, document={
    "name": "Alice", "age": 30, "email": "alice@example.com",
    "tags": ["a", "b"]})
check("C1 单文档插入 ok inserted=1",
      st == 200 and r.get("ok") is True and r.get("inserted") == 1,
      raw[:220])
st, raw, r = m_insert(cid, COLL, documents=[
    {"name": "Bob", "age": 20, "email": "bob@example.com"},
    {"name": "Carol", "age": 40, "email": "carol@example.com"}])
check("C1 多文档插入 ok inserted=2",
      st == 200 and r.get("ok") is True and r.get("inserted") == 2,
      raw[:220])

# C2 查询
st, raw, r = mfind(cid, COLL, sort={"age": 1}, limit=10)
names = [d.get("name") for d in r.get("docs", [])]
check("C2 find 全量 + sort=age:1 → Bob,Alice,Carol",
      r.get("ok") is True and r.get("count") == 3 and
      names == ["Bob", "Alice", "Carol"] and r.get("truncated") is False,
      raw[:260])
st, raw, r = mfind(cid, COLL, filter={"age": {"$gte": 25}}, limit=10)
check("C2 find filter age>=25 → Alice,Carol",
      r.get("ok") is True and
      sorted(d.get("name") for d in r.get("docs", [])) == ["Alice", "Carol"],
      raw[:260])
st, raw, r = mfind(cid, COLL, filter={"name": "Alice"},
                   projection={"name": 1, "_id": 0}, limit=10)
d0 = r.get("docs", [{}])[0]
check("C2 projection 只返回 name",
      r.get("ok") is True and d0 == {"name": "Alice"}, raw[:240])
st, raw, r = mfind(cid, COLL, sort={"age": -1}, limit=2)
check("C2 limit=2 + 超出 truncated=true（有 3 条）",
      r.get("ok") is True and r.get("count") == 2 and
      r.get("truncated") is True and
      [d.get("name") for d in r.get("docs", [])] == ["Carol", "Alice"],
      raw[:260])
st, raw, r = mfind(cid, COLL, sort={"age": 1}, skip=1, limit=10)
check("C2 skip=1 跳过 Bob → Alice,Carol",
      r.get("ok") is True and
      [d.get("name") for d in r.get("docs", [])] == ["Alice", "Carol"] and
      r.get("truncated") is False, raw[:260])
st, raw, r = mfind(cid, COLL, filter={"name": "NoSuch"})
check("C2 无匹配返回空 docs", r.get("ok") is True and r.get("docs") == []
      and r.get("count") == 0, raw[:200])

# C3 更新
st, raw, r = m_update(cid, COLL, {"name": "Alice"}, {"$set": {"age": 31}})
check("C3 update 单条 matched=1 modified=1",
      st == 200 and r.get("ok") is True and r.get("matched") == 1 and
      r.get("modified") == 1, raw[:260])
st, raw, r = mfind(cid, COLL, filter={"name": "Alice"})
check("C3 Alice age 已改为 31",
      r.get("docs", [{}])[0].get("age") == 31, raw[:200])
st, raw, r = m_update(cid, COLL, {"age": {"$gte": 20}},
                      {"$inc": {"age": 1}}, multi=True)
check("C3 update multi matched=3 modified=3",
      st == 200 and r.get("ok") is True and r.get("matched") == 3 and
      r.get("modified") == 3, raw[:260])
st, raw, r = mfind(cid, COLL, sort={"age": 1}, limit=10)
check("C3 multi 后年龄 Bob21/Alice32/Carol41",
      [d.get("age") for d in r.get("docs", [])] == [21, 32, 41], raw[:220])
st, raw, r = m_update(cid, COLL, {"name": "Zoe"},
                      {"$set": {"age": 22, "email": "zoe@example.com"}},
                      upsert=True)
check("C3 update upsert=true 插入新文档",
      st == 200 and r.get("ok") is True and r.get("upserted") == 1,
      raw[:260])
st, raw, r = mfind(cid, COLL, filter={"name": "Zoe"})
check("C3 upsert 后能查到 Zoe age=22",
      len(r.get("docs", [])) == 1 and r["docs"][0].get("age") == 22,
      raw[:220])

# C4 删除
st, raw, r = m_delete(cid, COLL, {"name": "Zoe"})
check("C4 delete 单条 deleted=1",
      st == 200 and r.get("ok") is True and r.get("deleted") == 1, raw[:220])
st, raw, r = mfind(cid, COLL, filter={"name": "Zoe"})
check("C4 Zoe 已删除", r.get("count") == 0, raw[:160])
st, raw, r = m_delete(cid, COLL, {"age": {"$gte": 0}}, multi=True)
check("C4 delete multi=true 删除剩余 3 条",
      st == 200 and r.get("ok") is True and r.get("deleted") == 3, raw[:220])
st, raw, r = mfind(cid, COLL)
check("C4 集合已空", r.get("count") == 0, raw[:160])

# C5 集合管理
st, raw, r = post("/api/mongo/collection",
                  {"connection_id": cid, "collection": COLL2, "action": "create"})
check("C5 create collection ok", st == 200 and r.get("ok") is True, raw[:220])
st, raw, r = get(f"/api/mongo/collections?connection_id={cid}")
names = [c.get("name") for c in r.get("collections", [])]
check("C5 collections 列表包含新集合",
      r.get("ok") is True and COLL2 in names and COLL in names, raw[:280])
st, raw, r = post("/api/mongo/collection",
                  {"connection_id": cid, "collection": COLL2, "action": "create"})
check("C5 重复创建 → ok:false failed（HTTP 200）",
      st == 200 and r.get("ok") is False and r.get("code") == "failed", raw[:220])
st, raw, r = post("/api/mongo/collection",
                  {"connection_id": cid, "collection": COLL2, "action": "drop"})
check("C5 drop collection ok", st == 200 and r.get("ok") is True, raw[:220])
st, raw, r = get(f"/api/mongo/collections?connection_id={cid}")
check("C5 drop 后列表不再包含",
      COLL2 not in [c.get("name") for c in r.get("collections", [])],
      raw[:240])

# C6 索引管理（在 COLL 上）
m_insert(cid, COLL, document={"name": "Indexed", "age": 1,
                              "email": "u@example.com"})
st, raw, r = post("/api/mongo/index", {
    "connection_id": cid, "collection": COLL, "action": "create",
    "key": {"name": 1}, "name": "idx_name"})
check("C6 create index ok", st == 200 and r.get("ok") is True, raw[:220])
st, raw, r = post("/api/mongo/index", {
    "connection_id": cid, "collection": COLL, "action": "create",
    "key": {"email": 1}, "name": "idx_email_unique", "unique": True})
check("C6 create unique index ok", st == 200 and r.get("ok") is True, raw[:220])
st, raw, r = get(f"/api/mongo/indexes?connection_id={cid}&collection={COLL}")
imap = {x.get("name"): x for x in r.get("indexes", [])}
check("C6 listIndexes 包含 idx_name(idx) 与 idx_email_unique(unique) 及 _id_",
      r.get("ok") is True and "_id_" in imap and
      "idx_name" in imap and "idx_email_unique" in imap and
      imap["idx_email_unique"].get("unique") is True and
      imap["idx_name"].get("key", {}).get("name") == 1, raw[:320])
dup = m_insert(cid, COLL, document={"name": "Dup", "age": 2,
                                    "email": "u@example.com"})
check("C6 唯一索引阻止重复 email 插入",
      dup[2].get("ok") is False and dup[2].get("code") == "failed",
      dup[1][:220])
st, raw, r = post("/api/mongo/index", {
    "connection_id": cid, "collection": COLL, "action": "drop",
    "name": "idx_name"})
check("C6 drop index ok", st == 200 and r.get("ok") is True, raw[:220])
st, raw, r = get(f"/api/mongo/indexes?connection_id={cid}&collection={COLL}")
imap2 = {x.get("name") for x in r.get("indexes", [])}
check("C6 drop 后 idx_name 消失、unique 索引仍存在",
      "idx_name" not in imap2 and "idx_email_unique" in imap2,
      raw[:240])
st, raw, r = post("/api/mongo/index", {
    "connection_id": cid, "collection": COLL, "action": "drop",
    "name": "idx_email_unique"})
check("C6 drop unique index ok", st == 200 and r.get("ok") is True, raw[:220])
m_insert(cid, COLL, document={"name": "Dup2", "age": 3,
                              "email": "u@example.com"})
st, raw, r = mfind(cid, COLL, filter={"email": "u@example.com"})
check("C6 drop unique 后可插入重复 email",
      r.get("ok") is True and r.get("count") == 2, raw[:200])

# C7 参数校验 / 非 Mongo
st, raw, _ = post("/api/mongo/find", {"collection": COLL})
check("C7 缺 connection_id → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/find", {"connection_id": cid,
                                      "collection": COLL, "filter": "x"})
check("C7 filter 非对象 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/find", {"connection_id": cid, "collection": COLL,
                                      "limit": 0})
check("C7 limit=0 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/insert", {"connection_id": cid,
                                        "collection": COLL})
check("C7 insert 缺 document/documents → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/insert", {"connection_id": cid,
                                        "collection": COLL,
                                        "document": [1, 2]})
check("C7 insert document 非对象 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/update", {"connection_id": cid,
                                        "collection": COLL,
                                        "filter": {}})
check("C7 update 缺 update → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/update", {"connection_id": cid,
                                        "collection": COLL,
                                        "filter": {}, "update": "x"})
check("C7 update 非对象 → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/index", {"connection_id": cid,
                                       "collection": COLL, "action": "create",
                                       "key": {}})
check("C7 create index 缺 key → 400", st == 400, raw[:140])
st, raw, _ = post("/api/mongo/index", {"connection_id": cid,
                                       "collection": COLL, "action": "drop"})
check("C7 drop index 缺 name → 400", st == 400, raw[:140])
st, raw, r = post("/api/mongo/collection",
                  {"connection_id": cid, "collection": "uv_mongo_nope",
                   "action": "drop"})
check("C7 drop 不存在集合 → ok:false failed（HTTP 200）",
      st == 200 and r.get("ok") is False and r.get("code") == "failed",
      raw[:220])

mc = post("/api/connect", MYSQL)[2]
if mc.get("ok"):
    mcid = mc["connection_id"]
    st, raw, r = mfind(mcid, COLL)
    check("C7 非 Mongo /api/mongo/find → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    st, raw, r = post("/api/mongo/collection",
                      {"connection_id": mcid, "collection": COLL,
                       "action": "create"})
    check("C7 非 Mongo /api/mongo/collection → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": mcid})

rc = post("/api/connect", REDIS)[2]
if rc.get("ok"):
    rcid = rc["connection_id"]
    st, raw, r = get(f"/api/mongo/indexes?connection_id={rcid}&collection=x")
    check("C7 非 Mongo /api/mongo/indexes → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": rcid})

q(cid, "command {\"drop\":\"" + COLL + "\"}")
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
