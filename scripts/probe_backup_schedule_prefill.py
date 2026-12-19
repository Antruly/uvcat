#!/usr/bin/env python3
"""浏览器探针：备份页跳转任务调度（权限门控 + 预填上下文 + 保存）。

需要已启动服务（建议独立端口/数据目录）与 google-chrome。
流程：
  1. 保存 MySQL / PostgreSQL 测试连接，创建 admin 与 real 用户并启用认证；
  2. admin 打开备份页：MySQL UVB -> 定时备份… -> 调度表单预填 schema/连接/库；
     MySQL 原生格式 -> native；流式 SQL -> dump_sql（通过「定时导出 SQL…」入口）；
  3. 保存任务并验证列表出现、字段与备份页一致（MySQL 与 PostgreSQL 各一次）；
  4. 关闭调度页后从系统菜单重新打开，确认不再带入旧预填；
  5. real 用户打开备份页：入口禁用且不可点击，直接 POST /api/schedule/add 被后端拒绝；
  6. 清理用户/连接/任务并恢复认证关闭。
"""
import asyncio
import datetime
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

from verify_creds import cred as _vc

API = os.environ.get("UVCAT_API", "http://127.0.0.1:18732")
CHROME_PORT = int(os.environ.get("CHROME_PORT", "18733"))
MYSQL_PASS = _vc("UVCAT_MYSQL_PASSWORD")
PG_PASS = _vc("UVCAT_PG_PASSWORD")
CONN_MYSQL = "local-ui-mysql"
CONN_PG = "local-ui-pg"
DB_MYSQL = "devdb"
DB_PG = "uvcat_pg"
ADMIN_USER, ADMIN_PASS = "sched_ui_admin", "adminpass"
REAL_USER, REAL_PASS = "sched_ui_real", "realpass"
PASS, FAIL = [], []
SECRETS = [MYSQL_PASS, PG_PASS, ADMIN_PASS, REAL_PASS]
TOKEN = {"admin": "", "real": ""}
CREATED_TASKS = []


def mask(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""), flush=True)
    return cond


