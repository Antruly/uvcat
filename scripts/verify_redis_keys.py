#!/usr/bin/env python3
"""Redis 结构化 Key 浏览/编辑验收

接口：
  GET  /api/redis/keys?connection_id=&pattern=*&cursor=0&count=100&type=
  GET  /api/redis/key?connection_id=&key=&limit=1000
  POST /api/redis/key/write {connection_id, op, key, ...}

覆盖：
  R1 SCAN 列表：pattern 过滤、TYPE/TTL 附带、分页 cursor、type 过滤；
  R2 string：set/append/ttl/expire/persist、GET 值；
  R3 hash：hset/hdel + HGETALL 读取；
  R4 list：lpush/rpush/lset/lpop/rpop + 分页 limit/truncated；
  R5 set：sadd/srem + SMEMBERS 读取；
  R6 zset：zadd/zrem + ZRANGE WITHSCORES；
  R7 stream：XRANGE 读取；
  R8 del / rename / renamenx（目标存在返回 0）；
  R9 缺失 key、参数校验、非 Redis 连接 unsupported。
"""
from verify_creds import cred as _vc
import json
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"]]
PREFIX = "uv_comp:"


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


def scan(cid, **kw):
    params = {"connection_id": cid}
    params.update(kw)
    qs = urllib.parse.urlencode(params)
    return get("/api/redis/keys?" + qs)


def key_get(cid, key, limit=None):
    params = {"connection_id": cid, "key": key}
    if limit is not None:
        params["limit"] = limit
    return get("/api/redis/key?" + urllib.parse.urlencode(params))


def write(cid, op, key, **kw):
    p = {"connection_id": cid, "op": op, "key": key}
    p.update(kw)
    return post("/api/redis/key/write", p)


print("=" * 66)
print("Redis 结构化 Key 浏览 / 编辑验收")
print("=" * 66)

try:
    st, raw, cc = post("/api/connect", REDIS)
except Exception as _e:
    st, raw, cc = 0, str(_e), {"ok": False, "error": str(_e)}
if not (cc.get("ok") is True):
    print("  [SKIP] R0 连接 Redis（服务未启动）")
    print("SKIP Redis 服务未启动")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
cid = cc["connection_id"]
# 清理可能残留的测试 key
for k in ["str", "hash", "list", "list5", "set", "zset", "stream", "ren",
          "ren2"]:
    q(cid, f"DEL {PREFIX}{k}")

# R1 SCAN
r = write(cid, "set", PREFIX + "str", value="hello")[2]
check("R1 写入 string key ok", r.get("ok") is True and r.get("result") == "OK",
      str(r)[:180])
r = write(cid, "hset", PREFIX + "hash", field="name", value="Alice")[2]
check("R1 写入 hash key ok", r.get("ok") is True and r.get("result") == 1,
      str(r)[:180])
st, raw, r = scan(cid, pattern=PREFIX + "*", count=100)
keys = {k["key"]: k for k in r.get("keys", [])}
check("R1 SCAN pattern 过滤 + TYPE/TTL",
      st == 200 and r.get("ok") is True and
      PREFIX + "str" in keys and PREFIX + "hash" in keys and
      keys[PREFIX + "str"]["type"] == "string" and
      keys[PREFIX + "hash"]["type"] == "hash" and
      keys[PREFIX + "str"]["ttl"] == -1, raw[:320])
st, raw, r = scan(cid, pattern=PREFIX + "*", count=1)
check("R1 SCAN count=1 分页：返回 cursor 字段，done 与 cursor==0 一致",
      st == 200 and r.get("ok") is True and
      (r.get("done") is True) == (r.get("cursor") == "0") and
      isinstance(r.get("cursor"), str), raw[:260])
st, raw, r = scan(cid, pattern=PREFIX + "*", count=100, type="hash")
check("R1 SCAN type=hash 只返回 hash 类型",
      r.get("ok") is True and all(k["type"] == "hash" for k in r.get("keys", [])) and
      any(k["key"] == PREFIX + "hash" for k in r.get("keys", [])), raw[:260])

# R2 string
st, raw, r = key_get(cid, PREFIX + "str")
check("R2 GET string：type/value/length/ttl/exists",
      r.get("ok") is True and r.get("exists") is True and
      r.get("type") == "string" and r.get("value") == "hello" and
      r.get("length") == 5 and r.get("total") == 5 and r.get("ttl") == -1,
      raw[:260])
r = write(cid, "append", PREFIX + "str", value=" world")[2]
check("R2 APPEND → 返回新长度 11", r.get("ok") is True and r.get("result") == 11,
      str(r)[:180])
r = key_get(cid, PREFIX + "str")[2]
check("R2 APPEND 后值 = hello world", r.get("value") == "hello world", raw[:160])
r = write(cid, "set", PREFIX + "str", value="v2", ttl=60)[2]
r2 = key_get(cid, PREFIX + "str")[2]
check("R2 SET EX 60：value=v2 且 ttl 1..60",
      r.get("ok") is True and r2.get("value") == "v2" and
      0 < r2.get("ttl", -1) <= 60, str(r2)[:220])
