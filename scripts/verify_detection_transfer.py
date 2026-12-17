#!/usr/bin/env python3
"""用本机 MySQL `detection`（约 580 万行、164 张表）做真实大库跨引擎传输测试

用法：
  python3 scripts/verify_detection_transfer.py --target pg
  python3 scripts/verify_detection_transfer.py --target pg --tables c_inspection_photo
  python3 scripts/verify_detection_transfer.py --target pg --mask --tables c_vehicle,c_item_inspect_process
  python3 scripts/verify_detection_transfer.py --target sqlserver --structure-only
  python3 scripts/verify_detection_transfer.py --target oracle --tables c_inspection_video --limit 100000

只读取源库 detection（SELECT/元数据），所有改动只落在目标库的独立 schema/用户。
"""
from verify_creds import cred as _vc
import argparse
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL_ROOT_PW = _vc("UVDB_MYSQL_ROOT_PASS")
PG_PW = _vc("UVCAT_PG_PASSWORD")
ORA_SYS_PW = _vc("UVCAT_ORACLE_PASSWORD")
ORA_USER_PW = _vc("UVCAT_ORACLE_XFER_PASSWORD")

TARGETS = {
    "pg": {"spec": {"kind": "postgres", "host": "127.0.0.1", "port": 5432,
                    "user": "dev", "password": PG_PW, "database": "uvcat_pg"},
           "schema": "det_xfer"},
    "sqlserver": {"spec": {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                           "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"),
                           "database": "uvcat_sqlsrv"},
                  "schema": "det_xfer"},
    "oracle": {"spec": {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                        "user": "UVDETX", "password": ORA_USER_PW,
                        "database": "ORCLPDB"},
               "schema": "UVDETX"},
    "mysql": {"spec": {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                       "user": "root", "password": MYSQL_ROOT_PW,
                       "database": "uvxf_det_tgt"},
              "schema": "uvxf_det_tgt"},
    "mariadb": {"spec": {"kind": "mariadb", "host": "127.0.0.1", "port": 3307,
                         "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
                         "database": "uvxf_det_tgt"},
                "schema": "uvxf_det_tgt"},
    "sqlite": {"spec": {"kind": "sqlite", "database": "/tmp/uvxf_det_tgt.db"},
               "schema": "main"},
}
ORA_SYS = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
           "user": "system", "password": ORA_SYS_PW, "database": "ORCLPDB"}


def post(path, payload, timeout=7200):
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
            body = {"ok": False, "error": raw[:400]}
        return e.code, raw, body


