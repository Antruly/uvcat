#!/usr/bin/env python3
"""uvcat Redis 后端验收（需要本地 redis:6379）"""
import json, sys, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
CONN, PASS, FAIL = None, [], []

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.loads(r.read().decode('utf-8'))

def get(path):
    with urllib.request.urlopen(API + path, timeout=60) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def r(cmd):
    return post("/api/query", {"connection_id": CONN, "sql": cmd})

print("=" * 66)
print("Redis 后端验收")
print("=" * 66)

r0 = get("/api/backends")
avail = next((b["available"] for b in r0["backends"] if b["kind"]=="redis"), False)
if not avail:
    print("SKIP redis 后端未编译")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
try:
    r0 = post("/api/connect", {"kind":"redis","host":"127.0.0.1","port":6379,"database":"0"})
except Exception as _e:
    r0 = {"ok": False, "error": str(_e)}
if not r0.get("ok"):
    print(f"  [SKIP] 连接 Redis 不可用: {str(r0.get('error',''))[:160]}")
    print("SKIP Redis 服务未启动")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
check("R1 后端可用" if "redis" == "redis" else "M1 后端可用", True)
check("R2 连接" if "redis" == "redis" else "M2 连接", True, r0.get("connection_id"))
CONN = r0.get("connection_id")

# 清理
for k in ("uvdb:k1","uvdb:k2","uvdb:h"):
    r(f"DEL {k}")

r0 = r("SET uvdb:k1 你好世界")
check("R3 SET", r0["ok"] and r0["rows"][0][0] == "OK")

r0 = r("GET uvdb:k1")
check("R4 GET", r0["ok"] and r0["rows"][0][0] == "你好世界", r0["rows"][0][0])

r0 = r("GET uvdb:nokey")
check("R5 不存在的 key → NULL", r0["rows"][0][0] == "\\N", r0["rows"][0][0])

r0 = r("INCR uvdb:counter")
check("R6 INCR（数字）", r0["ok"] and r0["rows"][0][0] == "1", r0["rows"][0][0])

r0 = r("HSET uvdb:h name 张三 age 28")
check("R7 HSET", r0["ok"])

r0 = r("HGETALL uvdb:h")
check("R8 HGETALL", r0["ok"] and "张三" in r0["rows"][0][0], r0["rows"][0][0][:60])

r0 = r("KEYS uvdb:*")
check("R9 KEYS", r0["ok"] and len(r0["rows"]) >= 3, f"{len(r0['rows'])} 个")

r0 = r("INVALID_COMMAND_XYZ a")
check("R10 错误命令", not r0["ok"] and "ERR" in r0.get("error",""), r0.get("error","")[:50])

r0 = r("DEL uvdb:k1")
check("R11 DEL", r0["ok"] and r0["rows"][0][0] == "1", r0["rows"][0][0])

# 清理
for k in ("uvdb:k1","uvdb:k2","uvdb:h","uvdb:counter"):
    r(f"DEL {k}")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