r = write(cid, "expire", PREFIX + "str", ttl=120)[2]
r2 = key_get(cid, PREFIX + "str")[2]
check("R2 EXPIRE 120 生效（返回 1，ttl 变大）",
      r.get("ok") is True and r.get("result") == 1 and
      60 < r2.get("ttl", -1) <= 120, str(r2)[:200])
r = write(cid, "persist", PREFIX + "str")[2]
r2 = key_get(cid, PREFIX + "str")[2]
check("R2 PERSIST → 返回 1，ttl=-1",
      r.get("ok") is True and r.get("result") == 1 and r2.get("ttl") == -1,
      str(r)[:160] + " " + str(r2)[:120])
r = write(cid, "set", PREFIX + "str", value="other", nx=True)[2]
r2 = key_get(cid, PREFIX + "str")[2]
check("R2 SET NX 已存在 → result:null 且值不变",
      r.get("ok") is True and r.get("result") is None and
      r2.get("value") == "v2", str(r)[:160])
r = write(cid, "set", PREFIX + "nostr", value="x", xx=True)[2]
check("R2 SET XX 不存在 → result:null", r.get("ok") is True and
      r.get("result") is None, str(r)[:160])

# R3 hash
write(cid, "hset", PREFIX + "hash", field="role", value="admin")
st, raw, r = key_get(cid, PREFIX + "hash")
pairs = {p["field"]: p["value"] for p in r.get("pairs", [])}
check("R3 HGETALL 读取 hash（含字段值）",
      r.get("ok") is True and r.get("type") == "hash" and r.get("total") == 2 and
      pairs == {"name": "Alice", "role": "admin"}, raw[:260])
r = write(cid, "hdel", PREFIX + "hash", field="role")[2]
r2 = key_get(cid, PREFIX + "hash")[2]
check("R3 HDEL 删除字段 → 返回 1，total=1",
      r.get("ok") is True and r.get("result") == 1 and r2.get("total") == 1,
      str(r)[:160] + " " + str(r2)[:140])

# R4 list
write(cid, "rpush", PREFIX + "list", value="one")
write(cid, "rpush", PREFIX + "list", value="two")
r = write(cid, "lpush", PREFIX + "list", value="zero")[2]
check("R4 LPUSH 返回长度 3", r.get("ok") is True and r.get("result") == 3,
      str(r)[:160])
r = key_get(cid, PREFIX + "list")[2]
check("R4 LRANGE 读取 list 顺序 [zero,one,two]",
      r.get("type") == "list" and r.get("items") == ["zero", "one", "two"] and
      r.get("total") == 3, str(r)[:220])
r = write(cid, "lset", PREFIX + "list", index=1, value="ONE")[2]
r2 = key_get(cid, PREFIX + "list")[2]
check("R4 LSET 修改下标 1",
      r.get("ok") is True and r2.get("items") == ["zero", "ONE", "two"],
      str(r)[:160] + " " + str(r2)[:180])
r = write(cid, "lpop", PREFIX + "list")[2]
r2 = write(cid, "rpop", PREFIX + "list")[2]
r3 = key_get(cid, PREFIX + "list")[2]
check("R4 LPOP=zero / RPOP=two，剩余 [ONE]",
      r.get("result") == "zero" and r2.get("result") == "two" and
      r3.get("items") == ["ONE"], str(r)[:120] + " " + str(r2)[:120])
for i in range(5):
    write(cid, "rpush", PREFIX + "list5", value=str(i))
r = key_get(cid, PREFIX + "list5", limit=2)[2]
check("R4 limit=2 → items 2 条且 truncated=true total=5",
      r.get("items") == ["0", "1"] and r.get("truncated") is True and
      r.get("total") == 5, str(r)[:240])

# R5 set
r = write(cid, "sadd", PREFIX + "set", members=["a", "b", "c"])[2]
check("R5 SADD 3 个成员返回 3", r.get("ok") is True and r.get("result") == 3,
      str(r)[:160])
r = key_get(cid, PREFIX + "set")[2]
check("R5 SMEMBERS 读取 set",
      r.get("type") == "set" and r.get("total") == 3 and
      sorted(r.get("items", [])) == ["a", "b", "c"], str(r)[:220])
r = write(cid, "srem", PREFIX + "set", members=["b"])[2]
r2 = key_get(cid, PREFIX + "set")[2]
check("R5 SREM 移除 b",
      r.get("result") == 1 and sorted(r2.get("items", [])) == ["a", "c"],
      str(r)[:160] + " " + str(r2)[:160])

# R6 zset
write(cid, "zadd", PREFIX + "zset", score="2.5", member="two")
r = write(cid, "zadd", PREFIX + "zset", score="1", member="one")[2]
check("R6 ZADD 返回 1", r.get("ok") is True and r.get("result") == 1,
      str(r)[:160])
r = key_get(cid, PREFIX + "zset")[2]
zp = [(p["field"], p["value"]) for p in r.get("pairs", [])]
check("R6 ZRANGE WITHSCORES 按分值排序",
      r.get("type") == "zset" and r.get("total") == 2 and
      len(zp) == 2 and zp[0][0] == "one" and float(zp[0][1]) == 1.0 and
      zp[1][0] == "two" and float(zp[1][1]) == 2.5, str(r)[:260])
