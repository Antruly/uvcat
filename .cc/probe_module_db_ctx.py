#!/usr/bin/env python3
"""探针：对象树右键节点 -> 模块默认连接与默认库/模式跟随上下文（真实临时后端 18731 + 构建产物 web/）。"""
import asyncio, json, os, subprocess, sys, tempfile, time, urllib.request
import websockets

API = os.environ.get("UVCAT_API", "http://127.0.0.1:18731")
PORT = int(os.environ.get("CHROME_PORT", "18732"))
SQL_FILE = "/tmp/uvcat-probe-restore.sql"
PASS, FAIL = [], []

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""), flush=True)

async def main():
    profile = tempfile.mkdtemp(prefix="uvcat-chrome-dbctx-", dir="/tmp")
    proc = subprocess.Popen(
        ["google-chrome", "--headless=new", "--disable-gpu", "--no-sandbox",
         f"--remote-debugging-port={PORT}", "--user-data-dir=" + profile,
         "--window-size=1440,900", "--hide-scrollbars", "about:blank"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        ws_url = None
        for _ in range(100):
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/json/list", timeout=2) as rr:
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
            r = await cmd("Runtime.evaluate", expression=expr, awaitPromise=await_promise, returnByValue=True)
            if "exceptionDetails" in r:
                d = r["exceptionDetails"].get("exception", {}).get("description") or str(r["exceptionDetails"])
                return {"__err": str(d)}
            return r.get("result", {}).get("value")

        async def wait_for(expr, timeout=12, interval=0.25):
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

        # 等应用加载并渲染连接对象树
        ok = await wait_for("document.querySelectorAll('#tree .tree-row').length > 0", timeout=20)
        check("页面加载并展示对象树", ok, API)
        if not ok:
            html = await ev("document.body.innerText.slice(0,500)")
            print("  BODY:", html, flush=True)
            return
        await asyncio.sleep(0.8)

        def row_sel(conn, typ, name):
            return ("Array.from(document.querySelectorAll('#tree .tree-row')).find(function(e){"
                    f"return e.dataset.conn==='{conn}' && e.dataset.type==='{typ}' && e.dataset.name==='{name}';"
                    "})")

        async def click_conn(conn):
            r = await ev(f"""(function(){{
              var el={row_sel(conn,'connection',conn)};
              if(!el) return {{err:'row missing'}};
              el.dispatchEvent(new MouseEvent('click',{{bubbles:true,cancelable:true}}));
              return {{ok:true}};
            }})()""")
            return r

        async def click_db(conn, db):
            r = await ev(f"""(function(){{
              var el={row_sel(conn,'db',db)};
              if(!el) return {{err:'row missing'}};
              el.dispatchEvent(new MouseEvent('click',{{bubbles:true,cancelable:true}}));
              return {{ok:true}};
            }})()""")
            return r

        async def ensure_conn_open(conn):
            has_db = await ev(f"""(function(){{
              return Array.from(document.querySelectorAll('#tree .tree-row')).some(function(e){{
                return e.dataset.conn==='{conn}' && e.dataset.type==='db';
              }});
            }})()""")
            if not has_db:
                await click_conn(conn)
            return await wait_for(f"!!{row_sel(conn,'db','devdb')} || !!{row_sel(conn,'db','public')} || !!{row_sel(conn,'db','webint_sd')}", timeout=15)

        async def ensure_db_open(conn, db):
            has_group = await ev(f"""(function(){{
              return Array.from(document.querySelectorAll('#tree .tree-row')).some(function(e){{
                return e.dataset.conn==='{conn}' && e.dataset.type==='group' && e.dataset.db==='{db}';
              }});
            }})()""")
            if not has_group:
                await click_db(conn, db)
            return await wait_for(f"!!Array.from(document.querySelectorAll('#tree .tree-row')).find(function(e){{return e.dataset.conn==='{conn}' && e.dataset.type==='group' && e.dataset.db==='{db}';}})", timeout=15)

        async def click_table(conn, name):
            r = await ev(f"""(function(){{
              var el={row_sel(conn,'table',name)};
              if(!el) return {{err:'row missing'}};
              el.scrollIntoView({{block:'center'}});
              el.dispatchEvent(new MouseEvent('click',{{bubbles:true,cancelable:true}}));
              return {{ok:true}};
            }})()""")
            return r

        async def right_click_and_pick(conn, typ, name, label_text):
            r = await ev(f"""(function(){{
              var el={row_sel(conn,typ,name)};
              if(!el) return {{err:'row missing'}};
              el.dispatchEvent(new MouseEvent('contextmenu',{{bubbles:true,cancelable:true,clientX:420,clientY:320}}));
              return {{ok:true}};
            }})()""")
            if not isinstance(r, dict) or not r.get("ok"):
                return {"err": "right click row missing", "r": r}
            if not await wait_for("!!document.querySelector('#treeCtxMenu')", timeout=4):
                return {"err": "menu not open"}
            title = await ev("(document.querySelector('#treeCtxMenu .menu-title')||{}).textContent||''")
            clicked = await ev(f"""(function(){{
              var btns=Array.from(document.querySelectorAll('#treeCtxMenu button'));
              var b=btns.find(function(x){{return (x.textContent||'').indexOf({json.dumps(label_text)})>=0;}});
              if(!b) return {{err:'item not found', labels: btns.map(function(x){{return (x.textContent||'').trim();}})}};
              b.click();
              return {{ok:true, label:(b.textContent||'').trim()}};
            }})()""")
            return {"title": title, "clicked": clicked}

        async def read_bk():
            return await ev("""(function(){
              var s=document.querySelector('#bkSchema'), c=document.querySelector('#bkConn');
              return {exists:!!s, schema:s?s.value:null, conn:c?c.value:null,
                      options:Array.from(document.querySelectorAll('#bkSchemaList option')).map(function(o){return o.value;})};
            })()""")

        async def read_select(schema_id, conn_id):
            return await ev(f"""(function(){{
              var s=document.querySelector('{schema_id}'), c=document.querySelector('{conn_id}');
              return {{exists:!!s, schema:s?s.value:null, conn:c?c.value:null,
                       disabled:s?!!s.disabled:null,
                       count:s?s.options.length:0,
                       options:s?Array.from(s.options).map(function(o){{return o.value;}}):[]}};
            }})()""")

        async def wait_select_ready(schema_id, conn_id, timeout=10):
            expr = (f"(function(){{var s=document.querySelector('{schema_id}');var c=document.querySelector('{conn_id}');"
                    f"return !!(s && c && s.options.length>1 && !s.disabled);}})()")
            return await wait_for(expr, timeout=timeout)

        # ---------- 确保 local-mysql 已展开 ----------
        ok = await ensure_conn_open("local-mysql")
        ok2 = await wait_for(f"!!{row_sel('local-mysql','db','uvcat_test')}", timeout=15)
        check("展开 local-mysql 并出现库节点", ok and ok2)
        await asyncio.sleep(0.5)

        # ---------- 1. 右键 uvcат_test / bidui -> 备份此库 ----------
        for db in ["uvcat_test", "bidui"]:
            r = await right_click_and_pick("local-mysql", "db", db, "备份此库")
            await asyncio.sleep(1.2)
            res = await read_bk()
            check(f"MySQL 右键 {db} -> 备份此库 默认连接=local-mysql",
                  res.get("conn") == "local-mysql", json.dumps(res, ensure_ascii=False))
            check(f"MySQL 右键 {db} -> 备份此库 默认库={db}",
                  res.get("schema") == db, json.dumps({"menu": r, "form": res}, ensure_ascii=False))

        # ---------- 2. 导入向导（两个库） ----------
        for db in ["uvcat_test", "bidui"]:
            r = await right_click_and_pick("local-mysql", "db", db, "导入向导")
            ready = await wait_select_ready("#imSchema", "#imConn")
            await asyncio.sleep(0.3)
            res = await read_select("#imSchema", "#imConn")
            check(f"MySQL 右键 {db} -> 导入向导 默认连接=local-mysql",
                  ready and res.get("conn") == "local-mysql", json.dumps({"menu": r, "form": res}, ensure_ascii=False))
            check(f"MySQL 右键 {db} -> 导入向导 默认目标库={db}",
                  ready and res.get("schema") == db, json.dumps({"menu": r, "form": res}, ensure_ascii=False))

        # ---------- 3. 展开表节点，导出模块 ----------
        # 展开 uvcат_test / bidui 的「表」分组（避免重复点击导致折叠）
        for db in ["uvcat_test", "bidui"]:
            opened = await ensure_db_open("local-mysql", db)
            if not opened:
                check(f"展开库节点 {db}", False)
                continue
            has_tbl = await ev(f"""(function(){{
              return Array.from(document.querySelectorAll('#tree .tree-row')).some(function(e){{
                return e.dataset.conn==='local-mysql' && e.dataset.type==='table' && e.dataset.db==='{db}';
              }});
            }})()""")
            if not has_tbl:
                await ev(f"""(function(){{
                  var g=Array.from(document.querySelectorAll('#tree .tree-row')).find(function(e){{return e.dataset.conn==='local-mysql' && e.dataset.type==='group' && e.dataset.name==='表' && e.dataset.db==='{db}';}});
                  if (g) g.dispatchEvent(new MouseEvent('click',{{bubbles:true,cancelable:true}}));
                }})()""")
            await wait_for(f"!!Array.from(document.querySelectorAll('#tree .tree-row')).find(function(e){{return e.dataset.conn==='local-mysql' && e.dataset.type==='table' && e.dataset.db==='{db}';}})", timeout=8)
            await asyncio.sleep(0.3)

        ok_t1 = await wait_for(f"!!{row_sel('local-mysql','table','alt_probe')}", timeout=8)
        ok_t2 = await wait_for(f"!!{row_sel('local-mysql','table','test_1')}", timeout=8)
        check("表节点已展开（uvcat_test.alt_probe / bidui.test_1）", ok_t1 and ok_t2)

        # 先左键 bidui 下的表 test_1（把当前上下文改成 bidui，且不折叠任何库），再右键 uvcат_test 下的表 -> 导出 CSV
        await click_table("local-mysql", "test_1")
        await asyncio.sleep(0.2)
        r = await right_click_and_pick("local-mysql", "table", "alt_probe", "导出 CSV")
        ready = await wait_select_ready("#exSchema", "#exConn")
        await asyncio.sleep(0.3)
        res = await read_select("#exSchema", "#exConn")
        check("右键表 alt_probe（uvcat_test）-> 导出 默认连接=local-mysql",
              ready and res.get("conn") == "local-mysql", json.dumps({"menu": r, "form": res}, ensure_ascii=False))
        check("右键表 alt_probe（uvcat_test）-> 导出 默认库=uvcat_test（不被左键 bidui 干扰）",
              ready and res.get("schema") == "uvcat_test", json.dumps({"menu": r, "form": res}, ensure_ascii=False))

        # 左键 uvcат_test 下的表 alt_probe（把上下文设为 uvcат_test），再右键 bidui 的表 -> 导出
        await click_table("local-mysql", "alt_probe")
        await asyncio.sleep(0.2)
        r = await right_click_and_pick("local-mysql", "table", "test_1", "导出 CSV")
        ready = await wait_select_ready("#exSchema", "#exConn")
        await asyncio.sleep(0.3)
        res = await read_select("#exSchema", "#exConn")
        check("右键表 test_1（bidui）-> 导出 默认库=bidui",
              ready and res.get("schema") == "bidui", json.dumps({"menu": r, "form": res}, ensure_ascii=False))

        # ---------- 4. 数据字典（两个库） ----------
        for db in ["uvcat_test", "bidui"]:
            r = await right_click_and_pick("local-mysql", "db", db, "数据字典")
            ready = await wait_select_ready("#dcRealSchema", "#dcRealConn")
            await asyncio.sleep(0.4)
            res = await read_select("#dcRealSchema", "#dcRealConn")
            check(f"MySQL 右键 {db} -> 数据字典 默认连接=local-mysql",
                  ready and res.get("conn") == "local-mysql", json.dumps({"menu": r, "form": res}, ensure_ascii=False))
            check(f"MySQL 右键 {db} -> 数据字典 默认库={db}",
                  ready and res.get("schema") == db, json.dumps({"menu": r, "form": res}, ensure_ascii=False))

        # ---------- 5. 备份还原弹窗 & 上传 SQL 还原 ----------
        r = await right_click_and_pick("local-mysql", "db", "uvcat_test", "备份此库")
        await asyncio.sleep(1.2)
        bk = await read_bk()
        check("还原测试前备份上下文=uvcat_test", bk.get("schema") == "uvcat_test", json.dumps(bk, ensure_ascii=False))
        # 列表里有 local-mysql__bidui__... 的备份文件（故意与当前库不同）
        await wait_for("!!document.querySelector('#bkRecent')", timeout=8)
        has_row = await wait_for("Array.from(document.querySelectorAll('#bkRecent tbody tr')).some(function(tr){return (tr.textContent||'').indexOf('local-mysql__bidui__uvb__')>=0;})", timeout=8)
        check("最近备份列表出现测试备份项", has_row)
        if has_row:
            await ev("""(function(){
              var tr=Array.from(document.querySelectorAll('#bkRecent tbody tr')).find(function(x){return (x.textContent||'').indexOf('local-mysql__bidui__uvb__')>=0;});
              var b=tr && Array.from(tr.querySelectorAll('button')).find(function(x){return (x.textContent||'').trim()==='还原';});
              if(b) b.click();
            })()""")
            await wait_for("!!document.querySelector('#brSchema')", timeout=5)
            res = await ev("""(function(){
              var s=document.querySelector('#brSchema'), c=document.querySelector('#brConn');
              return {exists:!!s, schema:s?s.value:null, conn:c?c.value:null};
            })()""")
            check("还原弹窗默认目标库跟随当前库=uvcat_test（而非备份项名里的 bidui）",
                  res.get("schema") == "uvcat_test", json.dumps(res, ensure_ascii=False))
            check("还原弹窗默认目标连接=local-mysql", res.get("conn") == "local-mysql", json.dumps(res, ensure_ascii=False))
            await ev("(document.querySelector('#brCancel')||{click:function(){}}).click()")
            await asyncio.sleep(0.3)

        # 上传 SQL 还原
        await ev("(function(){var b=document.querySelector('.pane.active #bkRestoreUp'); if(b) b.click();})()")
        await asyncio.sleep(0.4)
        doc = await cmd("DOM.getDocument", depth=1)
        q = await cmd("DOM.querySelector", nodeId=doc["root"]["nodeId"], selector="input[type=file][accept*='.uvbak']")
        nid = q.get("nodeId")
        if nid:
            await cmd("DOM.setFileInputFiles", nodeId=nid, files=[SQL_FILE])
            opened = await wait_for("!!document.querySelector('#rsSchema')", timeout=8)
            await asyncio.sleep(0.3)
            res = await ev("""(function(){
              var s=document.querySelector('#rsSchema'), c=document.querySelector('#rsConn');
              return {opened:!!s, exists:!!s, schema:s?s.value:null, conn:c?c.value:null};
            })()""")
            check("上传 SQL 还原弹窗打开", opened, json.dumps(res, ensure_ascii=False))
            check("上传 SQL 还原默认目标库跟随当前库=uvcat_test",
                  res.get("schema") == "uvcat_test", json.dumps(res, ensure_ascii=False))
            check("上传 SQL 还原默认目标连接=local-mysql",
                  res.get("conn") == "local-mysql", json.dumps(res, ensure_ascii=False))
        else:
            check("上传 SQL 还原文件输入框存在", False, json.dumps(q))

        # ---------- 6. PostgreSQL 多 schema + 跨连接右键 ----------
        ok = await ensure_conn_open("local-postgres")
        ok2 = await wait_for(f"!!{row_sel('local-postgres','db','webint_sd')}", timeout=15)
        check("展开 local-postgres 并出现 schema 节点 webint_sd", ok and ok2)
        await asyncio.sleep(0.4)

        r = await right_click_and_pick("local-postgres", "db", "webint_sd", "备份此库")
        await asyncio.sleep(1.2)
        res = await read_bk()
        check("跨连接：PostgreSQL 右键 webint_sd -> 备份此库 默认连接=local-postgres",
              res.get("conn") == "local-postgres", json.dumps({"menu": r, "form": res}, ensure_ascii=False))
        check("PostgreSQL 右键 webint_sd -> 备份此库 默认 schema=webint_sd",
              res.get("schema") == "webint_sd", json.dumps({"menu": r, "form": res}, ensure_ascii=False))

        # 模块内手动切换连接仍可用：切回 local-mysql，默认库变为连接默认 devdb
        await ev("""(function(){
          var s=document.querySelector('#bkConn');
          if(!s) return;
          s.value='local-mysql';
          s.dispatchEvent(new Event('change',{bubbles:true}));
        })()""")
        await asyncio.sleep(1.2)
        res = await read_bk()
        check("备份模块内手动切换连接到 local-mysql 生效且默认库回到 devdb",
              res.get("conn") == "local-mysql" and res.get("schema") == "devdb",
              json.dumps(res, ensure_ascii=False))

        # PostgreSQL 右键导入向导
        r = await right_click_and_pick("local-postgres", "db", "webint_sd", "导入向导")
        ready = await wait_select_ready("#imSchema", "#imConn")
        await asyncio.sleep(0.3)
        res = await read_select("#imSchema", "#imConn")
        check("PostgreSQL 右键 webint_sd -> 导入向导 默认连接=local-postgres",
              ready and res.get("conn") == "local-postgres", json.dumps({"menu": r, "form": res}, ensure_ascii=False))
        check("PostgreSQL 右键 webint_sd -> 导入向导 默认 schema=webint_sd",
              ready and res.get("schema") == "webint_sd", json.dumps({"menu": r, "form": res}, ensure_ascii=False))

        # PostgreSQL 右键数据字典
        r = await right_click_and_pick("local-postgres", "db", "webint_sd", "数据字典")
        ready = await wait_select_ready("#dcRealSchema", "#dcRealConn")
        await asyncio.sleep(0.4)
        res = await read_select("#dcRealSchema", "#dcRealConn")
        check("PostgreSQL 右键 webint_sd -> 数据字典 默认 schema=webint_sd",
              ready and res.get("schema") == "webint_sd", json.dumps({"menu": r, "form": res}, ensure_ascii=False))
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=3)
        except Exception:
            try: proc.kill()
            except Exception: pass
        try:
            import shutil
            shutil.rmtree(profile, ignore_errors=True)
        except Exception:
            pass

    print("\nSUMMARY pass=%d fail=%d" % (len(PASS), len(FAIL)), flush=True)
    if FAIL:
        print("FAILED:", json.dumps(FAIL, ensure_ascii=False), flush=True)
    sys.exit(0 if not FAIL else 1)

if __name__ == "__main__":
    asyncio.run(main())
