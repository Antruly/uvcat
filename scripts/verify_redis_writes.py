#!/usr/bin/env python3
"""Redis 写入扩展验收（INCR/DECR/XADD/XDEL）

POST /api/redis/key/write：
  op=incr / decr（字符串计数器）；op=xadd {fields:{f:v,...}, id?} 返回新条目 id；
  op=xdel {id} 删除条目；配合 GET /api/redis/key 验证 stream 读取。
"""
import json
import sys
import urllib.error
import urllib.parse
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
PASS, FAIL = [], []
K_CNT = "uv_comp:rw:cnt"
K_STR = "uv_comp:rw:stream"


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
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


def write(cid, op, key, **kw):
    p = {"connection_id": cid, "op": op, "key": key}
    p.update(kw)
    return post("/api/redis/key/write", p)


def key_get(cid, key):
    return get("/api/redis/key?" + urllib.parse.urlencode(
        {"connection_id": cid, "key": key}))[2]


print("=" * 66)
print("Redis 写入扩展验收（INCR / DECR / XADD / XDEL）")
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
write(cid, "del", K_CNT)
write(cid, "del", K_STR)

st, raw, r = write(cid, "incr", K_CNT)
check("R1 INCR 新 key → 1", st == 200 and r.get("ok") is True and
      r.get("result") == 1, raw[:180])
st, raw, r = write(cid, "incr", K_CNT)
check("R1 INCR 再 +1 → 2", r.get("result") == 2, raw[:160])
st, raw, r = write(cid, "decr", K_CNT)
check("R1 DECR → 1", r.get("result") == 1, raw[:160])
kg = key_get(cid, K_CNT)
check("R1 key_get 看到计数器字符串 \"1\"",
      kg.get("type") == "string" and kg.get("value") == "1", str(kg)[:200])

# stream xadd/xdel
st, raw, r = write(cid, "xadd", K_STR, fields={"a": "1", "b": "two"})
sid = r.get("result")
check("R2 XADD * 返回条目 id",
      st == 200 and r.get("ok") is True and isinstance(sid, str) and "-" in sid,
      raw[:200])
st, raw, r = write(cid, "xadd", K_STR, id="9999999999999-0", fields={"x": "y"})
check("R2 XADD 指定 id 9999999999999-0 返回该 id",
      r.get("ok") is True and r.get("result") == "9999999999999-0", raw[:200])
kg = key_get(cid, K_STR)
check("R2 stream 读取含两条 entry 与 fields",
      kg.get("type") == "stream" and kg.get("total") == 2 and
      len(kg.get("entries", [])) == 2 and
      any(e.get("id") == "9999999999999-0" and
          any(f == {"field": "x", "value": "y"} for f in e.get("fields", []))
          for e in kg.get("entries", [])), str(kg)[:260])
st, raw, r = write(cid, "xdel", K_STR, id="9999999999999-0")
kg = key_get(cid, K_STR)
check("R2 XDEL 删除指定条目 → 返回 1，剩余 1 条",
      r.get("ok") is True and r.get("result") == 1 and kg.get("total") == 1 and
      len(kg.get("entries", [])) == 1, raw[:200] + " " + str(kg)[:160])

# 校验
st, raw, r = write(cid, "xadd", K_STR)
check("R3 xadd 缺 fields → 400", st == 400, raw[:160])
st, raw, r = write(cid, "xdel", K_STR)
check("R3 xdel 缺 id → 400", st == 400, raw[:160])
st, raw, r = write(cid, "xadd", K_STR, fields="bad")
check("R3 xadd fields 非对象 → 400", st == 400, raw[:160])

write(cid, "del", K_CNT)
write(cid, "del", K_STR)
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