def connect(spec):
    st, raw, r = post("/api/connect", spec)
    if not r.get("ok"):
        print(f"  [FAIL] 连接失败: {str(r.get('error'))[:200]}")
        return None
    return r["connection_id"]


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql}, timeout=3600)[2]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", default="pg", choices=list(TARGETS.keys()))
    ap.add_argument("--source-schema", default="detection")
    ap.add_argument("--tables", default="all",
                    help="all 或逗号分隔的表名列表")
    ap.add_argument("--limit", type=int, default=0,
                    help="每表最多搬运行数（0=不限，仅调试用）")
    ap.add_argument("--batch-rows", type=int, default=1000)
    ap.add_argument("--mask", action="store_true", help="传输时自动脱敏")
    ap.add_argument("--structure-only", action="store_true")
    ap.add_argument("--data-only", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--continue-on-error", action="store_true")
    ap.add_argument("--keep", action="store_true", help="结束后保留目标表")
    args = ap.parse_args()

    tgt = TARGETS[args.target]
    tables = [] if args.tables == "all" else [x.strip() for x in args.tables.split(",") if x.strip()]

    print("=" * 72)
    print(f"真实大库传输测试：MySQL {args.source_schema} -> {args.target} "
          f"({tgt['schema']}) tables={args.tables} mask={args.mask}")
    print("=" * 72)

    src = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                   "user": "root", "password": MYSQL_ROOT_PW,
                   "database": args.source_schema})
    if not src:
        sys.exit(1)

    tmp_conns = []
    # 目标 schema 准备
    if args.target == "pg":
        tgt_conn_tmp = connect(TARGETS["pg"]["spec"])
        q(tgt_conn_tmp, f'DROP SCHEMA IF EXISTS "{tgt["schema"]}" CASCADE')
        q(tgt_conn_tmp, f'CREATE SCHEMA "{tgt["schema"]}"')
        tmp_conns.append(tgt_conn_tmp)
    elif args.target == "sqlserver":
        tgt_conn_tmp = connect(TARGETS["sqlserver"]["spec"])
        q(tgt_conn_tmp, f"IF EXISTS (SELECT 1 FROM sys.schemas WHERE name='{tgt['schema']}') "
                        f"DROP SCHEMA [{tgt['schema']}]")
        q(tgt_conn_tmp, f"CREATE SCHEMA [{tgt['schema']}]")
        tmp_conns.append(tgt_conn_tmp)
    elif args.target == "oracle":
        sysc = connect(ORA_SYS)
        if sysc:
            try:
                q(sysc, "DROP USER UVDETX CASCADE")
            except Exception:
                pass
            q(sysc, f'CREATE USER UVDETX IDENTIFIED BY "{ORA_USER_PW}" '
                    f"DEFAULT TABLESPACE USERS QUOTA UNLIMITED ON USERS")
            q(sysc, "GRANT CONNECT, RESOURCE, CREATE TABLE, CREATE VIEW, CREATE SEQUENCE TO UVDETX")
            tmp_conns.append(sysc)
    elif args.target == "mysql":
        tmp = connect({"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                       "user": "root", "password": MYSQL_ROOT_PW,
                       "database": "mysql"})
        q(tmp, f"DROP DATABASE IF EXISTS `{tgt['schema']}`")
        q(tmp, f"CREATE DATABASE `{tgt['schema']}` CHARACTER SET utf8mb4")
        tmp_conns.append(tmp)
    elif args.target == "mariadb":
        subprocess.run(["docker", "exec", "uvcat-mariadb", "mariadb", "-uroot",
                        "-p" + _vc("UVCAT_MARIADB_PASSWORD"), "-e",
                        f"DROP DATABASE IF EXISTS `{tgt['schema']}`; "
                        f"CREATE DATABASE `{tgt['schema']}` CHARACTER SET utf8mb4; "
                        f"GRANT ALL ON `{tgt['schema']}`.* TO 'dev'@'%'; FLUSH PRIVILEGES;"],
                       capture_output=True, text=True)
    elif args.target == "sqlite":
        try:
            os.unlink(tgt["spec"]["database"])
        except FileNotFoundError:
            pass

    dst = connect(tgt["spec"])
    if not dst:
        sys.exit(1)

    payload = {
        "src_connection_id": src, "dst_connection_id": dst,
        "src_schema": args.source_schema, "dst_schema": tgt["schema"],
        "tables": tables, "auto_map": True,
        "include_structure": not args.data_only,
        "include_data": not args.structure_only,
        "batch_rows": args.batch_rows, "max_rows": args.limit,
        "truncate": False,
    }
    if args.mask:
        payload["mask"] = {"enabled": True, "auto_rules": True,
                           "salt": "detection-transfer-2026"}

    t0 = time.time()
    st, raw, tp = post("/api/transfer/template", payload)
    t_tpl = time.time() - t0
    if not tp.get("ok"):
        print("模板生成失败:", str(tp.get("error"))[:400])
        sys.exit(1)
    tmpl = tp["template"]
    summ = tp.get("summary") or {}
    print(f"模板生成: tables={summ.get('tables_total')} "
          f"create={summ.get('create_tables')} existing={summ.get('existing_tables')} "
          f"columns={summ.get('columns_total')} warnings={summ.get('warnings_total')} "
          f"({t_tpl:.2f}s)")
    if tables:
        for t in tmpl.get("tables") or []:
            print(f"  - {t['source_table']} -> {t['target_table']} "
                  f"cols={len(t.get('columns') or [])} create={t.get('create_table')} "
                  f"warnings={len(t.get('warnings') or [])}")
    if args.dry_run:
        out = f"/tmp/detection_transfer_{args.target}_template.json"
        with open(out, "w", encoding="utf-8") as f:
            json.dump(tp, f, ensure_ascii=False, indent=1)
        print(f"dry-run 模板已写入 {out}")
        return

    payload2 = dict(payload)
    payload2["template"] = tmpl
    payload2["apply"] = True
    payload2["verify"] = True
    payload2["continue_on_error"] = args.continue_on_error
    t1 = time.time()
    st, raw, rep = post("/api/transfer/apply", payload2, timeout=7200)
    elapsed = time.time() - t1
    print(f"执行结果: ok={rep.get('ok')} tables_ok={rep.get('tables_ok')}/"
          f"{rep.get('tables_total')} rows_read={rep.get('rows_read')} "
          f"rows_written={rep.get('rows_written')} elapsed={elapsed:.1f}s "
          f"({(rep.get('rows_written') or 0) / max(elapsed, 0.01):.0f} rows/s)")
    if not rep.get("ok"):
        print("failures:", str(rep.get("failures"))[:800])
    failed = [t for t in rep.get("tables") or [] if not t.get("ok")]
    if failed:
        print(f"失败表 {len(failed)}:")
        for t in failed[:20]:
            print(f"  - {t.get('source_table')}: {str(t.get('error'))[:200]}")
    verified = sum(1 for t in rep.get("tables") or [] if t.get("verified"))
    print(f"COUNT 校验通过表: {verified}/{len(rep.get('tables') or [])}")
    print(f"结构 DDL 语句数: {len((rep.get('structure_ddl') or '').splitlines())}")
    out = f"/tmp/detection_transfer_{args.target}_report.json"
    with open(out, "w", encoding="utf-8") as f:
        json.dump(rep, f, ensure_ascii=False, indent=1)
    print(f"详细报告: {out}")

    # 清理（默认清理目标对象）
    if not args.keep:
        print("清理目标对象 ...")
        if args.target == "pg" and tmp_conns:
            q(tmp_conns[0], f'DROP SCHEMA IF EXISTS "{tgt["schema"]}" CASCADE')
        elif args.target == "sqlserver" and tmp_conns:
            for t in rep.get("tables") or []:
                q(dst, f"DROP TABLE IF EXISTS [{tgt['schema']}].[{t['target_table']}]")
            q(dst, f"IF EXISTS (SELECT 1 FROM sys.schemas WHERE name='{tgt['schema']}') "
                   f"DROP SCHEMA [{tgt['schema']}]")
        elif args.target == "oracle" and tmp_conns:
            try:
                q(tmp_conns[0], "DROP USER UVDETX CASCADE")
            except Exception:
                pass
        elif args.target == "mysql" and tmp_conns:
            q(tmp_conns[0], f"DROP DATABASE IF EXISTS `{tgt['schema']}`")
        elif args.target == "mariadb":
            subprocess.run(["docker", "exec", "uvcat-mariadb", "mariadb", "-uroot",
                            "-p" + _vc("UVCAT_MARIADB_PASSWORD"), "-e",
                            f"DROP DATABASE IF EXISTS `{tgt['schema']}`"],
                           capture_output=True, text=True)
        elif args.target == "sqlite":
            try:
                os.unlink(tgt["spec"]["database"])
            except FileNotFoundError:
                pass

    for c in [src, dst] + tmp_conns:
        post("/api/disconnect", {"connection_id": c})
    sys.exit(0 if rep.get("ok") else 1)


if __name__ == "__main__":
    main()
