#!/usr/bin/env python3
"""对象定义编辑验收（视图 / 例程 / 触发器 / 事件）

接口：
  POST /api/alter/view     {connection_id, schema, name, select, preview?}
  POST /api/alter/routine  {connection_id, schema, name, type?, definition?,
                            params?, returns?, body?, characteristics?, preview?}
  POST /api/alter/trigger  {connection_id, schema, name, definition?,
                            timing?, event?, table?, statement?, preview?}
  POST /api/alter/event    {connection_id, schema, name, action?,
                            definition?, schedule?, body?, comment?,
                            enabled?, preview?}   （仅 MySQL/MariaDB）

覆盖 MySQL（视图/例程/触发器/事件全流程 + 校验）、PostgreSQL（视图/函数/触发器）、
SQLite（视图/触发器事务内 DROP+CREATE，例程/事件 UNSUPPORTED）、
PG 事件 UNSUPPORTED、Redis 全部 UNSUPPORTED。
"""
from verify_creds import cred as _vc
import json
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
ROOT_MYSQL = {'kind': 'mysql', 'host': '127.0.0.1', 'port': 3306, 'user': 'root', 'password': _vc('UVDB_MYSQL_ROOT_PASS'), 'database': 'mysql'}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_obj_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
SQLSERVER = {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
             "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"), "database": "master"}
ORACLE = {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
          "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
          "database": "ORCLPDB"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"], ROOT_MYSQL["password"], PG["password"],
           SQLSERVER["password"], ORACLE["password"]]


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


def rows(cid, sql):
    r = q(cid, sql)
    return r.get("rows") if r.get("ok") else None


def alter_obj(kind, cid, schema, name, **kw):
    payload = {"connection_id": cid, "schema": schema, "name": name}
    payload.update(kw)
    return post(f"/api/alter/{kind}", payload)[2]


def teardown(cid, drops):
    if cid:
        for sql in drops:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("对象定义编辑验收（视图 / 例程 / 触发器 / 事件）")
print("=" * 66)

