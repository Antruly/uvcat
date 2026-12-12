#!/usr/bin/env python3
"""uvcat `.uvb` 备份读写验收（`.uvb` 与 `.nb3` 同构，`.nb3` 兼容读取）

对外产物是 `.uvb`；读取按内容判断，现成的 `.nb3` 样本也必须能读。
"""
import json, os, sys, urllib.request, tarfile, gzip
from pathlib import Path

API = "http://127.0.0.1:8730"
ROOT = Path(__file__).resolve().parent.parent
OUT = str(ROOT / "data" / "test.uvb")
# 真实的 `.nb3` 样本（参考实现自己生成），保持原后缀、不改名：
# 用来证明读取按内容判断，而不是按扩展名。
LEGACY = str(ROOT / "tests" / "fixtures" / "compat" / "legacy_mysql.nb3")
PASS, FAIL = [], []

def _open(req, timeout=180):
    """HTTPError 只给一句 "400 Bad Request" 看不出原因：把服务端返回体带出来。"""
    try:
        return urllib.request.urlopen(req, timeout=timeout)
    except urllib.error.HTTPError as e:
        return e

def post(path, payload, timeout=120):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    with _open(req, timeout=timeout) as r:
        return json.loads(r.read())

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

print("=" * 66)
print("uvcat .uvb 读写验收")
print("=" * 66)

# 连接 nb3_routines（含存储过程/函数/触发器/事件）；库名是测试数据名，与产物后缀无关
r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":"devpass",
                          "database":"nb3_routines"})
CONN = r["connection_id"]
check("连接", r.get("ok") is True, CONN)

print("\n[U] uvb 写入")
if os.path.exists(OUT):
    os.remove(OUT)
r = post("/api/backup/uvb/write", {
    "connection_id": CONN, "schema": "nb3_routines", "output_path": OUT})
check("U1 生成 uvb", r["ok"], f"objects={r['objects']} rows={r['rows']}")
check("U1 响应 format=uvb", r.get("format") == "uvb", str(r.get("format")))
check("U1 文件存在", os.path.exists(OUT), f"{r['bytes']} 字节")
check("U1 后缀 .uvb", OUT.endswith(".uvb"), OUT)
check("U1 无警告", r["warnings"] == [], str(r["warnings"]))

# 默认路径（不给 output_path）也必须落在 .uvb
r = post("/api/backup/uvb/write", {
    "connection_id": CONN, "schema": "nb3_routines"})
check("U1 默认路径 .uvb", r["ok"] and r["output_path"].endswith(".uvb"),
      r.get("output_path", ""))
check("U1 响应 path 与 output_path 一致",
      r.get("path") == r.get("output_path"), str(r.get("path")))

# 结构校验：必须是合法 tar
try:
    t = tarfile.open(OUT)
    names = t.getnames()
    check("U2 是合法 tar", True, f"{len(names)} 个成员")
    check("U2 含 meta.json", "meta.json" in names)
except Exception as e:
    check("U2 是合法 tar", False, str(e))
    names = []

# meta 结构
meta = json.loads(t.extractfile("meta.json").read().decode())
check("U3 MetaVersion", meta["MetaVersion"] == "30101", meta["MetaVersion"])
check("U3 DatabaseType", meta["DatabaseType"] == "MYSQL")
check("U3 Schema", meta["Schema"] == "nb3_routines")
check("U3 Encryption None", meta["Encryption"] == "None")

types = {o["Type"] for o in meta["Objects"]}
check("U4 含 Table", "Table" in types)
check("U4 含 Procedure", "Procedure" in types, str(types))
check("U4 含 Function", "Function" in types)
check("U4 含 Event", "Event" in types)

# 触发器在表的 TriggerDDL 里
trig_found = False
for n in names:
    if n.endswith(".meta.json.gz"):
        d = json.loads(gzip.decompress(t.extractfile(n).read()).decode())
        if d.get("Type") == "Table" and d.get("TriggerDDL"):
            trig_found = len(d["TriggerDDL"]) >= 2
check("U5 触发器嵌入表 meta", trig_found)

