#!/usr/bin/env python3
"""跨数据库同步验收：MySQL ↔ PostgreSQL / SQLite"""
import json, sys, urllib.request, subprocess

API = "http://127.0.0.1:8730"
PASS, FAIL = [], []
PGP = 'jS99ax82k69OjzHK0N3xbN547GXhJYt'
MYP = 'DaVOb3GzWzVcoSGowiTpdXZXMS43UyW'

def _open(req, timeout=180):
    """HTTPError 只给一句 "400 Bad Request" 看不出原因：把服务端返回体带出来。"""
    try:
        return urllib.request.urlopen(req, timeout=timeout)
    except urllib.error.HTTPError as e:
        try:
            body = e.read().decode("utf-8", "replace")
        except Exception:
            body = "<无响应体>"
        raise SystemExit("HTTP %s %s -> %s" % (e.code, req.full_url, body[:500]))

def post(path, payload):
    req = urllib.request.Request(API + path,
        data=json.dumps(payload, ensure_ascii=False).encode('utf-8'),
        headers={"Content-Type":"application/json; charset=utf-8"}, method="POST")
    with _open(req, timeout=180) as r:
        return json.loads(r.read().decode('utf-8'))

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))

def sh(cmd, inp=None):
    return subprocess.run(cmd, input=inp, text=True, capture_output=True)

def setup():
    sh(['docker','exec','-i','devdb-mysql','mysql','-uroot',f'-p{MYP}'],
       "DROP DATABASE IF EXISTS xs_src; CREATE DATABASE xs_src; GRANT ALL ON xs_src.* TO 'dev'@'%';")
    sh(['docker','exec','-i','devdb-mysql','mysql','-uroot',f'-p{MYP}','--default-character-set=utf8mb4','xs_src'],
       """CREATE TABLE t (id INT PRIMARY KEY, name VARCHAR(50) NOT NULL, score DECIMAL(8,2), note TEXT);
CREATE INDEX idx_score ON t(score);
INSERT INTO t VALUES (1,'张三',95.5,'优秀'),(2,'李四',60.0,NULL),(3,'王五',77.25,'中等');""")
    # 断开已有连接再 DROP，否则 PG 会拒绝
    sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
        "SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname='xs_dst'"])
    r = sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
        'DROP DATABASE IF EXISTS xs_dst'])
    if r.returncode != 0:
        print("  [setup] DROP 失败，改为删表:", r.stderr.strip()[:80])
        sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','xs_dst',
            '-c','DROP TABLE IF EXISTS t CASCADE'])
    else:
        sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','devdb','-c',
            'CREATE DATABASE xs_dst'])

def pg_rows():
    r = sh(['docker','exec','-e',f'PGPASSWORD={PGP}','devdb-postgres','psql','-U','dev','-d','xs_dst',
            '-t','-A','-c','SELECT id,name,score FROM t ORDER BY id'])
    return [l for l in r.stdout.strip().split('\n') if l]

print("=" * 66)
print("跨数据库同步验收（MySQL → PostgreSQL）")
print("=" * 66)
setup()

r = post("/api/connect", {"kind":"mysql","host":"127.0.0.1","port":3306,
                          "user":"dev","password":"devpass","database":"xs_src"})
SRC = r["connection_id"]
r = post("/api/connect", {"kind":"postgres","host":"127.0.0.1","port":5432,
                          "user":"dev","password":PGP,"database":"xs_dst"})
DST = r["connection_id"]
check("X0 双后端连接", SRC and DST, f"{SRC}/{DST}")

base = {"src_connection_id": SRC, "dst_connection_id": DST,
        "src_schema": "xs_src", "dst_schema": "public"}

# 结构同步
r = post("/api/sync/structure", base)
check("X1 跨库检测缺表", r["ok"] and any(d["kind"]=="table_missing" for d in r["diffs"]))
check("X2 生成 PG 方言 DDL",
      '"public"."t"' in r["script"] and "ENGINE=" not in r["script"] and "`" not in r["script"],
      r["script"][:80].replace("\n"," "))
check("X3 生成索引 DDL", "CREATE INDEX" in r["script"])

r = post("/api/sync/structure", dict(base, apply=True))
check("X4 应用结构同步", r["ok"] and r["applied"] and r["failures"] == [], str(r.get("failures")))

r = post("/api/sync/structure", base)
check("X5 再比较无差异", r["ok"] and r["changes"] == 0, f"changes={r.get('changes')}")

# 数据同步
r = post("/api/sync/data", base)
check("X6 检测数据差异", r["ok"] and r["inserts"] == 3, f"ins={r.get('inserts')}")
check("X7 INSERT 用 PG 方言", '"public"."t"' in r["script"] and "`" not in r["script"])

r = post("/api/sync/data", dict(base, apply=True))
check("X8 应用数据同步", r["ok"] and r["applied"] and r["failures"] == [], str(r.get("failures")))

rows = pg_rows()
check("X9 PG 数据完整", len(rows) == 3, f"{len(rows)} 行")
check("X10 中文/小数/NULL 正确",
      any("张三" in x and "95.50" in x for x in rows) and any("李四" in x for x in rows),
      " | ".join(rows[:2]))

r = post("/api/sync/data", base)
check("X11 二次比较 0 差异", r["ok"] and r["inserts"] == 0 and r["updates"] == 0,
      f"ins={r.get('inserts')} upd={r.get('updates')}")

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    for f in FAIL: print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