# ======================= MySQL =======================
print("\n[M] MySQL")
st, raw, cc = post("/api/connect", ROOT_MYSQL)
if not check("M0 连接 MySQL(root)", cc.get("ok") is True, raw[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = cc["connection_id"]
S = "uvcat_test"
V, P, T, TRG, EV = "uv_obj_v", "uv_obj_proc", "uv_obj_fn", "uv_obj_trg", "uv_obj_ev"
for sql in [
    f"DROP EVENT IF EXISTS {S}.{EV}",
    f"DROP TRIGGER IF EXISTS {S}.{TRG}",
    f"DROP VIEW IF EXISTS {S}.{V}",
    f"DROP PROCEDURE IF EXISTS {S}.{P}",
    f"DROP FUNCTION IF EXISTS {S}.{T}",
    "DROP TABLE IF EXISTS uvcat_test.uv_obj_tbl",
    "CREATE TABLE uvcat_test.uv_obj_tbl (id INT PRIMARY KEY, v INT)",
    "INSERT INTO uvcat_test.uv_obj_tbl VALUES (1,10),(2,20)",
    f"CREATE VIEW {S}.{V} AS SELECT id, v FROM uvcat_test.uv_obj_tbl",
    f"CREATE PROCEDURE {S}.{P}(IN x INT) BEGIN SELECT x + 1 AS r; END",
    f"CREATE FUNCTION {S}.{T}(x INT) RETURNS INT DETERMINISTIC RETURN x + 1",
    f"CREATE TRIGGER {S}.{TRG} BEFORE INSERT ON {S}.uv_obj_tbl "
    f"FOR EACH ROW SET NEW.v = NEW.v",
    f"CREATE EVENT {S}.{EV} ON SCHEDULE EVERY 1 DAY DISABLE DO SELECT 1",
]:
    q(cid, sql)

# M1 view
r = alter_obj("view", cid, S, V,
              select="SELECT id, v * 2 AS v2 FROM uvcat_test.uv_obj_tbl", preview=True)
check("M1 视图预览：CREATE OR REPLACE VIEW + 新 SELECT",
      r.get("ok") is True and len(r.get("sql", [])) == 1 and
      "CREATE OR REPLACE VIEW `uvcat_test`.`uv_obj_v` AS SELECT id, v * 2 AS v2" in
      r["sql"][0] and r.get("preview") is True, str(r)[:260])
check("M1 预览不改定义",
      rows(cid, f"SELECT * FROM {S}.{V} ORDER BY id") is not None and
      [c["name"] for c in q(cid, f"SELECT * FROM {S}.{V} WHERE 1=0")["columns"]] ==
      ["id", "v"], str(rows(cid, f"SELECT * FROM {S}.{V}")))
r = alter_obj("view", cid, S, V,
              select="SELECT id, v * 2 AS v2 FROM uvcat_test.uv_obj_tbl")
cols = [c["name"] for c in q(cid, f"SELECT * FROM {S}.{V} WHERE 1=0")
        .get("columns", [])]
check("M1 视图改定义生效",
      r.get("ok") is True and cols == ["id", "v2"],
      str(r)[:200] + " " + str(cols))
r = alter_obj("view", cid, S, "no_such_view", select="SELECT 1")
check("M1 视图不存在 → not_found",
      r.get("ok") is False and r.get("code") == "not_found", str(r)[:200])
r = alter_obj("view", cid, S, V, select="  ")
check("M1 空 SELECT → invalid_request",
      r.get("ok") is False and r.get("code") == "invalid_request", str(r)[:200])

# M2 routine (procedure + function)
r = alter_obj("routine", cid, S, P, type="PROCEDURE",
              definition=f"CREATE PROCEDURE {S}.{P}(IN x INT) "
                         f"BEGIN SELECT x + 2 AS r; END", preview=True)
check("M2 例程预览：DROP PROCEDURE IF EXISTS + CREATE",
      r.get("ok") is True and len(r.get("sql", [])) == 2 and
      r["sql"][0].startswith("DROP PROCEDURE IF EXISTS") and
      "SELECT x + 2" in r["sql"][1], str(r)[:260])
r = alter_obj("routine", cid, S, P, type="PROCEDURE",
              definition=f"CREATE PROCEDURE {S}.{P}(IN x INT) "
                         f"BEGIN SELECT x + 2 AS r; END")
meta_r = get(f"/api/meta/routines?connection_id={cid}&schema={S}")[2]
dll = [x.get("ddl", "") for x in meta_r.get("routines", [])
       if x.get("name") == P]
check("M2 存储过程修改生效（元数据 DDL 含新 body）",
      r.get("ok") is True and dll and "x + 2" in dll[0],
      str(r)[:200] + " " + str(dll)[:160])
r = alter_obj("routine", cid, S, T, type="FUNCTION",
              definition=f"CREATE FUNCTION {S}.{T}(x INT) RETURNS INT "
                         f"DETERMINISTIC RETURN x + 10")
res = rows(cid, f"SELECT {S}.{T}(5)")
check("M2 函数修改生效（返回 15）",
      r.get("ok") is True and res == [["15"]], str(r)[:220] + " " + str(res))
r = alter_obj("routine", cid, S, "no_such_routine",
              type="PROCEDURE", body="BEGIN SELECT 1; END")
check("M2 例程不存在 → not_found",
      r.get("ok") is False and r.get("code") == "not_found", str(r)[:200])
r = alter_obj("routine", cid, S, P, type="PROCEDURE")
check("M2 缺 definition 且缺 body → invalid_request",
      r.get("ok") is False and r.get("code") == "invalid_request", str(r)[:200])
r = alter_obj("routine", cid, S, P, type="PROCEDURE", definition="BOGUS SQL")
check("M2 definition 非 CREATE/ALTER 开头 → invalid_request",
      r.get("ok") is False and r.get("code") == "invalid_request", str(r)[:200])

# M3 trigger
r = alter_obj("trigger", cid, S, TRG,
              definition=f"CREATE TRIGGER {S}.{TRG} BEFORE INSERT ON "
                         f"{S}.uv_obj_tbl FOR EACH ROW SET NEW.v = NEW.v + 1",
              preview=True)
check("M3 触发器预览：DROP TRIGGER + CREATE TRIGGER",
      r.get("ok") is True and len(r.get("sql", [])) == 2 and
      "DROP TRIGGER IF EXISTS" in r["sql"][0] and
      "NEW.v + 1" in r["sql"][1], str(r)[:260])
r = alter_obj("trigger", cid, S, TRG,
              definition=f"CREATE TRIGGER {S}.{TRG} BEFORE INSERT ON "
                         f"{S}.uv_obj_tbl FOR EACH ROW SET NEW.v = NEW.v + 1")
q(cid, "INSERT INTO uvcat_test.uv_obj_tbl VALUES (3, 5)")
got = rows(cid, "SELECT v FROM uvcat_test.uv_obj_tbl WHERE id=3")
check("M3 触发器修改生效（插入 5 → 6）",
      r.get("ok") is True and got == [["6"]], str(r)[:220] + " " + str(got))
r = alter_obj("trigger", cid, S, TRG,
              statement="SET NEW.v = NEW.v + 2")
q(cid, "INSERT INTO uvcat_test.uv_obj_tbl VALUES (4, 5)")
got = rows(cid, "SELECT v FROM uvcat_test.uv_obj_tbl WHERE id=4")
check("M3 触发器局部字段修改（statement，5 → 7）",
      r.get("ok") is True and got == [["7"]], str(r)[:220] + " " + str(got))
r2 = alter_obj("trigger", cid, S, "no_such_trigger", definition="CREATE TRIGGER x")
check("M3 触发器不存在 → not_found",
      r2.get("ok") is False and r2.get("code") == "not_found", str(r2)[:200])

# M3b 触发器新建 / 删除（结构化字段与完整 definition）
TRG_NEW = TRG + "_new"
r = alter_obj("trigger", cid, S, TRG_NEW, action="create", timing="BEFORE",
              event="INSERT", table="uv_obj_tbl",
              statement="SET NEW.v = NEW.v + 5", preview=True)
check("M3b 触发器新建预览：单条 CREATE TRIGGER",
      r.get("ok") is True and len(r.get("sql", [])) == 1 and
      f"CREATE TRIGGER `{S}`.`{TRG_NEW}` BEFORE INSERT ON `{S}`.`uv_obj_tbl`" in
      r["sql"][0], str(r)[:260])
r = alter_obj("trigger", cid, S, TRG_NEW, action="create", timing="BEFORE",
              event="INSERT", table="uv_obj_tbl",
              statement="SET NEW.v = NEW.v + 5")
q(cid, "INSERT INTO uvcat_test.uv_obj_tbl VALUES (5, 10)")
got = rows(cid, "SELECT v FROM uvcat_test.uv_obj_tbl WHERE id=5")
check("M3b 触发器新建生效（10 +2 +5 → 17）",
      r.get("ok") is True and got == [["17"]], str(r)[:220] + " " + str(got))
lst = get(f"/api/meta/triggers?connection_id={cid}&schema={S}")[2]
newtr = [t for t in lst.get("triggers", []) if t.get("name") == TRG_NEW]
check("M3b 触发器列表含完整 ddl",
      lst.get("ok") is True and newtr and "CREATE" in newtr[0].get("ddl", ""),
      str(lst)[:240])
r = alter_obj("trigger", cid, S, TRG_NEW, action="create",
              definition=f"CREATE TRIGGER {S}.{TRG_NEW} BEFORE INSERT ON {S}.uv_obj_tbl "
                         f"FOR EACH ROW SET NEW.v = NEW.v")
check("M3b 重名新建 → invalid_request",
      r.get("ok") is False and r.get("code") == "invalid_request", str(r)[:200])
r = alter_obj("trigger", cid, S, TRG_NEW, action="drop", preview=True)
check("M3b 触发器删除预览：DROP TRIGGER",
      r.get("ok") is True and r.get("sql") ==
      [f"DROP TRIGGER IF EXISTS `{S}`.`{TRG_NEW}`"], str(r)[:220])
r = alter_obj("trigger", cid, S, TRG_NEW, action="drop")
lst = get(f"/api/meta/triggers?connection_id={cid}&schema={S}")[2]
check("M3b 触发器删除生效（列表不再含新触发器）",
      r.get("ok") is True and
      not [t for t in lst.get("triggers", []) if t.get("name") == TRG_NEW],
      str(r)[:200] + " " + str(lst)[:160])
r = alter_obj("trigger", cid, S, TRG_NEW, action="drop")
check("M3b 删除不存在的触发器 → not_found",
      r.get("ok") is False and r.get("code") == "not_found", str(r)[:200])

# M4 event
r = alter_obj("event", cid, S, EV, action="enable", preview=True)
check("M4 事件 enable 预览：ALTER EVENT ... ENABLE",
      r.get("ok") is True and r.get("sql") ==
      [f"ALTER EVENT `{S}`.`{EV}` ENABLE"], str(r)[:220])
r = alter_obj("event", cid, S, EV, action="enable")
ev = [e for e in get(f"/api/meta/events?connection_id={cid}&schema={S}")[2]
      .get("events", []) if e.get("name") == EV]
check("M4 事件启用生效（status ENABLED）",
      r.get("ok") is True and ev and ev[0].get("status") == "ENABLED",
      str(r)[:180] + " " + str(ev)[:120])
r = alter_obj("event", cid, S, EV, action="disable")
ev = [e for e in get(f"/api/meta/events?connection_id={cid}&schema={S}")[2]
      .get("events", []) if e.get("name") == EV]
check("M4 事件停用生效（status DISABLED）",
      r.get("ok") is True and ev and ev[0].get("status") == "DISABLED",
      str(r)[:180] + " " + str(ev)[:120])
r = alter_obj("event", cid, S, EV, action="bogus")
check("M4 非法 action → invalid_request",
      r.get("ok") is False and r.get("code") == "invalid_request", str(r)[:200])
r = alter_obj("event", cid, S, EV,
              definition=f"CREATE EVENT `{S}`.`{EV}` ON SCHEDULE EVERY 2 DAY "
                         f"DISABLE DO SELECT 2", preview=True)
check("M4 事件 definition：CREATE → ALTER 变换",
      r.get("ok") is True and len(r.get("sql", [])) == 1 and
      r["sql"][0].startswith(f"ALTER EVENT `{S}`.`{EV}` ON SCHEDULE EVERY 2 DAY"),
      str(r)[:240])
r = alter_obj("event", cid, S, EV,
              definition=f"CREATE EVENT `{S}`.`{EV}` ON SCHEDULE EVERY 2 DAY "
                         f"DISABLE DO SELECT 2")
check("M4 事件定义修改生效", r.get("ok") is True, str(r)[:220])
r = alter_obj("event", cid, S, EV, body="SELECT 3", preview=True)
check("M4 事件局部 body 修改预览",
      r.get("ok") is True and r.get("sql") ==
      [f"ALTER EVENT `{S}`.`{EV}` DO SELECT 3"], str(r)[:220])
r = alter_obj("event", cid, S, "no_such_event", action="enable")
check("M4 事件不存在 → not_found",
      r.get("ok") is False and r.get("code") == "not_found", str(r)[:200])
r = alter_obj("event", cid, S, EV)
check("M4 事件无变更项 → invalid_request",
      r.get("ok") is False and r.get("code") == "invalid_request", str(r)[:200])

teardown(cid, [
    f"DROP EVENT IF EXISTS {S}.{EV}",
    f"DROP TRIGGER IF EXISTS {S}.{TRG}",
    f"DROP VIEW IF EXISTS {S}.{V}",
    f"DROP PROCEDURE IF EXISTS {S}.{P}",
    f"DROP FUNCTION IF EXISTS {S}.{T}",
    "DROP TABLE IF EXISTS uvcat_test.uv_obj_tbl",
])

# ======================= PostgreSQL =======================
print("\n[P] PostgreSQL")
st, raw, pc = post("/api/connect", PG)
if check("P0 连接 PG", pc.get("ok") is True, raw[:160]):
    pcid = pc["connection_id"]
    PS = "public"
    PV, PF, PTAB, PTRG = "uv_pg_v", "uv_pg_fn", "uv_pg_tbl", "uv_pg_trg"
    for sql in [
        f"DROP TABLE IF EXISTS {PS}.{PTAB} CASCADE",
        f"DROP VIEW IF EXISTS {PS}.{PV}",
        f"DROP FUNCTION IF EXISTS {PS}.{PF}(int)",
        f"DROP FUNCTION IF EXISTS {PS}.{PF}_trig()",
        f"CREATE TABLE {PS}.{PTAB} (id int PRIMARY KEY, v int)",
        f"INSERT INTO {PS}.{PTAB} VALUES (1,10),(2,20)",
        f"CREATE VIEW {PS}.{PV} AS SELECT id, v FROM {PS}.{PTAB}",
        f"CREATE FUNCTION {PS}.{PF}(x int) RETURNS int LANGUAGE sql "
        f"AS $$ SELECT x + 1 $$",
        f"CREATE FUNCTION {PS}.{PF}_trig() RETURNS trigger LANGUAGE plpgsql "
        f"AS $$ BEGIN NEW.v := NEW.v + 1; RETURN NEW; END $$",
        f"CREATE TRIGGER {PTRG} BEFORE INSERT ON {PS}.{PTAB} "
        f"FOR EACH ROW EXECUTE FUNCTION {PS}.{PF}_trig()",
    ]:
        q(pcid, sql)
    r = alter_obj("view", pcid, PS, PV,
                  select=f"SELECT id, v * 3 AS v FROM {PS}.{PTAB}", preview=True)
    check("P1 PG 视图预览：CREATE OR REPLACE VIEW",
          r.get("ok") is True and "CREATE OR REPLACE VIEW" in r["sql"][0],
          str(r)[:240])
    r = alter_obj("view", pcid, PS, PV,
                  select=f"SELECT id, v * 3 AS v FROM {PS}.{PTAB}")
    vals = rows(pcid, f"SELECT v FROM {PS}.{PV} WHERE id=1")
    check("P1 PG 视图修改生效（v 变为 30）",
          r.get("ok") is True and vals == [["30"]],
          str(r)[:180] + " " + str(vals))
    r = alter_obj("routine", pcid, PS, PF, type="FUNCTION",
                  definition=f"CREATE FUNCTION {PS}.{PF}(x int) RETURNS int "
                             f"LANGUAGE sql AS $$ SELECT x + 10 $$")
    got = rows(pcid, f"SELECT {PS}.{PF}(5)")
    check("P2 PG 函数修改（CREATE → CREATE OR REPLACE，返回 15）",
          r.get("ok") is True and "CREATE OR REPLACE FUNCTION" in r["sql"][0] and
          got == [["15"]], str(r)[:220] + " " + str(got))
    r = alter_obj("trigger", pcid, PS, PTRG,
                  definition=f"CREATE TRIGGER {PTRG} BEFORE INSERT ON {PS}.{PTAB} "
                             f"FOR EACH ROW EXECUTE FUNCTION {PS}.{PF}_trig()")
    q(pcid, f"INSERT INTO {PS}.{PTAB} VALUES (3, 5)")
    got = rows(pcid, f"SELECT v FROM {PS}.{PTAB} WHERE id=3")
    check("P3 PG 触发器改定义（CREATE OR REPLACE TRIGGER，触发 +1）",
          r.get("ok") is True and "CREATE OR REPLACE TRIGGER" in r["sql"][0] and
          got == [["6"]], str(r)[:220] + " " + str(got))
    r = alter_obj("event", pcid, PS, "anything", action="enable")
    check("P4 PG 事件 → UNSUPPORTED",
          r.get("ok") is False and r.get("code") == "UNSUPPORTED", str(r)[:180])
    teardown(pcid, [f"DROP TABLE IF EXISTS {PS}.{PTAB} CASCADE",
                    f"DROP VIEW IF EXISTS {PS}.{PV}",
                    f"DROP FUNCTION IF EXISTS {PS}.{PF}(int)",
                    f"DROP FUNCTION IF EXISTS {PS}.{PF}_trig()"])

# ======================= SQLite =======================
print("\n[S] SQLite")
st, raw, sc = post("/api/connect", SQLITE)
if check("S0 连接 SQLite", sc.get("ok") is True, raw[:160]):
    scid = sc["connection_id"]
    for sql in ["DROP TRIGGER IF EXISTS uv_sq_trg", "DROP VIEW IF EXISTS uv_sq_v",
                "DROP TABLE IF EXISTS uv_sq_tbl",
                "CREATE TABLE uv_sq_tbl (id INTEGER PRIMARY KEY, v INTEGER)",
                "INSERT INTO uv_sq_tbl VALUES (1,10)",
                "CREATE VIEW uv_sq_v AS SELECT id, v FROM uv_sq_tbl",
                "CREATE TRIGGER uv_sq_trg AFTER INSERT ON uv_sq_tbl "
                "BEGIN UPDATE uv_sq_tbl SET v = v + 1 WHERE id = NEW.id; END"]:
        q(scid, sql)
    r = alter_obj("view", scid, "main", "uv_sq_v",
                  select="SELECT id, v * 5 AS v5 FROM uv_sq_tbl", preview=True)
    check("S1 SQLite 视图预览：DROP + CREATE 两步",
          r.get("ok") is True and len(r["sql"]) == 2 and
          r["sql"][0].startswith("DROP VIEW IF EXISTS") and
          r["sql"][1].startswith("CREATE VIEW"), str(r)[:240])
    r = alter_obj("view", scid, "main", "uv_sq_v",
                  select="SELECT id, v * 5 AS v5 FROM uv_sq_tbl")
    cols = [c["name"] for c in q(scid, "SELECT * FROM uv_sq_v WHERE 1=0")
            .get("columns", [])]
    check("S1 SQLite 视图改定义生效", r.get("ok") is True and cols == ["id", "v5"],
          str(r)[:200] + " " + str(cols))
    r = alter_obj("trigger", scid, "main", "uv_sq_trg",
                  definition="CREATE TRIGGER uv_sq_trg AFTER INSERT ON uv_sq_tbl "
                             "BEGIN UPDATE uv_sq_tbl SET v = v + 10 "
                             "WHERE id = NEW.id; END")
    q(scid, "INSERT INTO uv_sq_tbl VALUES (2, 5)")
    got = rows(scid, "SELECT v FROM uv_sq_tbl WHERE id=2")
    check("S2 SQLite 触发器改定义（触发 +10）",
          r.get("ok") is True and got == [["15"]], str(r)[:220] + " " + str(got))
    r = alter_obj("trigger", scid, "main", "uv_sq_trg_new", action="create",
                  timing="AFTER", event="INSERT", table="uv_sq_tbl",
                  statement="UPDATE uv_sq_tbl SET v = v + 3 WHERE id = NEW.id")
    q(scid, "INSERT INTO uv_sq_tbl VALUES (3, 5)")
    got = rows(scid, "SELECT v FROM uv_sq_tbl WHERE id=3")
    check("S2b SQLite 结构化新建触发器生效（5 +10 +3 → 18）",
          r.get("ok") is True and got == [["18"]],
          str(r)[:220] + " " + str(got))
    r = alter_obj("trigger", scid, "main", "uv_sq_trg_new", action="drop")
    lst = get(f"/api/meta/triggers?connection_id={scid}&schema=main")[2]
    check("S2b SQLite 删除触发器",
          r.get("ok") is True and
          not [t for t in lst.get("triggers", [])
               if t.get("name") == "uv_sq_trg_new"],
          str(r)[:200] + " " + str(lst)[:160])
    r = alter_obj("routine", scid, "main", "x", body="SELECT 1")
    check("S3 SQLite 例程 → UNSUPPORTED",
          r.get("ok") is False and r.get("code") == "UNSUPPORTED", str(r)[:180])
    r = alter_obj("event", scid, "main", "x", action="enable")
    check("S3 SQLite 事件 → UNSUPPORTED",
          r.get("ok") is False and r.get("code") == "UNSUPPORTED", str(r)[:180])
    teardown(scid, ["DROP TRIGGER IF EXISTS uv_sq_trg",
                    "DROP VIEW IF EXISTS uv_sq_v",
                    "DROP TABLE IF EXISTS uv_sq_tbl"])

# ======================= SQL Server / Oracle（ODBC，可选） =======================
for tag, spec, schema, suf in [
    ("SS", SQLSERVER, "dbo", "ss"), ("OR", ORACLE, "SYSTEM", "OR")]:
    print(f"\n[{tag}] {'SQL Server' if tag == 'SS' else 'Oracle'}")
    cc = post("/api/connect", spec)[2]
    if not cc.get("ok"):
        print(f"  [SKIP] {tag} 连接失败（容器未启动）")
        continue
    ocid = cc["connection_id"]
    T = f"UV_OE_T_{suf}".upper() if tag == "OR" else f"uv_oe_t_{suf}"
    V = f"UV_OE_V_{suf}".upper() if tag == "OR" else f"uv_oe_v_{suf}"
    q(ocid, f"DROP VIEW {schema}.{V}")
    q(ocid, f"DROP TABLE {schema}.{T}")
    q(ocid, f"CREATE TABLE {schema}.{T} (id INT)")
    q(ocid, f"INSERT INTO {schema}.{T} VALUES (5)")
    q(ocid, f"CREATE VIEW {schema}.{V} AS SELECT id FROM {schema}.{T}")
    r = alter_obj("view", ocid, schema, V,
                  select=f"SELECT id + 1 AS id FROM {schema}.{T}", preview=True)
    check(f"{tag} 视图预览（{ 'CREATE OR ALTER' if tag == 'SS' else 'CREATE OR REPLACE' } VIEW）",
          r.get("ok") is True and len(r.get("sql", [])) == 1 and
          ("CREATE OR ALTER VIEW" in r["sql"][0] if tag == "SS"
           else "CREATE OR REPLACE VIEW" in r["sql"][0]), str(r)[:240])
    r = alter_obj("view", ocid, schema, V,
                  select=f"SELECT id + 1 AS id FROM {schema}.{T}")
    vals = rows(ocid, f"SELECT id FROM {schema}.{V}")
    check(f"{tag} 视图修改生效（5 → 6）",
          r.get("ok") is True and vals == [["6"]], str(r)[:200] + " " + str(vals))
    teardown(ocid, [f"DROP VIEW {schema}.{V}", f"DROP TABLE {schema}.{T}"])

# ======================= Redis =======================
print("\n[R] Redis")
rc = post("/api/connect", REDIS)[2]
if not rc.get("ok"):
    print("  [SKIP] R0 连接 Redis（服务未启动）")
elif check("R0 连接 Redis", True, str(rc)[:120]):
    rcid = rc["connection_id"]
    for kind, kw in [("view", {"select": "SELECT 1"}),
                     ("routine", {"body": "x"}),
                     ("trigger", {"definition": "CREATE TRIGGER x"}),
                     ("event", {"action": "enable"})]:
        r = alter_obj(kind, rcid, "0", "x", **kw)
        check(f"R1 Redis alter/{kind} → UNSUPPORTED",
              r.get("ok") is False and r.get("code") == "UNSUPPORTED",
              str(r)[:180])
    teardown(rcid, [])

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
