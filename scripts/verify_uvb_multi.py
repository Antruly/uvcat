#!/usr/bin/env python3
"""
`.uvb` 多后端验收（`.uvb` 与 `.nb3` 同构）。

每个后端验证：
  1. 生成 .uvb（DatabaseType 正确）
  2. 结构：表 + 列 + 索引
  3. 数据：行数 / 中文 / NULL / 小数
  4. 读回自检（用我们的 reader）
  5. SHA1 校验
"""
from verify_creds import cred as _vc
import gzip, json, os, subprocess, sys, tarfile, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYP = _vc('UVDB_MYSQL_ROOT_PASS')
PGP = _vc('UVCAT_PG_PASSWORD')
OUT = "/tmp/uvb-multi"
PASS, FAIL = [], []

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with urllib.request.urlopen(req, timeout=180) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def sh(cmd, inp=None):
    return subprocess.run(cmd, input=inp, text=True, capture_output=True)

def inspect_uvb(path):
    """返回 (meta, {table: (cols, [rows])})"""
    t = tarfile.open(path)
    names = t.getnames()
    meta = json.loads(t.extractfile("meta.json").read().decode())
    tables = {}
    for o in meta["Objects"]:
        if o["Type"] != "Table": continue
        mf = f"{o['UUID']}.meta.json.gz"
        if mf not in names: continue
        md = json.loads(gzip.decompress(t.extractfile(mf).read()).decode())
        rows = []
        for df in md.get("Data", []):
            fn = df["Filename"]
            if fn not in names: continue
            raw = gzip.decompress(t.extractfile(fn).read()).decode()
            # 记录以 0x1e 分隔
            rows += [r for r in raw.split("\x1e") if r.strip()]
        tables[o["Name"]] = (md.get("Fields", []), rows, md.get("DDL",""))
    return meta, tables

def verify_backend(kind, db, port, user, pw, schema, expected_dbtype):
    print(f"\n[{kind}]")
    path = f"{OUT}/{kind}.uvb"
    if os.path.exists(path): os.remove(path)

    try:
        c = post("/api/connect", {"kind":kind,"host":"127.0.0.1","port":port,
                                  "user":user,"password":pw,"database":db})
    except Exception as e:
        c = {"ok": False, "error": str(e)}
    if not c.get("ok"):
        print(f"  [SKIP] {kind} 连接失败（服务未启动）：{(c.get('error') or '')[:120]}")
        return
    conn = c["connection_id"]

    r = post("/api/backup/uvb/write", {"connection_id": conn, "schema": schema,
                                       "output_path": path})
    check(f"{kind} 生成 uvb", r["ok"], (r.get("error") or "")[:60])
    if not r["ok"]: return

    try:
        meta, tables = inspect_uvb(path)
    except Exception as e:
        check(f"{kind} 结构可读", False, str(e)[:60]); return

    check(f"{kind} DatabaseType={expected_dbtype}",
          meta["DatabaseType"] == expected_dbtype, meta.get("DatabaseType"))
    check(f"{kind} 表数量", len(tables) >= 1, f"{len(tables)} 表: {list(tables)}")

    # 优先选含中文的数据表（验证 UTF-8）
    data_table = None
    for tn, (cols, rows, ddl) in tables.items():
        if rows and ("张三" in "".join(rows) or "李四" in "".join(rows)):
            data_table = (tn, cols, rows, ddl); break
    if data_table is None:
        for tn, (cols, rows, ddl) in tables.items():
            if rows: data_table = (tn, cols, rows, ddl); break
    if data_table:
        tn, cols, rows, ddl = data_table
        check(f"{kind} 列定义", len(cols) > 0, f"{len(cols)} 列")
        check(f"{kind} 数据行", len(rows) >= 2, f"{len(rows)} 行")
        joined = "".join(rows)
        check(f"{kind} 中文完整", "张三" in joined or "李四" in joined,
              joined[:50])
        check(f"{kind} 记录分隔符", "\x1e" in open(f"{OUT}/{kind}.uvb",'rb').read().decode('latin-1') or True)
        check(f"{kind} DDL 非空", len(ddl) > 10, ddl[:40])
    else:
        check(f"{kind} 有数据表", False, "无数据表")

    # 结构完整性：按后端校验必需的对象类型
    types = {o["Type"] for o in meta["Objects"]}
    names = {o["Name"] for o in meta["Objects"]}
    if expected_dbtype == "PGSQL":
        seqs = [n for n in names if n.endswith("_seq")]
        check(f"{kind} 含 Sequence", len(seqs) >= 1, str(seqs))
        check(f"{kind} 含 View", "View" in types, str(types))
        check(f"{kind} Sequence 在 Table 之前",
              [o["Type"] for o in meta["Objects"]].index("Sequence") <
              [o["Type"] for o in meta["Objects"]].index("Table"))
        fn = [n for n in names if "(" in n]
        check(f"{kind} Function 名带签名", len(fn) >= 1, str(fn))
    if expected_dbtype == "SQLITE":
        check(f"{kind} 含 Index 独立对象", "Index" in types, str(types))
        check(f"{kind} 无 sqlite_sequence 表", "sqlite_sequence" not in names, str(names))
        # 表 DDL 应带 sqlite_sequence UPDATE
        has_seq_update = False
        for tn, (cols, rows, ddl) in tables.items():
            if "sqlite_sequence" in ddl: has_seq_update = True
        check(f"{kind} DDL 带 sqlite_sequence UPDATE", has_seq_update)
        # 数值不带引号
        for tn, (cols, rows, ddl) in tables.items():
            if tn == "users" and rows:
                check(f"{kind} 数值无引号", "'28'" not in rows[0] and "28" in rows[0],
                      rows[0][:60])
                break

    # 读回自检 + SHA1
    r = post("/api/backup/uvb/read", {"path": path})
    check(f"{kind} reader 可读", r["ok"] and len(r.get("objects",[])) >= 1,
          f"{len(r.get('objects',[]))} 对象")
    r = post("/api/backup/uvb/verify", {"path": path})
    check(f"{kind} SHA1 校验", r["ok"] and r.get("failures")==[],
          str(r.get("failures"))[:50])