r = write(cid, "zrem", PREFIX + "zset", member="one")[2]
r2 = key_get(cid, PREFIX + "zset")[2]
check("R6 ZREM 移除 one，剩余 two",
      r.get("result") == 1 and r2.get("total") == 1 and
      r2.get("pairs") and r2["pairs"][0]["field"] == "two",
      str(r)[:150] + " " + str(r2)[:160])

# R7 stream
q(cid, f"XADD {PREFIX}stream * f1 v1")
q(cid, f"XADD {PREFIX}stream * f2 v2")
r = key_get(cid, PREFIX + "stream")[2]
check("R7 stream：XRANGE entries 读取 id + fields",
      r.get("ok") is True and r.get("type") == "stream" and
      r.get("total") == 2 and len(r.get("entries", [])) == 2 and
      r["entries"][0].get("id") and
      any(f == {"field": "f1", "value": "v1"}
          for f in r["entries"][0].get("fields", [])), str(r)[:300])

# R8 rename / del / missing
r = write(cid, "rename", PREFIX + "list", new_key=PREFIX + "ren")[2]
check("R8 RENAME 成功", r.get("ok") is True and r.get("result") == "OK",
      str(r)[:160])
check("R8 旧 key 不存在 / 新 key 存在",
      key_get(cid, PREFIX + "list")[2].get("exists") is False and
      key_get(cid, PREFIX + "ren")[2].get("exists") is True)
write(cid, "set", PREFIX + "ren2", value="target")
r = write(cid, "rename", PREFIX + "ren", new_key=PREFIX + "ren2", nx=True)[2]
check("R8 RENAMENX 目标存在 → 返回 0",
      r.get("ok") is True and r.get("result") == 0, str(r)[:160])
r = write(cid, "del", PREFIX + "ren")[2]
check("R8 DEL 返回 1", r.get("ok") is True and r.get("result") == 1,
      str(r)[:160])
st, raw, r = key_get(cid, PREFIX + "missing")
check("R8 缺失 key → exists=false type=none ttl=-2",
      st == 200 and r.get("ok") is True and r.get("exists") is False and
      r.get("type") == "none" and r.get("ttl") == -2, raw[:220])

# R9 校验 / 非 Redis
st, raw, r = write(cid, "bogus", PREFIX + "x")
check("R9 未知 op → 400", st == 400, raw[:140])
st, raw, r = post("/api/redis/key/write", {"connection_id": cid, "op": "set",
                                           "value": "x"})
check("R9 缺 key → 400", st == 400, raw[:140])
st, raw, r = write(cid, "set", PREFIX + "x")
check("R9 set 缺 value → 400", st == 400, raw[:140])
st, raw, r = write(cid, "set", PREFIX + "x", value="a", nx=True, xx=True)
check("R9 nx+xx 同时 → 400", st == 400, raw[:140])
st, raw, r = write(cid, "lset", PREFIX + "list5", index=0)
check("R9 lset 缺 value → 400", st == 400, raw[:140])
st, raw, r = write(cid, "zadd", PREFIX + "zset", member="m")
check("R9 zadd 缺 score → 400", st == 400, raw[:140])
st, raw, r = write(cid, "sadd", PREFIX + "set", members=[])
check("R9 sadd 空 members → 400", st == 400, raw[:140])
st, raw, r = write(cid, "expire", PREFIX + "str", ttl=0)
check("R9 expire ttl=0 → 400", st == 400, raw[:140])
st, raw, r = key_get(cid, "")
check("R9 空 key → 400", st == 400, raw[:140])
st, raw, r = scan(cid, cursor="abc", count=10)
check("R9 非法 cursor → 400", st == 400, raw[:140])
st, raw, r = scan(cid, count=0)
check("R9 count=0 → 400", st == 400, raw[:140])
st, raw, r = scan(cid, type="bogus")
check("R9 非法 type → 400", st == 400, raw[:140])
st, raw, _ = post("/api/redis/key/write", {"op": "set", "key": "x",
                                           "value": "y"})
check("R9 缺 connection_id → 400", st == 400, raw[:140])
st, raw, _ = post("/api/redis/key/write", {"connection_id": "c-nope",
                                           "op": "set", "key": "x",
                                           "value": "y"})
check("R9 未知连接 → 400", st == 400, raw[:140])

# 非 Redis 连接
mc = post("/api/connect", MYSQL)[2]
if check("R9 连接 MySQL", mc.get("ok") is True, str(mc)[:120]):
    mcid = mc["connection_id"]
    st, raw, r = scan(mcid)
    check("R9 非 Redis /api/redis/keys → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    st, raw, r = post("/api/redis/key/write",
                      {"connection_id": mcid, "op": "del", "key": "x"})
    check("R9 非 Redis /api/redis/key/write → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": mcid})

for k in ["str", "hash", "list", "list5", "set", "zset", "stream", "ren",
          "ren2", "nostr"]:
    write(cid, "del", PREFIX + k)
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
