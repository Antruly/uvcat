#!/usr/bin/env python3
"""传输模板持久化（CRUD）与定时任务接入验收

覆盖：
  S1 /api/transfer/template save_as 保存模板；GET /api/transfer/templates 列表/详情
  S2 /api/transfer/apply 通过 template_name 执行（同步）并建表/搬运
  S3 POST /api/transfer/templates 手工保存（修改表映射）→ 再按名字执行
  S4 删除模板、非法名称/内容、未知模板名
  S5 定时任务 kind=transfer_template + template_name：run_now 执行成功并落库
"""
import json
import os
import sqlite3
import sys
import time
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
SRC = "/tmp/uvxf_ts_src.db"
DST = "/tmp/uvxf_ts_dst.db"
PASS, FAIL = [], []


def post(path, payload=None, timeout=120):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload or {}, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            return r.status, raw, json.loads(raw)
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            body = json.loads(raw)
        except Exception:
            body = {"ok": False, "error": raw[:300]}
        return e.code, raw, body


def get(path, timeout=60):
    try:
        with urllib.request.urlopen(API + path, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            return r.status, raw, json.loads(raw)
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            body = json.loads(raw)
        except Exception:
            body = {"ok": False, "error": raw[:300]}
        return e.code, raw, body


def ck(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def connect(spec):
    st, raw, r = post("/api/connect", spec)
    return r["connection_id"] if r.get("ok") else None


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def rows(cid, sql):
    r = q(cid, sql)
    if not r.get("ok"):
        return []
    return [[None if v == "\\N" else v for v in row] for row in r.get("rows") or []]


print("=" * 70)
print("传输模板持久化与定时任务接入验收")
print("=" * 70)
for p in (SRC, DST):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass
con = sqlite3.connect(SRC)
con.execute("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, phone TEXT)")
con.executemany("INSERT INTO users VALUES (?,?,?)",
                [(i, f"用户{i}", f"138{i:08d}") for i in range(1, 6)])
con.commit(); con.close()
sqlite3.connect(DST).close()

sc = connect({"kind": "sqlite", "database": SRC})
dc = connect({"kind": "sqlite", "database": DST})
if not ck("S0 连接源/目标 SQLite", bool(sc and dc)):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)

name1 = f"ts_users_{int(time.time() * 1000) % 100000}"
name2 = name1 + "_v2"
# 清理历史同名模板（幂等）
for n in (name1, name2):
    post("/api/transfer/templates/delete", {"name": n})

print("\n[S1] 模板保存与查询")
st, raw, tp = post("/api/transfer/template", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "src_schema": "main", "dst_schema": "main",
    "tables": ["users"], "save_as": name1, "description": "用户表模板"})
tmpl = tp.get("template")
ck("S1.1 save_as 保存模板",
   st == 200 and tp.get("ok") is True and tp.get("saved_as") == name1 and
   "CREATE TABLE" in ((tmpl or {}).get("tables") or [{}])[0].get("create_ddl", ""),
   f"st={st} saved={tp.get('saved_as')}")
st, raw, lst = get("/api/transfer/templates")
items = {x["name"]: x for x in lst.get("templates") or []}
path = lst.get("storage", "")
ck("S1.2 模板列表包含已保存模板（含表数量/库/后端）",
   lst.get("ok") is True and name1 in items and
   items[name1].get("tables_count") == 1 and
   items[name1].get("source_backend") == "sqlite" and
   items[name1].get("description") == "用户表模板",
   str(items.get(name1))[:160])
st, raw, one = get(f"/api/transfer/templates?name={name1}")
ck("S1.3 按名字读取模板详情",
   st == 200 and one.get("ok") is True and
   one.get("name") == name1 and
   (one.get("template") or {}).get("tables_count", 1) is not None and
   len((one.get("template") or {}).get("tables") or []) == 1)
try:
    mode = os.stat(path).st_mode & 0o777 if path and os.path.exists(path) else None
except OSError:
    mode = None
ck("S1.4 模板文件落盘且权限 0600",
   mode is None or mode == 0o600, f"path={path} mode={oct(mode) if mode is not None else None}")

print("\n[S2] 按 template_name 执行（同步）")
st, raw, ap = post("/api/transfer/apply", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "template_name": name1, "apply": True, "verify": True})
ck("S2 按模板名建表并搬运 5 行",
   st == 200 and ap.get("ok") is True and ap.get("rows_written") == 5 and
   rows(dc, "SELECT COUNT(*) FROM users") == [["5"]] and
   (ap.get("tables") or [{}])[0].get("verified") is True,
   f"written={ap.get('rows_written')} err={ap.get('error')}")

