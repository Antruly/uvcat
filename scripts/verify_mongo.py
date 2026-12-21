#!/usr/bin/env python3
"""uvcat MongoDB 后端验收（需要本地 mongo:27017）"""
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

def m(cmd):
    return post("/api/query", {"connection_id": CONN, "sql": cmd})

print("=" * 66)
print("MongoDB 后端验收")
print("=" * 66)

r0 = get("/api/backends")
avail = next((b["available"] for b in r0["backends"] if b["kind"]=="mongodb"), False)
if not avail:
    print("SKIP mongodb 后端未编译")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
try:
    r0 = post("/api/connect", {"kind":"mongodb","host":"127.0.0.1","port":27017,"database":"uvcat_test"})
except Exception as _e:
    r0 = {"ok": False, "error": str(_e)}
if not r0.get("ok"):
    print(f"  [SKIP] 连接 MongoDB 不可用: {str(r0.get('error',''))[:160]}")
    print("SKIP MongoDB 服务未启动")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
check("R1 后端可用" if "mongodb" == "redis" else "M1 后端可用", True)
check("R2 连接" if "mongodb" == "redis" else "M2 连接", True, r0.get("connection_id"))
CONN = r0.get("connection_id")

# 清理
m('delete items {"name":"uvdb-test"}')
post("/api/query", {"connection_id": CONN, "sql": 'command {"dropDatabase":1}'})

# 插入
r0 = m('insert items {"name":"uvdb-test","age":28,"city":"北京"}')
check("M3 insert", r0["ok"], r0.get("error",""))

m('insert items {"name":"uvdb-test","age":35,"city":"上海"}')
m('insert items {"name":"uvdb-test","age":19,"city":"北京"}')

# 查询
r0 = m('find items {"name":"uvdb-test"}')
check("M4 find", r0["ok"] and len(r0["rows"]) >= 2, f"{len(r0.get('rows',[]))} 文档")
doc = r0["rows"][0][0]
check("M4 中文（IPv4/UTF8）", "北京" in doc or "上海" in doc, doc[:80])

r0 = m('find items {"age":{"$gte":20}}')
check("M5 条件查询", r0["ok"] and len(r0["rows"]) >= 1, f"{len(r0['rows'])} 条")

# count
r0 = m('count items')
check("M6 count", r0["ok"] and "n" in r0["rows"][0][0], r0["rows"][0][0][:60])

# command
r0 = m('command {"ping":1}')
check("M7 command", r0["ok"] and "ok" in r0["rows"][0][0], r0["rows"][0][0][:40])

# 错误
r0 = m('command {"notARealCommand":1}')
check("M8 错误命令", not r0["ok"] or "errmsg" in r0["rows"][0][0].lower(),
      (r0.get("error") or r0["rows"][0][0])[:60])

# 清理
post("/api/query", {"connection_id": CONN, "sql": 'command {"dropDatabase":1}'})

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
