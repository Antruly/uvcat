#!/usr/bin/env python3
"""
跨数据库传输全矩阵测试 —— 极端场景：id 完全冲突

场景设计：
  源库 id: 1..5，全部有值
  目标库 id: 1..5 全部存在，但**值全部不同** → 应生成 5 条 UPDATE
  目标库额外 id=99 → include_deletes 时生成 DELETE
  
  验证：按主键匹配而不是按行位置；冲突时以源为准。
"""
from verify_creds import cred as _vc
import json, sys, subprocess, itertools, urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYP = _vc('UVDB_MYSQL_ROOT_PASS')
PGP = _vc('UVCAT_PG_PASSWORD')
PASS, FAIL, CONNS = [], [], {}

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with urllib.request.urlopen(req, timeout=240) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def sh(cmd, inp=None):
    return subprocess.run(cmd, input=inp, text=True, capture_output=True)

B = {
 "mysql": dict(
   connect={"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","password":_vc("UVCAT_MYSQL_PASSWORD")},
   setup=lambda db: sh(['docker','exec','-i','devdb-mysql','mysql','-uroot',f'-p{MYP}'],
        f"DROP DATABASE IF EXISTS {db}; CREATE DATABASE {db} CHARACTER SET utf8mb4;GRANT ALL ON {db}.* TO 'dev'@'%';"),
   schema=lambda db: db, conn_db=lambda db: db),
 "mariadb": dict(
   connect={"kind":"mariadb","host":"127.0.0.1","port":3307,"user":"dev","password":_vc("UVCAT_MYSQL_PASSWORD")},
   setup=lambda db: sh(['docker','exec','-i','uvcat-mariadb','mariadb','-uroot','-p' + _vc('UVCAT_MARIADB_PASSWORD')],
        f"DROP DATABASE IF EXISTS {db}; CREATE DATABASE {db} CHARACTER SET utf8mb4;GRANT ALL ON {db}.* TO 'dev'@'%';"),
   schema=lambda db: db, conn_db=lambda db: db),
 "postgres": dict(
   connect={"kind":"postgres","host":"127.0.0.1","port":5432,"user":"dev","password":PGP},
   setup=lambda db: (
     sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
         f"SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname='{db}'"]),
     sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
         f'DROP DATABASE IF EXISTS {db}']),
     sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
         f'CREATE DATABASE {db}'])),
   schema=lambda db: "public", conn_db=lambda db: db),
 "sqlite": dict(
   connect={"kind":"sqlite"},
   setup=lambda db: subprocess.run(['rm','-f',f'/tmp/{db}.db']),
   schema=lambda db: "main", conn_db=lambda db: f"/tmp/{db}.db"),
}

# 源数据 id 1..5（乱序存储）
SRC_ROWS = [
  (3, "源三", 30.30, 3, "src-note-3"),
  (1, "源一", 10.10, 1, "src-note-1"),
  (5, "源五", 50.50, 5, None),
  (2, "源二", 20.20, 2, "含'引号'"),
  (4, "源四", 40.40, 4, "多行\n文本"),
]
# 目标数据：同样的 id 1..5，但值**全部不同** + 额外 id=99
DST_ROWS = [
  (1, "旧一", 1.11, 11, "dst-note-1"),
  (2, "旧二", 2.22, 22, "旧值2"),
  (3, "旧三", 3.33, 33, None),
  (4, "旧四", 4.44, 44, "旧值4"),
  (5, "旧五", 5.55, 55, "旧值5"),
  (99, "目标独有", 99.99, 99, "target-only"),
]

def make_conn(kind, db):
    key=(kind,db)
    if key in CONNS: return CONNS[key]
    cfg = dict(B[kind]["connect"]); cfg["database"] = B[kind]["conn_db"](db)
    r = post("/api/connect", cfg)
    if not r.get("ok"): raise RuntimeError(f"{kind}: {r.get('error')}")
    CONNS[key] = r["connection_id"]
    return r["connection_id"]

def esc(v):
    if v is None: return "NULL"
    if isinstance(v,str): return "'" + v.replace("'","''") + "'"
    return str(v)

