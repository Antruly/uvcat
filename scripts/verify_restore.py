#!/usr/bin/env python3
"""uvcat 自有格式还原验收（/api/backup/restore，F 类扩展）

前置：MySQL 127.0.0.1:3306。脚本用 root 建独立库 uvcat_restore_test
（口令取 UVDB_MYSQL_ROOT_PASS，默认与 verify_extras/native_backup 一致），
不影响 uvcat_test 的预置数据。每次运行会重建目标库。
"""
import gzip
import json
import os
import shutil
import sys
import traceback
import urllib.error
import urllib.request

API = "http://127.0.0.1:8730"
BASE = "/tmp/uv_restore_test"
BAD = "/tmp/uv_restore_bad"
DB = "uvcat_restore_test"
ROOT_PASS = os.environ.get("UVDB_MYSQL_ROOT_PASS", os.environ.get("UVDB_MYSQL_ROOT_PASS", "DaVOb3GzWzVcoSGowiTpdXZXMS43UyW"))
CONN = None
PASS, FAIL = [], []


def _open(req, timeout=180):
    """HTTPError 只给一句 "400 Bad Request" 看不出原因：把服务端返回体带出来。"""
    try:
        return urllib.request.urlopen(req, timeout=timeout)
    except urllib.error.HTTPError as e:
        return e

def post(path, payload):
    req = urllib.request.Request(
        API + path, data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with _open(req, timeout=120) as r:
            return json.loads(r.read()), r.status
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", "replace")
        try:
            return json.loads(body), e.code
        except json.JSONDecodeError:
            return {"ok": False, "error": "非 JSON 响应: " + body[:300]}, e.code


def q(sql, params=None):
    p = {"connection_id": CONN, "sql": sql}
    if params is not None:
        p["params"] = params
    r, _ = post("/api/query", p)
    return r


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))
    return cond


def count(table):
    r = q(f"SELECT COUNT(*) FROM `{DB}`.`{table}`")
    return int(r["rows"][0][0]) if r.get("ok") and r.get("rows") else -1


def exists(table):
    r = q(f"SELECT COUNT(*) FROM information_schema.tables "
          f"WHERE table_schema='{DB}' AND table_name='{table}'")
    return r.get("ok") and int(r["rows"][0][0]) > 0


def objects_of(rep):
    return {(o["object"], o["kind"]): o for o in rep.get("objects", [])}


