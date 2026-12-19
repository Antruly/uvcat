#!/usr/bin/env python3
"""事件定义编辑（issue #114）验收 —— 验证 EVENT 名称按请求 schema 限定：

  1. action=create 新建事件落在请求 schema（连接默认库不是目标 schema）；
  2. GET /api/meta/events 取回未限定事件名的 CREATE 定义，改 COMMENT 后
     用 definition 保存 → SQL 必须限定为 `schema`.`name`，且保存成功；
  3. 回读确认 COMMENT 已更新；
  4. 已限定定义（schema.name / `schema`.`name`）不重复限定；
  5. action=create + 完整未限定 definition 也落在请求 schema；
  6. 失败时保留 MySQL 原始错误（HTTP 200，ok:false）。

 依赖：
   - uvcat 已启动（UVCAT_API，默认 http://127.0.0.1:8730）
   - MySQL 127.0.0.1:3306 dev / UVCAT_MYSQL_PASSWORD，默认库 devdb
"""
from verify_creds import cred as _vc
import json
import os
import sys
import time
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
PASS, FAIL = [], []


def post(path, payload):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return json.loads(raw)
        except Exception:
            return {"ok": False, "error": raw[:300]}


def get(path):
    with urllib.request.urlopen(API + path, timeout=120) as r:
        return json.loads(r.read().decode("utf-8"))


def q(conn, sql):
    return post("/api/query", {"connection_id": conn, "sql": sql})


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))


def events_of(conn, schema):
    r = get(f"/api/meta/events?connection_id={conn}&schema={schema}")
    return r.get("events", []) if r.get("ok") else []


def find_event(events, name):
    for e in events:
        if e.get("name", "").upper() == name.upper():
            return e
    return None


def replace_comment(ddl, new_comment):
    marker = " COMMENT '"
    i = ddl.find(marker)
    if i >= 0:
        j = ddl.find("'", i + len(marker))
        # SHOW CREATE EVENT 的 COMMENT 可能含转义单引号，做简单反转义扫描
        while j >= 0 and j > i + len(marker) and ddl[j - 1] == "\\":
            j = ddl.find("'", j + 1)
        if j >= 0:
            return ddl[:i] + marker + new_comment + ddl[j:]
    do_pos = ddl.find(" DO ")
    if do_pos >= 0:
        return ddl[:do_pos] + " COMMENT '" + new_comment + "'" + ddl[do_pos:]
    return ddl


