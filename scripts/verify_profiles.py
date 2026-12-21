#!/usr/bin/env python3
"""脱敏 / 数据生成 Profile 持久化验收

覆盖：
  GET  /api/profiles?kind=&name=        列表 / 取单条
  POST /api/profiles {kind,name,spec}   新建或覆盖
  POST /api/profiles/delete {kind,name} 删除
  /api/mask/table + "profile":"name"    读取脱敏 profile 并复用（请求字段覆盖）
  /api/generate/table + "profile"       读取生成 profile 并复用
  profiles.json 0600；校验：kind/name/spec、未知 profile。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import time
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
PROF_FILE = str(managed_data_dir(Path(__file__).resolve().parent.parent / "build" / "data") / "profiles.json")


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


def rows(cid, sql):
    r = q(cid, sql)
    return r.get("rows") if r.get("ok") else None


def profiles(path="", **params):
    if path:
        params["name"] = path
    qs = urllib.parse.urlencode(params) if params else ""
    return get("/api/profiles" + ("?" + qs if qs else ""))


print("=" * 66)
print("脱敏 / 数据生成 Profile 持久化验收")
print("=" * 66)

# 清理旧测试 profile
for p in list((profiles()[2].get("profiles") or [])):
    if p.get("name", "").startswith("uv-prof-"):
        post("/api/profiles/delete", {"kind": p["kind"], "name": p["name"]})

MASK_PROF = "uv-prof-mask"
GEN_PROF = "uv-prof-gen"

# ---------- CRUD ----------
print("\n[P] Profiles CRUD")
mask_spec = {
    "schema": "uvcat_test", "table": "uv_prof_t", "dry_run": False,
    "columns": [{"name": "name", "technique": "hashing",
                 "algorithm": "sha256"}],
}
st, raw, r = post("/api/profiles", {"kind": "mask", "name": MASK_PROF,
                                    "spec": mask_spec})
check("P1 保存 mask profile ok",
      st == 200 and r.get("ok") is True and r.get("kind") == "mask", raw[:200])
st, raw, r = profiles(kind="mask")
hit = [p for p in r.get("profiles", []) if p.get("name") == MASK_PROF]
check("P1 GET kind=mask 列表含 profile 且 spec 一致",
      r.get("ok") is True and len(hit) == 1 and hit[0].get("spec") == mask_spec,
      raw[:260])
st, raw, r = profiles(name=MASK_PROF, kind="mask")
check("P1 GET kind+name 单条",
      st == 200 and r.get("profile", {}).get("name") == MASK_PROF and
      r.get("profile", {}).get("spec") == mask_spec, raw[:240])
if os.path.exists(PROF_FILE):
    mode = os.stat(PROF_FILE).st_mode & 0o777
    check("P1 profiles.json 权限 0600", mode == 0o600, oct(mode))
else:
    check("P1 profiles.json 存在", False, PROF_FILE)

# upsert 覆盖
mask_spec2 = dict(mask_spec)
mask_spec2["columns"] = [{"name": "name", "technique": "hashing",
                          "algorithm": "md5", "length": 8}]
st, raw, r = post("/api/profiles", {"kind": "mask", "name": MASK_PROF,
                                    "spec": mask_spec2})
st2, raw2, r2 = profiles(name=MASK_PROF, kind="mask")
lst = [p for p in profiles()[2].get("profiles", [])
       if p.get("name") == MASK_PROF and p.get("kind") == "mask"]
check("P2 覆盖同名 profile 只保留一条",
      r2.get("ok") is True and len(lst) == 1 and
      lst[0].get("spec", {}).get("columns", [{}])[0].get("algorithm") == "md5",
      raw2[:240])

gen_spec = {
    "schema": "uvcat_test", "table": "uv_prof_gen", "rows": 3, "seed": 42,
    "columns": [
        {"name": "id", "generator": "sequence"},
        {"name": "name", "generator": "name"},
        {"name": "email", "generator": "email"},
    ],
}
st, raw, r = post("/api/profiles", {"kind": "generate", "name": GEN_PROF,
                                    "spec": gen_spec})
check("P3 保存 generate profile ok", r.get("ok") is True, raw[:200])
allp = profiles()[2].get("profiles", [])
check("P3 kind 过滤生效（generate 列表只有 generate）",
      profiles(kind="generate")[2].get("profiles") and
      all(p.get("kind") == "generate"
          for p in profiles(kind="generate")[2]["profiles"]) and
      len([p for p in allp if p.get("name") == GEN_PROF]) == 1,
      str(len(allp)))

# 校验
for label, payload, status in [
    ("未知 kind", {"kind": "bogus", "name": "x", "spec": {}}, 400),
    ("空 name", {"kind": "mask", "name": " ", "spec": {}}, 400),
    ("spec 非对象", {"kind": "mask", "name": "x", "spec": [1]}, 400),
    ("缺 spec", {"kind": "mask", "name": "x"}, 400),
]:
    st, raw, _ = post("/api/profiles", payload)
    check(f"P4 {label} → {status}", st == status, raw[:160])
st, raw, _ = profiles(kind="bogus")
check("P4 GET 非法 kind → 400", st == 400, raw[:160])
st, raw, r = profiles(name="no-such-prof", kind="mask")
check("P4 GET 不存在 profile → 404", st == 404, raw[:160])
st, raw, r = post("/api/profiles/delete", {"kind": "mask", "name": "no-such"})
check("P4 删除不存在 → removed=false",
      st == 200 and r.get("removed") is False, raw[:160])

# ---------- 应用 Profile ----------
print("\n[A] mask/table 与 generate/table 复用 profile")
st, raw, mc = post("/api/connect", MYSQL)
check("A0 连接 MySQL", mc.get("ok") is True, raw[:160])
cid = mc["connection_id"]
for sql in [
    "DROP TABLE IF EXISTS uvcat_test.uv_prof_t",
    "CREATE TABLE uvcat_test.uv_prof_t (id INT PRIMARY KEY, name VARCHAR(64))",
    "INSERT INTO uvcat_test.uv_prof_t VALUES (1, 'Alice'), (2, 'Bob'), (3, 'Carol')",
    "DROP TABLE IF EXISTS uvcat_test.uv_prof_gen",
    "CREATE TABLE uvcat_test.uv_prof_gen (id INT PRIMARY KEY, name VARCHAR(64), email VARCHAR(128))",
]:
    q(cid, sql)

# 用最新 mask_spec2（md5 8位）先 dry_run 覆盖测试
st, raw, r = post("/api/mask/table",
                  {"connection_id": cid, "profile": MASK_PROF, "dry_run": True})
check("A1 mask/table 复用 profile 且请求字段 dry_run 覆盖",
      st == 200 and r.get("ok") is True and r.get("dry_run") is True and
      r.get("rows_updated") == 0 and r.get("rows_scanned") == 3,
      raw[:260])
st, raw, r = post("/api/mask/table",
                  {"connection_id": cid, "profile": MASK_PROF})
rows_now = rows(cid, "SELECT name FROM uvcat_test.uv_prof_t ORDER BY id")
check("A1 mask/table profile 实际执行（name 变成 8 位 md5）",
      st == 200 and r.get("ok") is True and r.get("rows_updated") == 3 and
      all(x and len(x[0]) == 8 for x in rows_now) and
      rows_now != [["Alice"], ["Bob"], ["Carol"]],
      raw[:240] + " " + str(rows_now))

st, raw, r = post("/api/generate/table",
                  {"connection_id": cid, "profile": GEN_PROF, "truncate": True})
cnt = rows(cid, "SELECT COUNT(*) FROM uvcat_test.uv_prof_gen")[0][0]
check("A2 generate/table 复用 profile（truncate + rows=3）",
      st == 200 and r.get("ok") is True and r.get("rows_inserted") == 3 and
      cnt == "3", raw[:240] + " cnt=" + str(cnt))

st, raw, r = post("/api/mask/table",
                  {"connection_id": cid, "profile": "no-such-profile"})
check("A3 mask 未知 profile → 404",
      st == 404 and r.get("code") == "profile_not_found", raw[:200])
st, raw, r = post("/api/generate/table",
                  {"connection_id": cid, "profile": "no-such-profile"})
check("A3 generate 未知 profile → 404",
      st == 404 and r.get("code") == "profile_not_found", raw[:200])

# ---------- 删除 ----------
print("\n[D] 删除 profile")
st, raw, r = post("/api/profiles/delete", {"kind": "mask", "name": MASK_PROF})
check("D1 删除 mask profile removed=true",
      st == 200 and r.get("ok") is True and r.get("removed") is True, raw[:200])
st, raw, r = post("/api/profiles/delete", {"kind": "mask", "name": MASK_PROF})
check("D1 再删 removed=false",
      st == 200 and r.get("removed") is False, raw[:200])
rem = profiles()[2].get("profiles", [])
check("D1 列表只剩 generate profile",
      not any(p.get("kind") == "mask" for p in rem) and
      any(p.get("name") == GEN_PROF for p in rem), str([p.get("name") for p in rem]))

for p in list(profiles()[2].get("profiles", [])):
    if p.get("name", "").startswith("uv-prof-"):
        post("/api/profiles/delete", {"kind": p["kind"], "name": p["name"]})
for sql in ["DROP TABLE IF EXISTS uvcat_test.uv_prof_t",
            "DROP TABLE IF EXISTS uvcat_test.uv_prof_gen"]:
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