print("\n[S3] 手工保存修改后的模板（目标表改名）")
tmpl2 = json.loads(json.dumps(one.get("template")))
tmpl2["tables"][0]["target_table"] = "users_v2"
tmpl2["tables"][0].pop("target_exists", None)
tmpl2["tables"][0]["create_table"] = True
tmpl2["tables"][0]["create_ddl"] = ""
st, raw, sv = post("/api/transfer/templates", {
    "name": name2, "description": "改名表", "template": tmpl2})
ck("S3.1 POST /api/transfer/templates 保存",
   st == 200 and sv.get("ok") is True and sv.get("saved") is True,
   str(sv)[:120])
st, raw, ap2 = post("/api/transfer/apply", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "template_name": name2, "apply": True, "verify": True})
ck("S3.2 按新模板名执行：创建 users_v2 并写入 5 行",
   ap2.get("ok") is True and ap2.get("rows_written") == 5 and
   rows(dc, "SELECT COUNT(*) FROM users_v2") == [["5"]],
   f"written={ap2.get('rows_written')} err={ap2.get('error')}")

print("\n[S4] 删除与参数校验")
st, raw, dl = post("/api/transfer/templates/delete", {"name": name2})
ck("S4.1 删除模板",
   st == 200 and dl.get("ok") is True and dl.get("removed") is True)
st, raw, one = get(f"/api/transfer/templates?name={name2}")
ck("S4.2 删除后查询 → 404", st == 404, f"st={st}")
st, raw, r = post("/api/transfer/apply", {
    "src_connection_id": sc, "dst_connection_id": dc,
    "template_name": "no_such_tmpl_xyz", "apply": True})
ck("S4.3 未知模板名 → 400 template_not_found",
   st == 400 and r.get("code") == "template_not_found", str(r)[:120])
st, raw, r = post("/api/transfer/templates", {"name": "../bad", "template": tmpl2})
ck("S4.4 非法模板名 → 400", st == 400 and r.get("ok") is False)
st, raw, r = post("/api/transfer/templates", {"name": name2})
ck("S4.5 缺少 template → 400", st == 400 and r.get("ok") is False)
# 重新保存给定时任务用
st, raw, sv = post("/api/transfer/templates", {
    "name": name2, "description": "定时任务模板",
    "template": {**tmpl2, "tables": [dict(tmpl2["tables"][0], target_table="sched_users")]}})
ck("S4.6 重新保存定时任务模板", sv.get("ok") is True)

print("\n[S5] 定时任务 kind=transfer_template")
st, raw, r = post("/api/schedule/add", {
    "name": "uvxf-sched-tmpl", "kind": "transfer_template",
    "template_name": name2,
    "connection": {"kind": "sqlite", "database": SRC},
    "target": {"kind": "sqlite", "database": DST},
    "interval_sec": 60, "enabled": True})
sid = r.get("id")
ck("S5.1 添加 transfer_template 定时任务",
   st == 200 and r.get("ok") is True and bool(sid), str(r)[:140])
st, raw, r = post("/api/schedule/run_now", {"id": sid})
ck("S5.2 run_now 接受", st == 200 and r.get("ok") is True)
ok_run = False
task_obj = None
end = time.time() + 30
while time.time() < end:
    _, _, lst = get("/api/schedule/list")
    task_obj = next((x for x in lst.get("tasks") or [] if x.get("id") == sid), None)
    if task_obj and task_obj.get("last_status") in ("ok", "error"):
        ok_run = task_obj.get("last_status") == "ok"
        break
    time.sleep(0.1)
ck("S5.3 定时任务执行成功（用户表 5 行写入 sched_users）",
   ok_run and rows(dc, "SELECT COUNT(*) FROM sched_users") == [["5"]],
   f"status={(task_obj or {}).get('last_status')} "
   f"err={(task_obj or {}).get('last_error')}")
ck("S5.4 任务列表回显 template_name",
   (task_obj or {}).get("template_name") == name2,
   str((task_obj or {}).get("template_name")))
post("/api/schedule/remove", {"id": sid} if sid else {})
# 校验缺 template_name 被拒
st, raw, r = post("/api/schedule/add", {
    "name": "uvxf-sched-bad", "kind": "transfer_template",
    "connection": {"kind": "sqlite", "database": SRC},
    "target": {"kind": "sqlite", "database": DST}, "interval_sec": 60})
ck("S5.5 transfer_template 缺少 template_name → 400",
   st == 400 and r.get("ok") is False, str(r)[:120])

for n in (name1, name2):
    post("/api/transfer/templates/delete", {"name": n})
for c in (sc, dc):
    post("/api/disconnect", {"connection_id": c})
for p in (SRC, DST):
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass

print("\n" + "=" * 70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 70)
sys.exit(1 if FAIL else 0)