def main():
    ts = int(time.time())
    schema = f"cc_ev114_{ts}"
    ev_main = "ev_main_114"
    ev_def = "ev_def_114"
    ev_qual = "ev_qual_114"
    conn = None

    r = post("/api/connect", {
        "kind": "mysql", "host": "127.0.0.1", "port": 3306,
        "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
        "database": "devdb"})
    if not r.get("ok") or not r.get("connection_id"):
        print("FAIL 连不上 MySQL（127.0.0.1:3306 dev/devdb）：", r.get("error"))
        return 1
    conn = r["connection_id"]
    check("MySQL 连接（默认库 devdb）", True, conn)

    try:
        r = q(conn, f"CREATE DATABASE `{schema}`")
        check(f"创建临时库 {schema}", r.get("ok") is True, str(r.get("error", ""))[:120])
        if not r.get("ok"):
            return 1

        # 1. action=create 在请求 schema 建事件
        r = post("/api/alter/event", {
            "connection_id": conn, "schema": schema, "name": ev_main,
            "action": "create", "schedule": "EVERY 1 DAY",
            "body": "SELECT 1", "comment": "init_114"})
        sql0 = (r.get("sql") or [""])[0]
        check("action=create 事件 SQL 限定到请求 schema",
              r.get("ok") is True and f"`{schema}`.`{ev_main}`" in sql0,
              sql0)
        check("action=create 实际落到请求 schema",
              find_event(events_of(conn, schema), ev_main) is not None)

        # 2. GET /api/meta/events 取定义，改 COMMENT 后保存
        ev = find_event(events_of(conn, schema), ev_main)
        ddl = ev.get("ddl", "") if ev else ""
        check("meta/events 返回未限定 CREATE 定义",
              isinstance(ddl, str) and "CREATE " in ddl and
              f"EVENT `{ev_main}`" in ddl and f"`{schema}`" not in ddl,
              ddl[:160])
        ddl2 = replace_comment(ddl, "updated_114")
        r = post("/api/alter/event", {
            "connection_id": conn, "schema": schema, "name": ev_main,
            "definition": ddl2})
        sql0 = (r.get("sql") or [""])[0]
        check("definition 保存成功并限定事件名",
              r.get("ok") is True and
              f"`{schema}`.`{ev_main}`" in sql0 and
              f"`{schema}`.`{schema}`" not in sql0,
              sql0)
        check("SQL 保留 ALTER 语义", sql0.upper().startswith("ALTER "), sql0[:60])

        # 3. 回读确认 COMMENT 已更新
        ev = find_event(events_of(conn, schema), ev_main)
        check("回读 COMMENT 已更新",
              ev is not None and ev.get("comment") == "updated_114",
              str(ev.get("comment") if ev else None))

        # 4. 已限定定义不重复限定
        ev = find_event(events_of(conn, schema), ev_main)
        ddl_q = replace_comment(ev.get("ddl", ""), "qualified_114")
        ddl_q = ddl_q.replace(f"EVENT `{ev_main}`",
                              f"EVENT `{schema}`.`{ev_main}`", 1)
        r = post("/api/alter/event", {
            "connection_id": conn, "schema": schema, "name": ev_main,
            "definition": ddl_q})
        sql0 = (r.get("sql") or [""])[0]
        check("已限定定义保存成功且不重复限定",
              r.get("ok") is True and
              f"`{schema}`.`{ev_main}`" in sql0 and
              f"`{schema}`.`{schema}`" not in sql0,
              sql0)
        ev = find_event(events_of(conn, schema), ev_main)
        check("已限定定义回读 COMMENT 已更新",
              ev is not None and ev.get("comment") == "qualified_114",
              str(ev.get("comment") if ev else None))

        # 5. action=create + 完整未限定 definition 落在请求 schema
        r = post("/api/alter/event", {
            "connection_id": conn, "schema": schema, "name": ev_def,
            "action": "create",
            "definition": f"CREATE EVENT `{ev_def}` ON SCHEDULE EVERY 1 DAY "
                          "DISABLE COMMENT 'from_def_114' DO SELECT 1"})
        sql0 = (r.get("sql") or [""])[0]
        check("action=create 完整 definition 限定到请求 schema",
              r.get("ok") is True and f"`{schema}`.`{ev_def}`" in sql0 and
              f"`{schema}`.`{schema}`" not in sql0,
              sql0)
        check("完整 definition 事件在请求 schema 可见",
              find_event(events_of(conn, schema), ev_def) is not None)
        r = q(conn, "SELECT EVENT_SCHEMA, EVENT_NAME FROM "
                    "information_schema.EVENTS WHERE EVENT_SCHEMA = "
                    f"'{schema}' AND EVENT_NAME = '{ev_def}'")
        rows = r.get("rows") or []
        check("information_schema 确认事件落在请求 schema",
              r.get("ok") is True and len(rows) == 1 and rows[0][0] == schema,
              str(rows)[:160])

        # 6. 已限定的 CREATE definition 也不重复限定（preview）
        r = post("/api/alter/event", {
            "connection_id": conn, "schema": schema, "name": ev_qual,
            "action": "create", "preview": True,
            "definition": f"CREATE EVENT `{schema}`.`{ev_qual}` ON SCHEDULE "
                          "EVERY 1 DAY DISABLE DO SELECT 1"})
        sql0 = (r.get("sql") or [""])[0]
        check("已限定 CREATE definition 不重复限定",
              r.get("ok") is True and f"`{schema}`.`{ev_qual}`" in sql0 and
              f"`{schema}`.`{schema}`" not in sql0,
              sql0)

        # 7. 失败时原样保留 MySQL 错误（HTTP 200，ok:false）
        r = post("/api/alter/event", {
            "connection_id": conn, "schema": schema, "name": ev_main,
            "definition": f"CREATE EVENT `{ev_main}` ON SCHEDULE "
                          "NOT_A_SCHEDULE DO SELECT 1"})
        err = str(r.get("error", ""))
        check("错误保留原样（ok:false + MySQL 原文）",
              r.get("ok") is False and ("syntax" in err.lower() or
                                        "schedule" in err.lower()),
              err[:160])
    finally:
        # 5. 清理：删事件、删临时库、断连接
        if conn:
            for name in (ev_main, ev_def, ev_qual):
                q(conn, f"DROP EVENT IF EXISTS `{schema}`.`{name}`")
            r = q(conn, f"DROP DATABASE IF EXISTS `{schema}`")
            if not r.get("ok"):
                print(f"  遗留临时库：{schema}（DROP 失败：{r.get('error')}）")
            else:
                print(f"  已清理临时库 {schema}")
            post("/api/disconnect", {"connection_id": conn})

    print(f"\nPASS {len(PASS)}  FAIL {len(FAIL)}")
    return 0 if not FAIL else 1


if __name__ == "__main__":
    sys.exit(main())