def main():
    global CONN
    print("=" * 66)
    print("uvcat 自有格式还原验收")
    print("=" * 66)

    r, _ = post("/api/connect", {"kind": "mysql", "host": "127.0.0.1",
                                 "port": 3306, "user": "root",
                                 "password": ROOT_PASS, "database": "mysql"})
    setup = r.get("connection_id")
    if not check("连接（建库用）", r.get("ok") is True, str(r)[:200]):
        return
    for sql in (f"DROP DATABASE IF EXISTS `{DB}`",
                f"CREATE DATABASE `{DB}` CHARACTER SET utf8mb4 "
                f"COLLATE utf8mb4_0900_ai_ci"):
        r = post("/api/query", {"connection_id": setup, "sql": sql})[0]
        check(sql.split()[0] + " 建库", r.get("ok") is True, r.get("error", ""))
    globals()["SETUP"] = setup

    # 连接到刚建好的空库
    r, _ = post("/api/connect", {"kind": "mysql", "host": "127.0.0.1",
                                 "port": 3306, "user": "root",
                                 "password": ROOT_PASS, "database": DB})
    CONN = r.get("connection_id")
    if not check("连接（还原目标库）", r.get("ok") is True, str(r)[:200]):
        return

    # ---- 准备源数据 ----
    print("\n[F] 准备还原源")
    q("DROP TABLE IF EXISTS restore_orders")
    q("DROP TABLE IF EXISTS restore_users")
    r = q("CREATE TABLE restore_users ("
          "id INT PRIMARY KEY, name VARCHAR(64) NOT NULL, "
          "email VARCHAR(128) NULL, bio TEXT NULL, amount DECIMAL(12,2) NOT NULL)")
    check("建表 restore_users", r.get("ok") is True, r.get("error", ""))
    r = q("CREATE TABLE restore_orders ("
          "id INT PRIMARY KEY, user_id INT NOT NULL, note VARCHAR(255) NULL, "
          "CONSTRAINT fk_restore_orders_user FOREIGN KEY (user_id) "
          "REFERENCES restore_users(id))")
    check("建表 restore_orders（含外键）", r.get("ok") is True, r.get("error", ""))

    # 覆盖：中文、NULL、空串、制表符/换行/反斜杠
    tricky = "第一行\t制表\n第二行\\结尾"
    r = q("INSERT INTO restore_users VALUES (?,?,?,?,?)",
          ["1", "张三", "z@example.com", tricky, "12.34"])
    check("插入 users#1（转义字符）", r.get("ok") is True, r.get("error", ""))
    r = q("INSERT INTO restore_users VALUES (2,'李四',NULL,NULL,0.00)")
    check("插入 users#2（NULL）", r.get("ok") is True, r.get("error", ""))
    q("INSERT INTO restore_users VALUES (?,?,?,?,?)",
      ["3", "空串测试", "", "", "99.90"])
    for i, uid in enumerate(["1", "1", "2"], start=1):
        q("INSERT INTO restore_orders VALUES (?,?,?)",
          [str(i), uid, f"订单{i}"])
    users_before, orders_before = count("restore_users"), count("restore_orders")
    check("源数据行数", users_before == 3 and orders_before == 3,
          f"users={users_before} orders={orders_before}")

    # ---- 备份 ----
    print("\n[F5] 备份到既有目录结构")
    shutil.rmtree(BASE, ignore_errors=True)
    r, _ = post("/api/backup/schema", {"connection_id": CONN,
                                       "schema": DB, "output_dir": BASE})
    check("F5 备份", r.get("ok") is True and r.get("tables") == 2,
          f"tables={r.get('tables')} rows={r.get('rows')} bytes={r.get('bytes')}")
    check("F5 产物齐全",
          os.path.exists(f"{BASE}/manifest.json") and
          os.path.exists(f"{BASE}/schema/restore_orders.sql") and
          os.path.exists(f"{BASE}/data/restore_users.tsv.gz"))

    # ---- 删除两张表 ----
    print("\n[F6] 删除目标对象")
    q("DROP TABLE restore_orders")
    q("DROP TABLE restore_users")
    check("F6 两表已删除",
          not exists("restore_orders") and not exists("restore_users"))

    # ---- dry_run：只统计，不落库 ----
    print("\n[F7] dry_run")
    r, code = post("/api/backup/restore", {"connection_id": CONN, "dir": BASE,
                                           "dry_run": True})
    check("F7 dry_run 成功", code == 200 and r.get("ok") is True, str(r)[:300])
    check("F7 返回语句数", r.get("statements", 0) >= 8,
          f"statements={r.get('statements')} rows={r.get('rows')}")
    check("F7 逐对象为 planned",
          all(o["status"] == "planned" for o in r.get("objects", [])) and
          len(r.get("objects", [])) == 4,
          str([(o["object"], o["kind"], o["status"]) for o in r.get("objects", [])]))
    check("F7 未落库", not exists("restore_orders") and not exists("restore_users"))

    # ---- 正式还原 ----
    print("\n[F8] 正式还原")
    r, code = post("/api/backup/restore", {"connection_id": CONN, "dir": BASE})
    check("F8 还原成功", code == 200 and r.get("ok") is True, str(r)[:400])
    check("F8 返回字段", r.get("statements", 0) > 0 and "elapsed_ms" in r,
          f"statements={r.get('statements')} elapsed_ms={r.get('elapsed_ms')}")
    objs = objects_of(r)
    check("F8 逐对象全 ok",
          len(objs) == 4 and all(o["status"] == "ok" for o in objs.values()),
          str([(k[0], k[1], v["status"]) for k, v in objs.items()]))

    users_after, orders_after = count("restore_users"), count("restore_orders")
    check("F8 行数一致", users_after == users_before and orders_after == orders_before,
          f"users {users_before}->{users_after}, orders {orders_before}->{orders_after}")

    r = q("SELECT `name`, `bio`, `amount` FROM restore_users WHERE id=1")
    row = r["rows"][0] if r.get("ok") and r.get("rows") else []
    check("F8 中文/转义字符还原",
          row and row[0] == "张三" and row[1] == tricky and row[2] == "12.34",
          repr(row))
    r = q("SELECT COUNT(*) FROM restore_users WHERE id=2 AND bio IS NULL AND email IS NULL")
    check("F8 NULL 还原", r.get("ok") and r["rows"][0][0] == "1")
    r = q("SELECT COUNT(*) FROM restore_users WHERE id=3 AND bio='' AND email=''")
    check("F8 空串未被当成 NULL", r.get("ok") and r["rows"][0][0] == "1")
    r = q("SELECT COUNT(*) FROM restore_orders o JOIN restore_users u "
          "ON o.user_id=u.id")
    check("F8 外键数据一致", r.get("ok") and r["rows"][0][0] == "3")

    # ---- overwrite=false 冲突：409，且一个对象都不动 ----
    print("\n[F9] overwrite=false 冲突")
    r = q("INSERT INTO restore_users VALUES (99,'哨兵','s@t.com',NULL,'1.00')")
    check("F9 写入哨兵行", r.get("ok") is True, r.get("error", ""))
    before = (count("restore_users"), count("restore_orders"))
    r, code = post("/api/backup/restore", {"connection_id": CONN, "dir": BASE,
                                           "overwrite": False})
    check("F9 HTTP 409", code == 409, f"status={code}")
    check("F9 ok=false", r.get("ok") is False)
    check("F9 冲突列表",
          set(r.get("conflicts", [])) == {"restore_users", "restore_orders"},
          str(r.get("conflicts")))
    check("F9 未执行任何语句", r.get("statements") == 0)
    check("F9 数据未变", (count("restore_users"), count("restore_orders")) == before,
          f"{before} -> {(count('restore_users'), count('restore_orders'))}")
    r = q("SELECT COUNT(*) FROM restore_users WHERE id=99")
    check("F9 哨兵行仍在", r.get("ok") and r["rows"][0][0] == "1")

    # ---- 部分失败：逐对象如实上报 ----
    print("\n[F10] 部分失败")
    shutil.rmtree(BAD, ignore_errors=True)
    shutil.copytree(BASE, BAD)
    data_path = f"{BAD}/data/restore_orders.tsv.gz"
    with gzip.open(data_path, "rt", encoding="utf-8") as f:
        lines = f.read().splitlines()
    with gzip.open(data_path, "wt", encoding="utf-8") as f:
        f.write(lines[0] + "\n")            # 表头保持
        f.write(lines[1] + "\textra_cell\n")  # 列数不匹配
    q("DROP TABLE restore_orders")
    q("DROP TABLE restore_users")
    r, code = post("/api/backup/restore", {"connection_id": CONN, "dir": BAD})
    objs = objects_of(r)
    check("F10 整体 ok=false", r.get("ok") is False, f"status={code}")
    check("F10 users 数据成功", objs.get(("restore_users", "data"), {}).get("status") == "ok",
          str(objs.get(("restore_users", "data"))))
    bad = objs.get(("restore_orders", "data"), {})
    check("F10 orders 数据失败且有原因",
          bad.get("status") == "failed" and bad.get("error"),
          str(bad))
    check("F10 结构已建好但失败数据未写入",
          exists("restore_orders") and count("restore_orders") == 0,
          f"orders={count('restore_orders')}")

    # ---- overwrite=true 覆盖还原，恢复干净状态 ----
    print("\n[F11] overwrite=true")
    r, code = post("/api/backup/restore", {"connection_id": CONN, "dir": BASE,
                                           "overwrite": True})
    check("F11 覆盖还原成功", code == 200 and r.get("ok") is True, str(r)[:400])
    check("F11 行数回到备份值", count("restore_users") == 3 and
          count("restore_orders") == 3,
          f"users={count('restore_users')} orders={count('restore_orders')}")
    check("F11 原目标额外行被覆盖", q("SELECT COUNT(*) FROM restore_users WHERE id=99")
          ["rows"][0][0] == "0")
    objs = objects_of(r)
    check("F11 逐对象全 ok",
          len(objs) == 4 and all(o["status"] == "ok" for o in objs.values()),
          str([(k[0], k[1], v["status"]) for k, v in objs.items()]))

    # ---- 参数校验 ----
    print("\n[F12] 参数与目录校验")
    r, code = post("/api/backup/restore", {"connection_id": CONN})
    check("F12 缺 dir -> 400", code == 400 and r.get("ok") is False, f"status={code}")
    r, code = post("/api/backup/restore", {"connection_id": CONN,
                                           "dir": "/tmp/uv_no_such_backup"})
    check("F12 非备份目录 -> 失败", r.get("ok") is False and r.get("error"), str(r)[:200])


if __name__ == "__main__":
    try:
        main()
    except Exception:
        traceback.print_exc()
        FAIL.append("脚本异常中断")
    print("\n" + "=" * 66)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    if FAIL:
        print("失败:")
        for f in FAIL:
            print("  ✗", f)
    print("=" * 66)
    sys.exit(1 if FAIL else 0)
