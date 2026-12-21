#!/usr/bin/env python3
"""数据模型（Model）逆向/正向工程与持久化验收

接口：
  GET  /api/models?name=              POST /api/models {name, model}
  POST /api/models/delete {name}
  POST /api/models/reverse {connection_id, schema, name?}
  POST /api/models/forward {connection_id, schema?, name? | model, preview?:true}

覆盖：MySQL 逆向工程（表/列/主键/索引/外键）、模型保存/列表/取回/覆盖/删除、
models.json 0600、正向 DDL 预览与执行（重建表/索引/外键）、参数校验、
SQLite unsupported。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import urllib.error
import urllib.request
from pathlib import Path

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_model_test.db"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"]]
from lib.uvcat_test_env import managed_data_dir
MODEL_FILE = str(managed_data_dir(Path(__file__).resolve().parent.parent / "build" / "data") / "models.json")
MODEL_NAME = "uv-model-test"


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


def models(name=None):
    from urllib.parse import quote
    return get("/api/models" + (("?name=" + quote(name)) if name else ""))


def teardown(cid, drops):
    if cid:
        for sql in drops:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("数据模型（Model）逆向/正向与持久化验收")
print("=" * 66)

# 清理旧模型
for m in models()[2].get("items", []):
    if m.get("name", "").startswith("uv-model-"):
        post("/api/models/delete", {"name": m["name"]})

st, raw, mc = post("/api/connect", MYSQL)
if not check("M0 连接 MySQL", mc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
S = "uvcat_test"
PARENT, CHILD = "uv_model_parent", "uv_model_child"
for sql in [
    f"DROP TABLE IF EXISTS {S}.{CHILD}",
    f"DROP TABLE IF EXISTS {S}.{PARENT}",
    f"CREATE TABLE {S}.{PARENT} (id INT PRIMARY KEY, "
    f"code VARCHAR(16) NOT NULL UNIQUE, note VARCHAR(32) DEFAULT 'n')",
    f"CREATE TABLE {S}.{CHILD} (id INT PRIMARY KEY, parent_id INT NULL, "
    f"label VARCHAR(32), CONSTRAINT fk_model_child FOREIGN KEY (parent_id) "
    f"REFERENCES {PARENT}(id) ON DELETE CASCADE)",
    f"CREATE INDEX idx_child_label ON {S}.{CHILD} (label)",
]:
    q(cid, sql)

# 逆向工程
st, raw, r = post("/api/models/reverse", {
    "connection_id": cid, "schema": S})
model_all = r.get("model")
tables = {t["name"]: t for t in (model_all or {}).get("tables", [])}
check("M1 reverse 返回 tables（含 parent/child，过滤非视图）",
      st == 200 and r.get("ok") is True and
      PARENT in tables and CHILD in tables, raw[:260])
# 仅保留本次测试的两张表作为要保存/正向的模型（uvcat_test 里还有其它表）
model = {"schema": S, "tables": [tables[PARENT], tables[CHILD]]} if (PARENT in tables and CHILD in tables) else {}
ct = tables.get(CHILD, {})
pcols = [c.get("name") for c in ct.get("columns", [])]
fks = ct.get("foreign_keys", [])
idxs = ct.get("indexes", [])
check("M1 child 列/主键",
      pcols == ["id", "parent_id", "label"] and
      ct.get("primary_key") == ["id"], str(ct)[:260])
check("M1 child 外键聚合（fk_model_child parent_id→parent(id) CASCADE）",
      any(f.get("name") == "fk_model_child" and
          f.get("columns") == ["parent_id"] and
          f.get("ref_table") == PARENT and
          f.get("ref_columns") == ["id"] and
          str(f.get("on_delete", "")).upper() == "CASCADE" for f in fks),
      str(fks)[:300])
check("M1 child 二级索引 idx_child_label",
      any(i.get("name") == "idx_child_label" and
          i.get("columns") == ["label"] and i.get("unique") is False
          for i in idxs), str(idxs)[:260])
pt = tables.get(PARENT, {})
check("M1 parent code 列 NOT NULL 且唯一索引保留",
      any(c.get("name") == "code" and c.get("nullable") is False for c in pt.get("columns", [])) and
      any(i.get("columns") == ["code"] and i.get("unique") is True
          for i in pt.get("indexes", [])), str(pt.get("indexes", []))[:240])

# 保存 / 列表 / 取回 / 覆盖
st, raw, r = post("/api/models", {"name": MODEL_NAME, "model": model})
check("M2 保存模型 ok", st == 200 and r.get("ok") is True, raw[:200])
st, raw, r = models(MODEL_NAME)
names = [t.get("name") for t in
         r.get("item", {}).get("model", {}).get("tables", [])]
check("M2 GET models?name 取回模型（含 parent/child）",
      st == 200 and r.get("ok") is True and
      PARENT in names and CHILD in names, raw[:240])
lst = models()[2].get("items", [])
check("M2 models 列表包含", any(x.get("name") == MODEL_NAME for x in lst),
      str([x.get("name") for x in lst])[:200])
if os.path.exists(MODEL_FILE):
    mode = os.stat(MODEL_FILE).st_mode & 0o777
    check("M2 models.json 权限 0600", mode == 0o600, oct(mode))
else:
    check("M2 models.json 存在", False, MODEL_FILE)

# 正向 DDL 预览
st, raw, r = post("/api/models/forward", {
    "connection_id": cid, "name": MODEL_NAME, "preview": True})
sqls = r.get("sql", [])
joined = "\n".join(sqls)
check("M3 forward preview 生成建表/索引/外键 SQL",
      st == 200 and r.get("ok") is True and
      any("CREATE TABLE" in s and PARENT in s for s in sqls) and
      any("CREATE TABLE" in s and CHILD in s for s in sqls) and
      any("CREATE INDEX" in s and "idx_child_label" in s for s in sqls) and
      any("ADD CONSTRAINT" in s and "fk_model_child" in s for s in sqls),
      joined[:360])
cnt = q(cid, f"SELECT COUNT(*) FROM information_schema.TABLES "
             f"WHERE TABLE_SCHEMA='{S}' AND TABLE_NAME='{CHILD}'").get("rows")
check("M3 preview 不执行（表仍在）", cnt == [["1"]], str(cnt))

# 正向执行：先删掉原表，再 forward apply 重建
q(cid, f"DROP TABLE {S}.{CHILD}")
q(cid, f"DROP TABLE {S}.{PARENT}")
st, raw, r = post("/api/models/forward", {
    "connection_id": cid, "name": MODEL_NAME})
check("M4 forward 执行 ok 且 SQL 列表完整",
      st == 200 and r.get("ok") is True and len(r.get("sql", [])) >= 4,
      raw[:300])
cols = [c.get("name") for c in
        get(f"/api/meta/columns?connection_id={cid}&schema={S}&table={CHILD}")[2]
        .get("columns", [])]
fks = get(f"/api/meta/foreign_keys?connection_id={cid}&schema={S}&table={CHILD}")[2]
idxs = get(f"/api/meta/indexes?connection_id={cid}&schema={S}&table={CHILD}")[2]
idx_names = [x.get("name") for x in idxs.get("indexes", [])]
fk_names = [x.get("name") for x in fks.get("foreign_keys", [])]
check("M4 重建后列/外键/索引齐全",
      cols == ["id", "parent_id", "label"] and
      "fk_model_child" in fk_names and "idx_child_label" in idx_names,
      str(cols) + " " + str(fk_names) + " " + str(idx_names))

# 校验
st, raw, _ = post("/api/models", {"name": " ", "model": {}})
check("M5 空 name → 400", st == 400, raw[:160])
st, raw, _ = post("/api/models", {"name": "uv-model-x", "model": [1]})
check("M5 model 非对象 → 400", st == 400, raw[:160])
st, raw, _ = models("no-such-model")
check("M5 GET 不存在模型 → 404", st == 404, raw[:160])
st, raw, r = post("/api/models/forward", {
    "connection_id": cid, "name": "no-such-model", "preview": True})
check("M5 forward 模型不存在 → 404",
      st == 404 and r.get("code") == "model_not_found", raw[:200])

sc = post("/api/connect", SQLITE)[2]
if sc.get("ok"):
    st, raw, r = post("/api/models/forward", {
        "connection_id": sc["connection_id"],
        "model": {"tables": []}, "preview": True})
    check("M5 SQLite forward → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": sc["connection_id"]})

st, raw, r = post("/api/models/delete", {"name": MODEL_NAME})
check("M6 删除模型 removed=true",
      st == 200 and r.get("removed") is True, raw[:180])
st, raw, r = post("/api/models/delete", {"name": MODEL_NAME})
check("M6 再删 removed=false", st == 200 and r.get("removed") is False, raw[:180])

teardown(cid, [f"DROP TABLE IF EXISTS {S}.{CHILD}",
               f"DROP TABLE IF EXISTS {S}.{PARENT}"])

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