# 数据记录分隔符（RS + LF，末行无分隔）
data_ok = False
nlines_ok = False
for n in names:
    if n.endswith(".data.00000.sql.gz"):
        raw = gzip.decompress(t.extractfile(n).read())
        data_ok = b"\x1e\n" in raw
        nlines_ok = not raw.endswith(b"\x1e\n")
        break
check("U6 记录分隔符 RS+LF", data_ok)
check("U6 末行无分隔符", nlines_ok)

# SHA1 校验
r = post("/api/backup/uvb/verify", {"path": OUT})
check("U7 SHA1 校验", r["ok"] and r["failures"] == [], str(r["failures"]))
check("U7 响应 format=uvb", r.get("format") == "uvb", str(r.get("format")))

print("\n[U] uvb 读取")
r = post("/api/backup/uvb/read", {"path": OUT})
check("U8 读取元数据", r["ok"] and len(r["objects"]) == 6,
      f"{len(r.get('objects',[]))} 对象")
check("U8 响应 format=uvb", r.get("format") == "uvb", str(r.get("format")))
names_r = {o["name"] for o in r["objects"]}
check("U8 对象清单", names_r == {"t1","fn_square","fn_concat_zh",
                                 "proc_add","proc_list","ev_cleanup"},
      str(sorted(names_r)))

r = post("/api/backup/uvb/data", {"path": OUT, "name": "t1"})
check("U9 读取表数据", r["ok"] and len(r["rows"]) == 6, f"{len(r.get('rows',[]))} 行")
check("U9 字段正确", r["fields"] == ["id","v"], str(r.get("fields")))
check("U9 响应 format=uvb", r.get("format") == "uvb", str(r.get("format")))

print("\n[U] 兼容读取 .nb3 / 旧路由别名")
r = post("/api/backup/uvb/read", {"path": LEGACY})
compat_ok = r["ok"] and len(r.get("objects", [])) == 4
check("兼容读取 .nb3", compat_ok, f"{len(r.get('objects',[]))} 对象")
if compat_ok:
    print("PASS 兼容读取 .nb3")
legacy_names = {o["name"] for o in r.get("objects", [])}
check("兼容 .nb3 对象清单",
      legacy_names == {"orders", "tmp_t", "users", "v_active_users"},
      str(sorted(legacy_names)))
r = post("/api/backup/uvb/data", {"path": LEGACY, "name": "users"})
check("兼容 .nb3 读取数据", r["ok"] and len(r.get("rows", [])) == 3,
      f"{len(r.get('rows',[]))} 行")

LEGACY_OUT = str(ROOT / "data" / "test_legacy_alias.uvb")
if os.path.exists(LEGACY_OUT):
    os.remove(LEGACY_OUT)
r = post("/api/backup/nb3/write", {
    "connection_id": CONN, "schema": "nb3_routines", "output_path": LEGACY_OUT})
check("旧路由 /nb3/write 仍可用", r["ok"], f"objects={r.get('objects')}")
check("旧路由响应 format=uvb", r.get("format") == "uvb", str(r.get("format")))

print("\n[U] 编码兼容")
r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":"devpass",
                          "database":"nb3_encodings"})
CONN2 = r["connection_id"]
OUT2 = str(ROOT / "data" / "test_enc.uvb")
if os.path.exists(OUT2): os.remove(OUT2)
r = post("/api/backup/uvb/write", {
    "connection_id": CONN2, "schema": "nb3_encodings", "output_path": OUT2})
check("U10 多字符集备份", r["ok"] and r["objects"] == 4, f"{r.get('objects')} 表")

r = post("/api/backup/uvb/data", {"path": OUT2, "name": "enc_utf8mb4"})
check("U10 Unicode 数据", r["ok"] and len(r["rows"]) == 12)
joined = " ".join(r["rows"])
check("U10 中文完整", "中文简体" in joined)
check("U10 emoji 完整", "😀" in joined)
check("U10 阿拉伯语完整", "العربية" in joined)
check("U10 泰语完整", "ไทย" in joined)

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败:")
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