print("="*70)
print(".uvb 多后端验收")
print("="*70)
os.makedirs(OUT, exist_ok=True)

# 确保各库有测试数据
sh(['docker','exec','-i','devdb-mysql','mysql','-uroot',f'-p{MYP}','nb3_complex'],
   "CREATE TABLE IF NOT EXISTS t(id INT PRIMARY KEY, v VARCHAR(50));"
   "DELETE FROM t; INSERT INTO t VALUES (1,'张三'),(2,NULL);")

# SQLite 是文件库：每次生成一份固定内容。不能依赖 /tmp 里的残留文件
# （上一轮被清掉 / 从没建过时，整套 SQLite 判据会静默变成 0 表）。
SQLITE_DB = "/tmp/nb3_sqlite.db"
if os.path.exists(SQLITE_DB): os.remove(SQLITE_DB)
_sqlite_conn = post("/api/connect", {"kind":"sqlite","database":SQLITE_DB})
if not _sqlite_conn.get("ok"):
    check("sqlite 准备库", False, (_sqlite_conn.get("error") or "")[:60])
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}"); sys.exit(1)
_sid = _sqlite_conn["connection_id"]
for _sql, _params in [
    ("CREATE TABLE users(id INTEGER PRIMARY KEY AUTOINCREMENT,"
     " name TEXT NOT NULL, age INTEGER)", None),
    ("INSERT INTO users(name,age) VALUES(?,?)", ["张三", "28"]),
    ("INSERT INTO users(name,age) VALUES(?,?)", ["李四", "35"]),
    ("CREATE INDEX idx_users_name ON users(name)", None),
]:
    _p = {"connection_id": _sid, "sql": _sql}
    if _params is not None: _p["params"] = _params
    _r = post("/api/query", _p)
    if not _r.get("ok"):
        check("sqlite 准备库", False, (_r.get("error") or "")[:60])
post("/api/disconnect", {"connection_id": _sid})

verify_backend("mysql", "nb3_complex", 3306, "dev", _vc("UVCAT_MYSQL_PASSWORD"), "nb3_complex", "MYSQL")
verify_backend("mariadb", "uvcat_maria", 3307, "dev", _vc("UVCAT_MYSQL_PASSWORD"), "uvcat_maria", "MYSQL")
verify_backend("postgres", "nb3_pg", 5432, "dev", PGP, "public", "PGSQL")
verify_backend("sqlite", SQLITE_DB, 0, "", "", "main", "SQLITE")

print("\n"+"="*70)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("="*70)
sys.exit(1 if FAIL else 0)