def setup_backend(kind, db, rows):
    B[kind]["setup"](db)
    conn = make_conn(kind, db)
    r = post("/api/query", {"connection_id": conn,
        "sql": "CREATE TABLE items (id INTEGER PRIMARY KEY, name VARCHAR(50) NOT NULL, "
               "price DECIMAL(8,2), qty INTEGER, note VARCHAR(200))"})
    if not r["ok"]: raise RuntimeError(f"{kind} 建表: {r.get('error')}")
    for rid,name,price,qty,note in rows:
        r = post("/api/query", {"connection_id": conn,
            "sql": f"INSERT INTO items VALUES ({rid}, {esc(name)}, {price}, {qty}, {esc(note)})"})
        if not r["ok"]: raise RuntimeError(f"{kind} 插入: {r.get('error')}")
    return conn

def query_rows(kind, db):
    conn = make_conn(kind, db)
    r = post("/api/query", {"connection_id": conn, "sql": "SELECT id,name FROM items ORDER BY id"})
    if not r["ok"]: return []
    return [(row[0], row[1]) for row in r["rows"]]

print("="*72)
print("跨库传输矩阵 —— id 完全冲突场景")
print("="*72)

ALL_SRCS = ["mysql", "mariadb", "postgres", "sqlite"]
SRCS = []
for k in ALL_SRCS:
    try:
        setup_backend(k, f"xsrc_{k}", SRC_ROWS)
        print(f"  源 {k}: {len(query_rows(k, f'xsrc_{k}'))} 行")
        SRCS.append(k)
    except Exception as e:
        print(f"  [SKIP] {k} 不可用（容器/服务未启动）：{str(e)[:120]}")
if len(SRCS) < 2:
    print("SKIP 可用后端不足 2 个，无法运行跨库传输矩阵")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)

total=0; fails_by_combo={}
for sk,dk in itertools.product(SRCS,SRCS):
    total+=1
    print(f"\n--- [{total}/16] {sk} → {dk} ---")
    db_src, db_dst = f"xsrc_{sk}", f"xdst_{sk}_{dk}"
    try:
        setup_backend(dk, db_dst, DST_ROWS)
        sc = make_conn(sk, db_src); dc = make_conn(dk, db_dst)
        req = {"src_connection_id":sc,"dst_connection_id":dc,
               "src_schema":B[sk]["schema"](db_src),"dst_schema":B[dk]["schema"](db_dst)}

        r = post("/api/sync/data", req)
        if not r.get("ok"):
            check(f"{sk}→{dk} 检测", False, (r.get("error") or "")[:70]); continue
        # 5 个 id 全部冲突 → 5 更新；无插入
        check(f"{sk}→{dk} 全冲突检测", r["updates"]==5 and r["inserts"]==0,
              f"upd={r['updates']} ins={r['inserts']}（应 5/0）")

        # DELETE+INSERT 冲突模式（应用前测，此时差异仍在）
        r_di = post("/api/sync/data", dict(req, conflict="delete_insert"))
        ok_di = (r_di.get("ok") and "DELETE FROM" in (r_di.get("script") or "")
                 and "INSERT INTO" in (r_di.get("script") or "")
                 and "UPDATE " not in (r_di.get("script") or ""))
        check(f"{sk}->{dk} DELETE+INSERT", ok_di, "ok")

        r = post("/api/sync/data", dict(req, apply=True))
        check(f"{sk}→{dk} 应用", r.get("ok") and r["failures"]==[],
              (r.get("failures") or [""])[0][:70])

        rows = query_rows(dk, db_dst)
        check(f"{sk}→{dk} 行数", len(rows)==6, f"{len(rows)}（应 6）")
        by_id = dict(rows)
        ok_names = all(by_id.get(str(i)) == f"源{['一','二','三','四','五'][i-1]}" for i in range(1,6))
        check(f"{sk}→{dk} 值以源为准", ok_names,
              f"id1={by_id.get('1')} id3={by_id.get('3')}")
        check(f"{sk}→{dk} 目标独有保留", by_id.get("99")=="目标独有", by_id.get("99"))

        r = post("/api/sync/data", req)
        check(f"{sk}→{dk} 二次比较", r.get("ok") and r["updates"]==0 and r["inserts"]==0,
              f"upd={r.get('updates')} ins={r.get('inserts')}")

        r = post("/api/sync/data", dict(req, include_deletes=True))
        check(f"{sk}→{dk} 删除检测", r.get("ok") and r["deletes"]==1, f"del={r.get('deletes')}")

    except Exception as e:
        check(f"{sk}→{dk} 异常", False, str(e)[:90])

print("\n"+"="*72)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  ({len(SRCS)*len(SRCS)} 组合 × 6 检查)")
if FAIL:
    print("\n失败:")
    for f in FAIL: print("  ✗", f)
print("="*72)
sys.exit(1 if FAIL else 0)
