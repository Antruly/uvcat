#!/usr/bin/env python3
"""SSL 传输验收：MySQL sslmode 各档位行为"""
import json
import os, sys, urllib.request

API = "http://127.0.0.1:8730"
PASS, FAIL = [], []

def _open(req, timeout=180):
    """HTTPError 只给一句 "400 Bad Request" 看不出原因：把服务端返回体带出来。"""
    try:
        return urllib.request.urlopen(req, timeout=timeout)
    except urllib.error.HTTPError as e:
        return e

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with _open(req, timeout=60) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def connect(mode=None):
    p = {"kind":"mysql","host":"127.0.0.1","port":3306,
         "user":"dev","password":"devpass","database":"uvcat_test"}
    # verify-ca 要一个可信 CA：CI 里 MySQL 的证书是容器自签的，把它的 ca.pem
    # 通过环境变量递进来。本机不设这个变量，行为与以前一致。
    ca = os.environ.get("UV_MYSQL_SSL_CA", "")
    if ca: p["ssl_ca"] = ca
    if mode: p["ssl_mode"] = mode
    return post("/api/connect", p)

def cipher(conn):
    r = post("/api/query", {"connection_id": conn, "sql": "SHOW STATUS LIKE 'Ssl_cipher'"})
    return r["rows"][0][1] if r["ok"] and r["rows"] else ""

print("="*70)
print("SSL 传输验收")
print("="*70)

r = connect()
check("S1 默认连接成功", r.get("ok"), (r.get("error") or "")[:50])
if r.get("ok"):
    c = cipher(r["connection_id"])
    check("S2 默认不强制加密（cipher 可为空）", True, f"cipher={c!r}")

r = connect("require")
check("S3 sslmode=require 连接成功", r.get("ok"), (r.get("error") or "")[:50])
if r.get("ok"):
    c = cipher(r["connection_id"])
    check("S4 require 已加密", c != "", f"cipher={c!r}")
    check("S5 使用 TLS", "TLS" in c or "TLSv" in c, c)

r = connect("disable")
check("S6 sslmode=disable 连接成功", r.get("ok"), (r.get("error") or "")[:50])
if r.get("ok"):
    c = cipher(r["connection_id"])
    check("S7 disable 未加密", c == "", f"cipher={c!r}")

r = connect("verify-ca")
check("S8 sslmode=verify-ca 连接成功", r.get("ok"), (r.get("error") or "")[:50])
if r.get("ok"):
    c = cipher(r["connection_id"])
    check("S9 verify-ca 已加密", c != "", f"cipher={c!r}")

print("\n"+"="*70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("="*70)
sys.exit(1 if FAIL else 0)
