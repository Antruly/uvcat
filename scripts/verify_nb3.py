#!/usr/bin/env python3
"""uvcat nb3 备份读写验收（参考实现 兼容）"""
import json, os, sys, urllib.request, tarfile, gzip, io
from pathlib import Path

API = "http://127.0.0.1:8730"
OUT = str(Path(__file__).resolve().parent.parent / "data" / "test.nb3")
PASS, FAIL = [], []

def post(path, payload, timeout=120):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read())

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

print("=" * 66)
print("uvcat nb3 读写验收")
print("=" * 66)

# 连接 nb3_routines（含存储过程/函数/触发器/事件）
r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":"devpass",
                          "database":"nb3_routines"})
CONN = r["connection_id"]
check("连接", r.get("ok") is True, CONN)

print("\n[N] nb3 写入")
if os.path.exists(OUT):
    os.remove(OUT)
r = post("/api/backup/nb3/write", {
    "connection_id": CONN, "schema": "nb3_routines", "output_path": OUT})
check("N1 生成 nb3", r["ok"], f"objects={r['objects']} rows={r['rows']}")
check("N1 文件存在", os.path.exists(OUT), f"{r['bytes']} 字节")
check("N1 无警告", r["warnings"] == [], str(r["warnings"]))

# 结构校验：必须是合法 tar
try:
    t = tarfile.open(OUT)
    names = t.getnames()
    check("N2 是合法 tar", True, f"{len(names)} 个成员")
    check("N2 含 meta.json", "meta.json" in names)
except Exception as e:
    check("N2 是合法 tar", False, str(e))
    names = []

# meta 结构
meta = json.loads(t.extractfile("meta.json").read().decode())
check("N3 MetaVersion", meta["MetaVersion"] == "30101", meta["MetaVersion"])
check("N3 DatabaseType", meta["DatabaseType"] == "MYSQL")
check("N3 Schema", meta["Schema"] == "nb3_routines")
check("N3 Encryption None", meta["Encryption"] == "None")

types = {o["Type"] for o in meta["Objects"]}
check("N4 含 Table", "Table" in types)
check("N4 含 Procedure", "Procedure" in types, str(types))
check("N4 含 Function", "Function" in types)
check("N4 含 Event", "Event" in types)

# 触发器在表的 TriggerDDL 里
trig_found = False
for n in names:
    if n.endswith(".meta.json.gz"):
        d = json.loads(gzip.decompress(t.extractfile(n).read()).decode())
        if d.get("Type") == "Table" and d.get("TriggerDDL"):
            trig_found = len(d["TriggerDDL"]) >= 2
check("N5 触发器嵌入表 meta", trig_found)

# 数据记录分隔符（RS + LF，末行无分隔）
data_ok = False
nlines_ok = False
for n in names:
    if n.endswith(".data.00000.sql.gz"):
        raw = gzip.decompress(t.extractfile(n).read())
        data_ok = b"\x1e\n" in raw
        nlines_ok = not raw.endswith(b"\x1e\n")
        break
check("N6 记录分隔符 RS+LF", data_ok)
check("N6 末行无分隔符", nlines_ok)

# SHA1 校验
r = post("/api/backup/nb3/verify", {"path": OUT})
check("N7 SHA1 校验", r["ok"] and r["failures"] == [], str(r["failures"]))

print("\n[N] nb3 读取")
r = post("/api/backup/nb3/read", {"path": OUT})
check("N8 读取元数据", r["ok"] and len(r["objects"]) == 6,
      f"{len(r.get('objects',[]))} 对象")
names_r = {o["name"] for o in r["objects"]}
check("N8 对象清单", names_r == {"t1","fn_square","fn_concat_zh",
                                 "proc_add","proc_list","ev_cleanup"},
      str(sorted(names_r)))

r = post("/api/backup/nb3/data", {"path": OUT, "name": "t1"})
check("N9 读取表数据", r["ok"] and len(r["rows"]) == 6, f"{len(r.get('rows',[]))} 行")
check("N9 字段正确", r["fields"] == ["id","v"], str(r.get("fields")))

print("\n[N] 编码兼容")
r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":"devpass",
                          "database":"nb3_encodings"})
CONN2 = r["connection_id"]
OUT2 = str(Path(__file__).resolve().parent.parent / "data" / "test_enc.nb3")
if os.path.exists(OUT2): os.remove(OUT2)
r = post("/api/backup/nb3/write", {
    "connection_id": CONN2, "schema": "nb3_encodings", "output_path": OUT2})
check("N10 多字符集备份", r["ok"] and r["objects"] == 4, f"{r.get('objects')} 表")

r = post("/api/backup/nb3/data", {"path": OUT2, "name": "enc_utf8mb4"})
check("N10 Unicode 数据", r["ok"] and len(r["rows"]) == 12)
joined = " ".join(r["rows"])
check("N10 中文完整", "中文简体" in joined)
check("N10 emoji 完整", "😀" in joined)
check("N10 阿拉伯语完整", "العربية" in joined)
check("N10 泰语完整", "ไทย" in joined)

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败:")
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