def request(path, payload=None, method=None, token=None, timeout=30):
    data = json.dumps(payload).encode() if payload is not None else None
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = "Bearer " + token
    req = urllib.request.Request(API + path, data=data, headers=headers,
                                 method=method or ("POST" if data else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode()
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        st = e.code
    except Exception as e:
        return 0, str(e), {"ok": False, "error": str(e)}
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON: " + raw[:200]}
    return st, raw, body


def post(path, payload, token=None):
    return request(path, payload, "POST", token=token)


def get(path, token=None):
    return request(path, None, "GET", token=token)


def setup():
    # 清理可能遗留的对象
    for t in (get("/api/schedule/list")[2].get("tasks") or []):
        if str(t.get("name", "")).startswith("ui-prefill-"):
            post("/api/schedule/remove", {"id": t["id"]})
    for name in (CONN_MYSQL, CONN_PG):
        post("/api/connections/delete", {"name": name})
    for u in (ADMIN_USER, REAL_USER):
        post("/api/security/users/delete", {"username": u})
    st, raw, r = post("/api/connections", {
        "name": CONN_MYSQL, "kind": "mysql", "host": "127.0.0.1", "port": 3306,
        "user": "dev", "password": MYSQL_PASS, "database": DB_MYSQL,
        "save_password": True})
    check("setup 保存 MySQL 连接", st == 200 and r.get("ok"), raw[:160])
    st, raw, r = post("/api/connections", {
        "name": CONN_PG, "kind": "postgres", "host": "127.0.0.1", "port": 5432,
        "user": "dev", "password": PG_PASS, "database": DB_PG,
        "save_password": True})
    check("setup 保存 PostgreSQL 连接", st == 200 and r.get("ok"), raw[:160])
    st, raw, r = post("/api/security/users", {
        "username": ADMIN_USER, "role": "admin", "password": ADMIN_PASS})
    check("setup 创建 admin 用户", r.get("ok") is True, raw[:160])
    admin_tok = r.get("token") or ""
    if not admin_tok:
        st2, raw2, r2 = post("/api/auth/login", {
            "username": ADMIN_USER, "password": ADMIN_PASS})
        admin_tok = r2.get("token") or ""
    TOKEN["admin"] = admin_tok
    st, raw, r = post("/api/security/users", {
        "username": REAL_USER, "role": "real", "password": REAL_PASS})
    check("setup 创建 real 用户", r.get("ok") is True, raw[:160])
    real_tok = r.get("token") or ""
    if not real_tok:
        st2, raw2, r2 = post("/api/auth/login", {
            "username": REAL_USER, "password": REAL_PASS})
        real_tok = r2.get("token") or ""
    TOKEN["real"] = real_tok
    st, raw, r = post("/api/security/config", {"auth_enabled": True},
                      token=TOKEN["admin"])
    check("setup 启用认证", r.get("ok") is True, raw[:160])
    return bool(TOKEN["admin"] and TOKEN["real"])


def cleanup():
    # 先禁用认证
    if TOKEN.get("admin"):
        post("/api/security/config", {"auth_enabled": False}, token=TOKEN["admin"])
    for t in (get("/api/schedule/list")[2].get("tasks") or []):
        if str(t.get("name", "")).startswith("ui-prefill-"):
            post("/api/schedule/remove", {"id": t["id"]})
    for name in (CONN_MYSQL, CONN_PG):
        post("/api/connections/delete", {"name": name})
    for u in (ADMIN_USER, REAL_USER):
        post("/api/security/users/delete", {"username": u})


async def main():
    if not setup():
        print("setup failed, abort")
        return 1

    profile = tempfile.mkdtemp(prefix="uvcat-chrome-sched-", dir="/tmp")
    proc = subprocess.Popen(
        ["google-chrome", "--headless=new", "--disable-gpu", "--no-sandbox",
         f"--remote-debugging-port={CHROME_PORT}", "--user-data-dir=" + profile,
         "--window-size=1440,900", "--hide-scrollbars", "about:blank"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        import websockets
        ws_url = None
        for _ in range(100):
            try:
                with urllib.request.urlopen(
                        f"http://127.0.0.1:{CHROME_PORT}/json/list", timeout=2) as rr:
                    for t in json.loads(rr.read()):
                        if t.get("type") == "page":
                            ws_url = t["webSocketDebuggerUrl"]
                            break
                if ws_url:
                    break
            except Exception:
                pass
            await asyncio.sleep(0.25)
        assert ws_url, "no chrome ws"
        ws = await websockets.connect(ws_url, max_size=64 * 1024 * 1024)
        mid = [0]

        async def cmd(method, **params):
            mid[0] += 1
            i = mid[0]
            await ws.send(json.dumps({"id": i, "method": method, "params": params}))
            while True:
                m = json.loads(await ws.recv())
                if m.get("id") == i:
                    if "error" in m:
                        raise RuntimeError(m["error"])
                    return m.get("result", {})

        async def ev(expr, await_promise=True):
            r = await cmd("Runtime.evaluate", expression=expr,
                          awaitPromise=await_promise, returnByValue=True)
            if "exceptionDetails" in r:
                d = r["exceptionDetails"].get("exception", {}).get("description") or str(r["exceptionDetails"])
                return {"__err": str(d)}
            return r.get("result", {}).get("value")

        async def wait_for(expr, timeout=15, interval=0.2):
            t0 = time.time()
            while time.time() - t0 < timeout:
                v = await ev(expr)
                if v:
                    return True
                await asyncio.sleep(interval)
            return False

        await cmd("Page.enable")
        await cmd("Runtime.enable")
        await cmd("DOM.enable")
        await cmd("Page.navigate", url=API + "/")
        await asyncio.sleep(0.8)

        async def set_token(tok):
            await ev("localStorage.setItem('uvcat.token', %s); location.reload();" %
                     json.dumps(tok))
            ok = await wait_for(
                "!!(document.querySelector('#bkWrap') || document.querySelector('#modList'))", 20)
            return ok

        async def open_backup():
            # 确保处于数据库功能菜单，点击 backup 模块
            has_btn = await wait_for(
                "!!document.querySelector('#modList [data-mod=\"backup\"]')", 10)
            if not has_btn:
                await ev("""(function(){
                  var b=Array.from(document.querySelectorAll('#modSwitch .ms-tab'))
                    .find(function(x){return (x.textContent||'').indexOf('数据库')>=0;});
                  if(b) b.click();
                })()""")
            await wait_for("!!document.querySelector('#modList [data-mod=\"backup\"]')", 8)
            await ev("document.querySelector('#modList [data-mod=\"backup\"]').click()")
            return await wait_for(
                "!!document.querySelector('.pane.active #bkConn')", 15)

        async def set_input(sel, val):
            r = await ev("""(function(){
              var el=document.querySelector(%s);
              if(!el) return {err:'missing'};
              el.value=%s;
              el.dispatchEvent(new Event('input',{bubbles:true}));
              el.dispatchEvent(new Event('change',{bubbles:true}));
              return {ok:true, value:el.value};
            })()""" % (json.dumps(sel), json.dumps(str(val))))
            return r

        async def read_schedule_form():
            return await ev("""(function(){
              var q=function(s){return document.querySelector(s);};
              var k=q('#schTaskKind'), c=q('#schConn'), s=q('#schSchema');
              var fmt=q('#schFormat'), mode=q('#schMode');
              var unit=q('#schIntervalUnit'), iv=q('#schInterval');
              var name=q('#schTaskName');
              return {
                kind: k?k.value:null, conn: c?c.value:null, schema: s?s.value:null,
                format: fmt?fmt.value:null, mode: mode?mode.value:null,
                unit: unit?unit.value:null, interval: iv?iv.value:null,
                name: name?name.value:null,
                activeTab: (document.querySelector('[data-sch-tab="new"].on')||{}).textContent||''
              };
            })()""")

        async def set_backup_conn_schema(conn, schema, fmt):
            await ev("""(function(){
              var c=document.querySelector('.pane.active #bkConn');
              if(c){ c.value=%s; c.dispatchEvent(new Event('change',{bubbles:true})); }
            })()""" % json.dumps(conn))
            await asyncio.sleep(0.6)
            await set_input('.pane.active #bkSchema', schema)
            await ev("""(function(){
              var f=document.querySelector('.pane.active #bkFmt');
              if(f){ f.value=%s; f.dispatchEvent(new Event('change',{bubbles:true})); }
            })()""" % json.dumps(fmt))
            await asyncio.sleep(0.3)

        # ---------- 1) admin 会话 ----------
        check("A1 admin 登录并加载主界面", await set_token(TOKEN["admin"]))
        ok = await open_backup()
        check("A2 admin 可打开备份模块", ok)
        inv = await ev("""(function(){
          var c=document.querySelector('.pane.active #bkConn');
          var b=document.querySelector('.pane.active #bkSchedule');
          return {conns:c?Array.from(c.options).map(function(o){return o.value;}):[],
                  disabled:b?!!b.disabled:null, title:b?b.title:''};
        })()""")
        check("A3 admin 定时备份入口可用", inv.get("disabled") is False, json.dumps(inv, ensure_ascii=False))

        # MySQL: UVB -> schema
        await set_backup_conn_schema(CONN_MYSQL, DB_MYSQL, "uvb")
        await ev("document.querySelector('.pane.active #bkSchedule').click()")
        check("A4 点击后打开任务调度模块", await wait_for(
            "!!document.querySelector('.pane.active #schTaskKind')", 12))
        await wait_for(
            "(function(){var s=document.querySelector('#schSchema');return s && s.value===%s;})()"
            % json.dumps(DB_MYSQL), 12)
        f = await read_schedule_form()
        check("A5 MySQL UVB 预填 kind=schema / 连接 / 库",
              f.get("kind") == "schema" and f.get("conn") == CONN_MYSQL and
              f.get("schema") == DB_MYSQL, json.dumps(f, ensure_ascii=False))
        # 保存 MySQL 任务
        await set_input('#schTaskName', 'ui-prefill-mysql')
        await set_input('#schInterval', '1')
        await ev("""(function(){var u=document.querySelector('#schIntervalUnit');
          u.value='hour'; u.dispatchEvent(new Event('change',{bubbles:true}));})()""")
        await ev("document.querySelector('#schAdd').click()")
        ok = await wait_for(
            "(function(){var b=document.querySelector('#schTaskBody');"
            "return b && (b.textContent||'').indexOf('ui-prefill-mysql')>=0;})()", 12)
        check("A6 MySQL 任务保存后出现在列表", ok)
        tasks = get("/api/schedule/list", token=TOKEN["admin"])[2].get("tasks") or []
        mt = next((t for t in tasks if t.get("name") == "ui-prefill-mysql"), None)
        check("A7 MySQL 任务字段与备份页一致",
              mt and mt.get("kind") == "schema" and
              (mt.get("connection") or {}).get("kind") == "mysql" and
              (mt.get("connection") or {}).get("database") == DB_MYSQL and
              mt.get("schema") == DB_MYSQL and mt.get("mode") == "interval" and
              mt.get("interval_value") == 1 and mt.get("interval_unit") == "hour",
              json.dumps(mt, ensure_ascii=False)[:400] if mt else "未找到")
        if mt:
            CREATED_TASKS.append(mt.get("id"))
        ui = await ev("""(function(){var b=document.querySelector('#schTaskBody');
          return b?b.innerText:'';})()""")
        check("A8 列表显示调度摘要与下次执行/次数",
              ("每 1 小时，循环" in ui) and ("无限" in ui), ui[:300])

        # MySQL: native -> native
        await ev("""(function(){
          var t=Array.from(document.querySelectorAll('#tabs .tab'))
            .find(function(x){return x.getAttribute('data-id')==='mod-schedule';});
          if(t){var x=t.querySelector('.x'); if(x) x.click();}
        })()""")
        await asyncio.sleep(0.3)
        ok = await open_backup()
        check("A9 返回备份模块", ok)
        await set_backup_conn_schema(CONN_MYSQL, DB_MYSQL, "native")
        await ev("document.querySelector('.pane.active #bkSchedule').click()")
        await wait_for("!!document.querySelector('.pane.active #schTaskKind')", 12)
        await wait_for(
            "(function(){var s=document.querySelector('#schSchema');return s && s.value===%s;})()"
            % json.dumps(DB_MYSQL), 12)
        f = await read_schedule_form()
        check("A10 MySQL 原生格式预填 kind=native",
              f.get("kind") == "native" and f.get("conn") == CONN_MYSQL and
              f.get("schema") == DB_MYSQL and f.get("format") == "sql_dump",
              json.dumps(f, ensure_ascii=False))

        # MySQL: 流式 SQL -> dump_sql
        await ev("""(function(){
          var t=Array.from(document.querySelectorAll('#tabs .tab'))
            .find(function(x){return x.getAttribute('data-id')==='mod-schedule';});
          if(t){var x=t.querySelector('.x'); if(x) x.click();}
        })()""")
        await asyncio.sleep(0.3)
        await open_backup()
        await set_backup_conn_schema(CONN_MYSQL, DB_MYSQL, "uvb")
        await ev("document.querySelector('.pane.active #bkScheduleSql').click()")
        await wait_for("!!document.querySelector('.pane.active #schTaskKind')", 12)
        await wait_for(
            "(function(){var s=document.querySelector('#schSchema');return s && s.value===%s;})()"
            % json.dumps(DB_MYSQL), 12)
        f = await read_schedule_form()
        check("A11 流式 SQL 入口预填 kind=dump_sql",
              f.get("kind") == "dump_sql" and f.get("conn") == CONN_MYSQL and
              f.get("schema") == DB_MYSQL, json.dumps(f, ensure_ascii=False))

        # PostgreSQL: native -> native (pg_custom) 并保存
        await ev("""(function(){
          var t=Array.from(document.querySelectorAll('#tabs .tab'))
            .find(function(x){return x.getAttribute('data-id')==='mod-schedule';});
          if(t){var x=t.querySelector('.x'); if(x) x.click();}
        })()""")
        await asyncio.sleep(0.3)
        await open_backup()
        await set_backup_conn_schema(CONN_PG, DB_PG, "native")
        await ev("document.querySelector('.pane.active #bkSchedule').click()")
        await wait_for("!!document.querySelector('.pane.active #schTaskKind')", 12)
        await wait_for(
            "(function(){var s=document.querySelector('#schSchema');return s && s.value===%s;})()"
            % json.dumps(DB_PG), 12)
        f = await read_schedule_form()
        check("A12 PostgreSQL native 预填连接/库/格式",
              f.get("kind") == "native" and f.get("conn") == CONN_PG and
              f.get("schema") == DB_PG and f.get("format") == "pg_custom",
              json.dumps(f, ensure_ascii=False))
        await set_input('#schTaskName', 'ui-prefill-pg')
        await set_input('#schInterval', '2')
        await ev("""(function(){var u=document.querySelector('#schIntervalUnit');
          u.value='day'; u.dispatchEvent(new Event('change',{bubbles:true}));})()""")
        await ev("document.querySelector('#schAdd').click()")
        ok = await wait_for(
            "(function(){var b=document.querySelector('#schTaskBody');"
            "return b && (b.textContent||'').indexOf('ui-prefill-pg')>=0;})()", 12)
        check("A13 PostgreSQL 任务保存后出现在列表", ok)
        tasks = get("/api/schedule/list", token=TOKEN["admin"])[2].get("tasks") or []
        pt = next((t for t in tasks if t.get("name") == "ui-prefill-pg"), None)
        check("A14 PostgreSQL 任务字段与备份页一致",
              pt and pt.get("kind") == "native" and
              (pt.get("connection") or {}).get("kind") == "postgres" and
              (pt.get("connection") or {}).get("database") == DB_PG and
              pt.get("schema") == DB_PG and pt.get("format") == "pg_custom" and
              pt.get("interval_value") == 2 and pt.get("interval_unit") == "day",
              json.dumps(pt, ensure_ascii=False)[:400] if pt else "未找到")
        if pt:
            CREATED_TASKS.append(pt.get("id"))
        ui = await ev("""(function(){var b=document.querySelector('#schTaskBody');
          return b?b.innerText:'';})()""")
        check("A15 列表显示 PostgreSQL 调度摘要", "每 2 天，循环" in ui, ui[:300])

        # ---------- 1b) 表单时间模式：每周 / 指定日期 + 前端校验 ----------
        await ev("document.querySelector('.pane.active [data-sch-tab=\"new\"]').click()")
        await asyncio.sleep(0.4)
        await set_input('#schTaskName', 'ui-prefill-weekly')
        await ev("""(function(){var m=document.querySelector('#schMode');
          m.value='weekly'; m.dispatchEvent(new Event('change',{bubbles:true}));})()""")
        await wait_for("!!document.querySelector('#schWeekdays')", 5)
        await asyncio.sleep(0.2)
        for v in (2, 4, 5):
            await ev("(function(){var c=document.querySelector('#schWeekday%d'); if(c && c.checked) c.click();})()" % v)
            await asyncio.sleep(0.15)
        await set_input('#schWeeklyTime', '03:30:00')
        await set_input('#schWeeklyMaxRuns', '2')
        await ev("document.querySelector('#schAdd').click()")
        ok = await wait_for(
            "(function(){var b=document.querySelector('#schTaskBody');"
            "return b && (b.textContent||'').indexOf('ui-prefill-weekly')>=0;})()", 12)
        check("A18 每周任务 UI 保存成功", ok)
        ui = await ev("document.querySelector('#schTaskBody').innerText")
        check("A19 列表显示每周调度摘要",
              "每周一/三 03:30:00，2 次" in ui, ui[:400])

        await ev("document.querySelector('.pane.active [data-sch-tab=\"new\"]').click()")
        await asyncio.sleep(0.4)
        await set_input('#schTaskName', 'ui-prefill-date')
        await ev("""(function(){var m=document.querySelector('#schMode');
          m.value='date'; m.dispatchEvent(new Event('change',{bubbles:true}));})()""")
        await wait_for("!!document.querySelector('#schDate')", 5)
        await set_input('#schDate', '2020-01-01')
        await set_input('#schDateTime', '08:00:00')
        await ev("document.querySelector('#schAdd').click()")
        err = await ev("(document.querySelector('#schFormErr')||{}).textContent||''")
        check("A20 指定日期过去时间前端校验报错",
              "不能早于" in err, err)
        await set_input('#schDate', '2026-12-31')
        await set_input('#schDateTime', '08:00:00')
        await ev("document.querySelector('#schAdd').click()")
        ok = await wait_for(
            "(function(){var b=document.querySelector('#schTaskBody');"
            "return b && (b.textContent||'').indexOf('ui-prefill-date')>=0;})()", 12)
        check("A21 指定日期任务 UI 保存成功", ok)
        ui = await ev("document.querySelector('#schTaskBody').innerText")
        check("A22 列表显示指定日期调度摘要",
              "2026-12-31 08:00:00，一次" in ui, ui[:400])

        # ---------- 2) 重新从系统菜单打开不被旧预填污染 ----------
        await ev("""(function(){
          var t=Array.from(document.querySelectorAll('#tabs .tab'))
            .find(function(x){return x.getAttribute('data-id')==='mod-schedule';});
          if(t){var x=t.querySelector('.x'); if(x) x.click();}
        })()""")
        await asyncio.sleep(0.4)
        await ev("""(function(){
          var s=document.querySelector('#connTabs [data-ct="__sys__"]');
          if(s) s.click();
        })()""")
        await asyncio.sleep(0.4)
        await wait_for("!!document.querySelector('#modList [data-mod=\"schedule\"]')", 8)
        await ev("document.querySelector('#modList [data-mod=\"schedule\"]').click()")
        ok = await wait_for("!!document.querySelector('.pane.active [data-sch-tab=\"tasks\"]')", 10)
        check("A16 从系统菜单重新打开调度模块", ok)
        await ev("document.querySelector('.pane.active [data-sch-tab=\"new\"]').click()")
        await asyncio.sleep(0.4)
        f = await read_schedule_form()
        check("A17 重新打开未被旧预填污染",
              f.get("kind") == "schema" and f.get("conn") != CONN_PG and
              f.get("schema") != DB_PG, json.dumps(f, ensure_ascii=False))

        # ---------- 3) 普通用户（无 schedule 权限） ----------
        check("B1 real 用户登录", await set_token(TOKEN["real"]))
        ok = await open_backup()
        check("B2 real 用户可打开备份模块", ok)
        inv = await ev("""(function(){
          var b=document.querySelector('.pane.active #bkSchedule');
          var s=document.querySelector('.pane.active #bkScheduleSql');
          if(!b) return {missing:true};
          var before=document.querySelectorAll('#tabs .tab[data-id="mod-schedule"]').length;
          b.click();
          var after=document.querySelectorAll('#tabs .tab[data-id="mod-schedule"]').length;
          return {disabled:!!b.disabled, sqlDisabled:s?!!s.disabled:null,
                  title:b.title||'', before:before, after:after};
        })()""")
        check("B3 无 schedule 权限入口禁用并提示",
              inv.get("disabled") is True and inv.get("sqlDisabled") is True and
              ("无权限" in (inv.get("title") or "")), json.dumps(inv, ensure_ascii=False))
        await asyncio.sleep(0.3)
        check("B4 点击禁用入口不会打开调度模块",
              await ev("document.querySelectorAll('#tabs .tab[data-id=\"mod-schedule\"]').length") == 0)
        st, raw, r = post("/api/schedule/add", {
            "name": "ui-prefill-forbidden", "kind": "schema",
            "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                           "user": "dev", "password": MYSQL_PASS,
                           "database": DB_MYSQL},
            "schema": DB_MYSQL, "mode": "interval", "interval_value": 60,
            "interval_unit": "second"}, token=TOKEN["real"])
        check("B5 无权限直接请求 /api/schedule/add 被后端拒绝",
              st in (403, 401) and not r.get("ok"), mask(str((st, r))[:200]))

    finally:
        try:
            proc.terminate()
            proc.wait(timeout=3)
        except Exception:
            try: proc.kill()
            except Exception: pass
        try:
            shutil.rmtree(profile, ignore_errors=True)
        except Exception:
            pass
        cleanup()

    print(f"\nSUMMARY pass={len(PASS)} fail={len(FAIL)}")
    if FAIL:
        print("FAILED:", json.dumps(FAIL, ensure_ascii=False))
    return 0 if not FAIL else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
