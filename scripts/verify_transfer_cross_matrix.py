#!/usr/bin/env python3
"""跨数据库互传全矩阵验收（6 引擎 × 6 方向，全部有向交叉组合）

引擎：MySQL / MariaDB / PostgreSQL / SQLite / SQL Server / Oracle
每个有向组合 src → dst（共 30 组，src≠dst）验证：
  1. /api/transfer/template：表映射（源表→目标表）、列映射自动处理
     （源列 full_name 显式重命名 display_name，其余自动映射）、目标方言 DDL 预览
  2. /api/transfer/apply：建表 + 流式搬运 20 行 + COUNT 校验，抽样数据一致（含 NULL）
  3. /api/sync/data：table_map + column_map 跨引擎增量修复（1 删除 + 1 更新）
  4. 脱敏传输：mask auto_rules 将 name/phone/email 假名化写入目标且格式保持，源库不变

可选环境变量 MATRIX_ONLY=mysql,postgres 仅跑涉及指定引擎的组合，便于排障。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
PASS, FAIL = [], []
MYSQL_ROOT_PW = _vc("UVDB_MYSQL_ROOT_PASS")
PG_PW = _vc("UVCAT_PG_PASSWORD")
ORA_SYS_PW = _vc("UVCAT_ORACLE_PASSWORD")
ORA_USER_PW = _vc("UVCAT_ORACLE_DET_PASSWORD")
SQLITE_FILE = "/tmp/uvxf_matrix_sqlite.db"

ENGINES = ["mysql", "mariadb", "postgres", "sqlite", "sqlserver", "oracle"]
SCHEMA = {
    "mysql": "uvxf_matrix_mysql",
    "mariadb": "uvxf_matrix_mariadb",
    "postgres": "public",
    "sqlite": "main",
    "sqlserver": "dbo",
    "oracle": "UVDET",
}


def post(path, payload, timeout=600):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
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


def ck(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def connect(spec):
    st, raw, r = post("/api/connect", spec)
    return r.get("connection_id") if r.get("ok") else None


def disconnect(cid):
    if cid:
        post("/api/disconnect", {"connection_id": cid})


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def rows(cid, sql):
    r = q(cid, sql)
    if not r.get("ok"):
        return []
    return [[None if v == "\\N" else v for v in row] for row in r.get("rows") or []]


def qi(eng, ident):
    if eng in ("mysql", "mariadb"):
        return f"`{ident}`"
    if eng == "sqlserver":
        return f"[{ident}]"
    return f'"{ident}"'


def qt(eng, schema, table):
    if eng == "sqlite":
        return qi(eng, table)
    return qi(eng, schema) + "." + qi(eng, table)


_CUR_ENG = [""]


def qlit(v):
    q = "'" + str(v).replace("'", "''") + "'"
    if _CUR_ENG[0] == "sqlserver":
        return "N" + q
    return q


def drop_table(cid, eng, schema, table):
    ref = qt(eng, schema, table)
    if eng == "postgres" or eng == "sqlite":
        q(cid, f"DROP TABLE IF EXISTS {ref}")
    elif eng == "sqlserver":
        q(cid, f"IF OBJECT_ID('{schema}.{table}','U') IS NOT NULL DROP TABLE {ref}")
    else:
        try:
            q(cid, f"DROP TABLE {ref}")
        except Exception:
            pass


print("=" * 72)
print("跨数据库互传全矩阵验收（MySQL / MariaDB / PG / SQLite / SQL Server / Oracle）")
print("=" * 72)

# 清理旧文件/用户
try:
    os.unlink(SQLITE_FILE)
except FileNotFoundError:
    pass

# ---- 建立 6 个引擎连接 ----
conns = {}
src_tables = {}
tmp_conns = []

mq = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "root",
              "password": MYSQL_ROOT_PW, "database": "mysql"})
if mq:
    q(mq, f"DROP DATABASE IF EXISTS `{SCHEMA['mysql']}`")
    q(mq, f"CREATE DATABASE `{SCHEMA['mysql']}` CHARACTER SET utf8mb4")
    conns["mysql"] = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                              "user": "root", "password": MYSQL_ROOT_PW,
                              "database": SCHEMA["mysql"]})
    tmp_conns.append(mq)

# MariaDB：docker exec 建库授权后连 dev
import subprocess
subprocess.run(["docker", "exec", "uvcat-mariadb", "mariadb", "-uroot", "-p" + _vc("UVCAT_MARIADB_PASSWORD"),
                "-e",
                f"DROP DATABASE IF EXISTS `{SCHEMA['mariadb']}`; "
                f"CREATE DATABASE `{SCHEMA['mariadb']}` CHARACTER SET utf8mb4; "
                f"GRANT ALL ON `{SCHEMA['mariadb']}`.* TO 'dev'@'%'; FLUSH PRIVILEGES;"],
               capture_output=True, text=True)
conns["mariadb"] = connect({"kind": "mariadb", "host": "127.0.0.1", "port": 3307,
                            "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
                            "database": SCHEMA["mariadb"]})
conns["postgres"] = connect({"kind": "postgres", "host": "127.0.0.1", "port": 5432,
                             "user": "dev", "password": PG_PW,
                             "database": "uvcat_pg"})
conns["sqlite"] = connect({"kind": "sqlite", "database": SQLITE_FILE})
conns["sqlserver"] = connect({"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                              "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"),
                              "database": "uvcat_sqlsrv"})
ora_sys = connect({"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                   "user": "system", "password": ORA_SYS_PW,
                   "database": "ORCLPDB"})
if ora_sys:
    tmp_conns.append(ora_sys)
    try:
        q(ora_sys, "DROP USER UVDET CASCADE")
    except Exception:
        pass
    cu = q(ora_sys, f'CREATE USER UVDET IDENTIFIED BY "{ORA_USER_PW}" '
                    f"DEFAULT TABLESPACE USERS QUOTA UNLIMITED ON USERS")
    q(ora_sys, "GRANT CONNECT, RESOURCE, CREATE TABLE, CREATE VIEW, CREATE SEQUENCE TO UVDET")
    conns["oracle"] = connect({"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                               "user": "UVDET", "password": ORA_USER_PW,
                               "database": "ORCLPDB"})

active = [e for e in ENGINES if conns.get(e)]
only = os.environ.get("MATRIX_ONLY", "").strip()
if only:
    want = set(x.strip() for x in only.split(",") if x.strip())
    active = [e for e in active if e in want]
print("可用引擎:", active)
if len(active) < 2:
    print("可用引擎不足，无法进行互传矩阵测试")
    sys.exit(1)

# ---- 各引擎创建同构源表 + 20 行数据（中文/小数/日期/NULL/JSON） ----
TYPE_DDL = {
    "mysql": ("BIGINT", "VARCHAR(64)", "VARCHAR(20)", "VARCHAR(128)", "TEXT",
              "DECIMAL(10,2)", "INT", "DATE", "DATETIME", "JSON"),
    "mariadb": ("BIGINT", "VARCHAR(64)", "VARCHAR(20)", "VARCHAR(128)", "TEXT",
                "DECIMAL(10,2)", "INT", "DATE", "DATETIME", "JSON"),
    "postgres": ("BIGINT", "VARCHAR(64)", "VARCHAR(20)", "VARCHAR(128)", "TEXT",
                 "NUMERIC(10,2)", "INTEGER", "DATE", "TIMESTAMP", "JSONB"),
    "sqlite": ("INTEGER", "TEXT", "TEXT", "TEXT", "TEXT", "REAL", "INTEGER",
               "TEXT", "TEXT", "TEXT"),
    "sqlserver": ("BIGINT", "NVARCHAR(64)", "NVARCHAR(20)", "NVARCHAR(128)",
                  "NVARCHAR(MAX)", "DECIMAL(10,2)", "INT", "DATE", "DATETIME2",
                  "NVARCHAR(MAX)"),
    "oracle": ("NUMBER(19)", "VARCHAR2(64)", "VARCHAR2(20)", "VARCHAR2(128)",
               "CLOB", "NUMBER(10,2)", "NUMBER(10)", "DATE", "TIMESTAMP", "CLOB"),
}
COL_DEFS = ["id", "full_name", "phone", "email", "note", "amount", "qty",
            "born", "created_at", "meta"]
for eng in active:
    _CUR_ENG[0] = eng
    tid = conns[eng]
    tbl = f"uvxf_s_{eng}"
    src_tables[eng] = tbl
    drop_table(tid, eng, SCHEMA[eng], tbl)
    types = TYPE_DDL[eng]
    cols = ", ".join(f"{qi(eng, c)} {types[i]}" for i, c in enumerate(COL_DEFS))
    pk = f", PRIMARY KEY ({qi(eng, 'id')})"
    ddl = f"CREATE TABLE {qt(eng, SCHEMA[eng], tbl)} ({cols}{pk})"
    r = q(tid, ddl)
    if not r.get("ok"):
        print(f"  [FAIL] {eng} 建源表失败: {str(r.get('error'))[:160]}")
        FAIL.append(f"{eng} create source table")
        continue
    vals = []
    for i in range(1, 21):
        name = f"用户{i}"
        phone = "NULL" if i % 9 == 0 else qlit(f"139{i:08d}")
        email = qlit(f"xu{i}@example.com")
        note = qlit(f"备注{i} 联系 {'无' if i % 9 == 0 else f'139{i:08d}'}")
        meta = json.dumps({"phone": f"139{i:08d}", "email": f"xu{i}@example.com"},
                          ensure_ascii=False)
        meta_v = "NULL" if i % 9 == 0 else qlit(meta)
        born = f"199{i % 10}-0{i % 9 + 1}-1{i % 9}"
        created = f"2025-0{i % 9 + 1}-1{i % 9} 10:{i % 60:02d}:00"
        if eng == "oracle":
            born_v = f"TO_DATE({qlit(born)},'YYYY-MM-DD')"
            created_v = f"TO_TIMESTAMP({qlit(created)},'YYYY-MM-DD HH24:MI:SS')"
        else:
            born_v = qlit(born)
            created_v = qlit(created)
        vals.append(
            f"({i}, {qlit(name)}, {phone}, {email}, {note}, {i}.50, {i}, "
            f"{born_v}, {created_v}, {meta_v})")
    if eng == "oracle":
        ins_ok = True
        ins_err = ""
        for v in vals:
            ins = q(tid, f"INSERT INTO {qt(eng, SCHEMA[eng], tbl)} "
                         f"({', '.join(qi(eng, c) for c in COL_DEFS)}) VALUES {v}")
            if not ins.get("ok"):
                ins_ok = False
                ins_err = str(ins.get("error"))[:160]
                break
        if not ins_ok:
            print(f"  [FAIL] {eng} 插入源数据失败: {ins_err}")
            FAIL.append(f"{eng} insert source rows")
    else:
        ins = q(tid, f"INSERT INTO {qt(eng, SCHEMA[eng], tbl)} "
                     f"({', '.join(qi(eng, c) for c in COL_DEFS)}) VALUES " +
                     ", ".join(vals))
        if not ins.get("ok"):
            print(f"  [FAIL] {eng} 插入源数据失败: {str(ins.get('error'))[:160]}")
            FAIL.append(f"{eng} insert source rows")

print("源表准备完成:", {e: src_tables.get(e) for e in active})

# ---- 全有向矩阵 ----
total = 0
pairs_ok = 0
for src in active:
    for dst in active:
        if src == dst:
            continue
        total += 1
        sid = conns[src]
        did = conns[dst]
        stab = src_tables[src]
        ttab = f"uvxf_t_{src}_{dst}"
        mtab = f"uvxf_m_{src}_{dst}"
        drop_table(did, dst, SCHEMA[dst], ttab)
        drop_table(did, dst, SCHEMA[dst], mtab)
        failed_before = len(FAIL)
        print(f"\n[{src} -> {dst}]")
        # 1) 模板
        st, raw, tp = post("/api/transfer/template", {
            "src_connection_id": sid, "dst_connection_id": did,
            "src_schema": SCHEMA[src], "dst_schema": SCHEMA[dst],
            "tables": [stab], "table_map": {stab: ttab},
            "column_maps": {stab: {"full_name": "display_name"}},
            "auto_map": True})
        tmpl = tp.get("template") or {}
        tlist = tmpl.get("tables") or []
        t0 = tlist[0] if tlist else {}
        cols = {c["source_column"]: c for c in t0.get("columns") or []}
        ck(f"{src}->{dst} 模板：表/字段映射与目标方言 DDL",
           tp.get("ok") is True and t0.get("target_table") == ttab and
           cols.get("full_name", {}).get("target_column") == "display_name" and
           cols.get("full_name", {}).get("auto_mapped") is False and
           cols.get("phone", {}).get("target_column") == "phone" and
           "CREATE TABLE" in t0.get("create_ddl", ""),
           f"cols={len(cols)} err={tp.get('error')}")
        # 2) 执行传输
        st, raw, ap = post("/api/transfer/apply", {
            "src_connection_id": sid, "dst_connection_id": did,
            "template": tmpl, "apply": True, "verify": True})
        cnt = rows(did, f"SELECT COUNT(*) FROM {qt(dst, SCHEMA[dst], ttab)}")
        sel = (f"SELECT {qi(dst, 'id')}, {qi(dst, 'display_name')}, "
               f"{qi(dst, 'phone')}, {qi(dst, 'email')}, {qi(dst, 'qty')} "
               f"FROM {qt(dst, SCHEMA[dst], ttab)} WHERE {qi(dst, 'id')} = 1")
        sample = rows(did, sel)
        null_sample = rows(did, f"SELECT {qi(dst, 'phone')} FROM "
                                f"{qt(dst, SCHEMA[dst], ttab)} WHERE {qi(dst, 'id')} = 9")
        ck(f"{src}->{dst} 全量搬运 20 行 + 校验（中文/数值/NULL）",
           ap.get("ok") is True and ap.get("rows_written") == 20 and
           cnt == [["20"]] and
           sample == [["1", "用户1", "13900000001", "xu1@example.com", "1"]] and
           null_sample == [[None]],
           f"written={ap.get('rows_written')} cnt={cnt} sample={sample} "
           f"null={null_sample} err={str(ap.get('error'))[:80]}")
        # 3) sync/data 跨引擎修复（删 1 行 + 改 1 行）
        tgt_ref = qt(dst, SCHEMA[dst], ttab)
        q(did, f"DELETE FROM {tgt_ref} WHERE {qi(dst, 'id')} = 20")
        q(did, f"UPDATE {tgt_ref} SET {qi(dst, 'display_name')} = 'WRONG' "
                f"WHERE {qi(dst, 'id')} = 19")
        st, raw, sr = post("/api/sync/data", {
            "src_connection_id": sid, "dst_connection_id": did,
            "src_schema": SCHEMA[src], "dst_schema": SCHEMA[dst],
            "tables": [stab], "table_map": {stab: ttab},
            "column_map": {"full_name": "display_name"},
            "auto_column_map": True, "apply": True})
        scnt = rows(did, f"SELECT COUNT(*) FROM {tgt_ref}")
        fixed = rows(did, f"SELECT {qi(dst, 'display_name')} FROM {tgt_ref} "
                          f"WHERE {qi(dst, 'id')} = 19")
        ck(f"{src}->{dst} /api/sync/data 跨引擎修复（1 更新 + 1 新增）",
           sr.get("ok") is True and sr.get("updates") == 1 and
           sr.get("inserts") == 1 and scnt == [["20"]] and
           fixed == [["用户19"]],
           f"i/u={sr.get('inserts')}/{sr.get('updates')} cnt={scnt} "
           f"err={str(sr.get('failures'))[:100]}")
        # 4) 脱敏传输
        st, raw, mtp = post("/api/transfer/template", {
            "src_connection_id": sid, "dst_connection_id": did,
            "src_schema": SCHEMA[src], "dst_schema": SCHEMA[dst],
            "tables": [stab], "table_map": {stab: mtab},
            "column_maps": {stab: {"full_name": "display_name"}},
            "auto_map": True,
            "mask": {"enabled": True, "auto_rules": True, "salt": "matrix-salt"}})
        mtl = (mtp.get("template") or {}).get("tables") or []
        m0 = mtl[0] if mtl else {}
        mcols = {c["source_column"]: c for c in m0.get("columns") or []}
        st, raw, map_ = post("/api/transfer/apply", {
            "src_connection_id": sid, "dst_connection_id": did,
            "template": mtp.get("template"), "apply": True, "verify": True})
        mref = qt(dst, SCHEMA[dst], mtab)
        msample = rows(did, f"SELECT {qi(dst, 'display_name')}, {qi(dst, 'phone')}, "
                            f"{qi(dst, 'email')} FROM {mref} WHERE {qi(dst, 'id')} = 1")
        ck(f"{src}->{dst} 脱敏传输：目标 PII 假名化且格式保持",
           mtp.get("ok") is True and
           mcols.get("phone", {}).get("mask_category") == "phone" and
           mcols.get("email", {}).get("mask_category") == "email" and
           map_.get("ok") is True and map_.get("rows_written") == 20 and
           len(msample) == 1 and msample[0][0] != "用户1" and
           msample[0][1] != "13900000001" and len(msample[0][1]) == 11 and
           msample[0][1].isdigit() and msample[0][2] != "xu1@example.com" and
           "@" in msample[0][2],
           f"msample={msample} mask_cols={ {k: v.get('mask_category') for k, v in mcols.items() if v.get('mask_category')} } err={str(map_.get('error'))[:80]}")
        drop_table(did, dst, SCHEMA[dst], ttab)
        drop_table(did, dst, SCHEMA[dst], mtab)
        if len(FAIL) == failed_before:
            pairs_ok += 1
        else:
            print(f"  [PAIR FAILED] {src} -> {dst}")

# ---- 清理 ----
for eng in active:
    tid = conns.get(eng)
    if not tid:
        continue
    drop_table(tid, eng, SCHEMA[eng], src_tables[eng])
    disconnect(tid)
if ora_sys:
    try:
        q(ora_sys, "DROP USER UVDET CASCADE")
    except Exception:
        pass
for tid in tmp_conns:
    disconnect(tid)
try:
    if mq:
        pass
except Exception:
    pass
if only == "" or "mysql" in active:
    mq2 = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "root",
                   "password": MYSQL_ROOT_PW, "database": "mysql"})
    if mq2:
        q(mq2, f"DROP DATABASE IF EXISTS `{SCHEMA['mysql']}`")
        disconnect(mq2)
subprocess.run(["docker", "exec", "uvcat-mariadb", "mariadb", "-uroot", "-p" + _vc("UVCAT_MARIADB_PASSWORD"),
                "-e", f"DROP DATABASE IF EXISTS `{SCHEMA['mariadb']}`"],
               capture_output=True, text=True)
try:
    os.unlink(SQLITE_FILE)
except FileNotFoundError:
    pass

print("\n" + "=" * 72)
print(f"有向组合: {total}  全部通过: {pairs_ok}/{total}")
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败项:")
    for f in FAIL:
        print("  ✗", f)
else:
    print("全部通过")
print("=" * 72)
sys.exit(1 if FAIL else 0)
