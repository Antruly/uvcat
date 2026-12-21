#!/usr/bin/env python3
"""前端冒烟 E2E（headless Chrome / CDP，独立临时实例 + 临时 data-dir）。

覆盖：
  U0 临时实例启动、准备可搜索的 SQLite 连接 / 历史 / 片段；
  U1 登录页元素齐全，点击「本地 local 登录」进入工作台；
  U2 核心模块可打开：对象树、查询、备份与还原、导入向导、导出、
     任务记录面板（JobPanel）、资源清理、服务设置；
  U3 全局搜索下拉出现结果；
  U4 中英文切换、深浅色主题切换生效；
  U5 页面无 JS 异常 / console error；
  U6 375px 视口下无横向溢出。

只依赖标准库；浏览器部分需要本机 google-chrome / chromium 与 python
websockets。缺少浏览器或 websockets 时打印 SKIP 并以 0 退出（不伪装通过）。
"""
from __future__ import annotations

import asyncio
import base64
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
from lib.uvcat_test_env import UvcatTestEnv  # noqa: E402

PASS, FAIL, SKIP = [], [], []
BASE = ""
TOKEN = ""


def check(name, cond, detail=""):
    cond = bool(cond)
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)[:260]) if detail else ""),
          flush=True)
    return cond


def skip(name, detail=""):
    SKIP.append(name)
    print("  [SKIP] %s%s" % (name, ("  " + str(detail)[:220]) if detail else ""),
          flush=True)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def api(path, payload=None, method=None):
    data = None
    headers = {"Content-Type": "application/json; charset=utf-8",
               "Authorization": "Bearer " + TOKEN}
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        BASE + path, data=data, headers=headers,
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read().decode("utf-8", "replace"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, {"ok": False, "error": raw[:200]}
    except Exception as e:
        return 0, {"ok": False, "error": str(e)}


async def browser_checks():
    try:
        import websockets
    except Exception as e:
        skip("U1-UI 浏览器验证", "缺少 python websockets: %s" % e)
        return
    chrome = (shutil.which("google-chrome") or shutil.which("chromium") or
              shutil.which("chromium-browser"))
    if not chrome:
        skip("U1-UI 浏览器验证", "未找到 google-chrome / chromium")
        return
    if not (ROOT / "web" / "index.html").exists():
        skip("U1-UI 浏览器验证", "web/index.html 不存在，请先构建前端")
        return

    # ---------- 准备测试数据 ----------
    env_data = os.environ.get("UVCAT_TEST_DATA_DIR", "")
    import tempfile as _tf
    prep_dir = tempfile.mkdtemp(prefix="uvcat-ui-smoke-data-", dir="/tmp")
    db_path = os.path.join(prep_dir, "ui_smoke.sqlite")
    Path(db_path).write_bytes(b"")
    st, r = api("/api/connections", {
        "name": "ui_smoke_conn", "kind": "sqlite", "database": db_path})
    check("U0 准备保存的 SQLite 连接", st == 200 and r.get("ok") is True,
          str(r)[:160])
    st, r = api("/api/connections/open", {"name": "ui_smoke_conn"})
    cid = r.get("connection_id") or ""
    check("U0 打开 SQLite 连接", st == 200 and bool(cid), str(r)[:160])
    if cid:
        api("/api/query", {"connection_id": cid,
                           "sql": "CREATE TABLE ui_t (id INTEGER PRIMARY KEY, v TEXT)"})
        api("/api/query", {"connection_id": cid,
                           "sql": "INSERT INTO ui_t VALUES (1, 'ui_smoke_row')"})
        api("/api/query", {"connection_id": cid,
                           "sql": "SELECT 'ui_smoke_history_marker' AS v"})
    st, r = api("/api/snippets", {
        "name": "ui_smoke_snippet", "kind": "all", "label": "UI",
        "remarks": "ui_smoke 搜索片段",
        "code": "SELECT 'ui_smoke_snippet_marker' AS v", "placeholders": []})
    check("U0 准备可搜索片段", st == 200 and r.get("ok") is True, str(r)[:160])

    cport = free_port()
    profile = tempfile.mkdtemp(prefix="uvcat-ui-chrome-", dir="/tmp")
    proc = subprocess.Popen(
        [chrome, "--headless=new", "--disable-gpu", "--no-sandbox",
         "--disable-dev-shm-usage",
         "--remote-debugging-port=%d" % cport,
         "--user-data-dir=" + profile,
         "--window-size=1440,1000", "--hide-scrollbars",
         "--disable-extensions", "--no-first-run",
         "--force-device-scale-factor=1", "about:blank"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        ws_url = None
        for _ in range(120):
            try:
                with urllib.request.urlopen(
                        "http://127.0.0.1:%d/json/list" % cport,
                        timeout=2) as rr:
                    for t in json.loads(rr.read().decode()):
                        if t.get("type") == "page":
                            ws_url = t.get("webSocketDebuggerUrl")
                            break
                if ws_url:
                    break
            except Exception:
                pass
            await asyncio.sleep(0.2)
        if not check("U1 Chrome 调试端口就绪", bool(ws_url)):
            return
        ws = await websockets.connect(ws_url, max_size=64 * 1024 * 1024)
        mid = [0]
        js_exceptions = []
        console_errors = []

        def record_event(m):
            method = m.get("method", "")
            params = m.get("params") or {}
            if method == "Runtime.exceptionThrown":
                det = params.get("exceptionDetails") or {}
                exc = det.get("exception") or {}
                text = exc.get("description") or det.get("text") or str(det)
                js_exceptions.append(str(text)[:500])
            elif method == "Runtime.consoleAPICalled":
                if params.get("type") in ("error", "assert"):
                    args = []
                    for a in params.get("args") or []:
                        args.append(str(a.get("value", a.get("description", ""))))
                    console_errors.append(" ".join(args)[:500])
            elif method == "Log.entryAdded":
                entry = params.get("entry") or {}
                if entry.get("level") == "error":
                    console_errors.append(
                        ("%s %s" % (entry.get("text", ""),
                                    entry.get("url", ""))).strip()[:500])

        async def cmd(method, **params):
            mid[0] += 1
            i = mid[0]
            await ws.send(json.dumps({
                "id": i, "method": method, "params": params}))
            while True:
                raw = await ws.recv()
                m = json.loads(raw)
                if m.get("id") == i:
                    if "error" in m:
                        raise RuntimeError(str(m["error"]))
                    return m.get("result", {})
                if "method" in m:
                    record_event(m)

        async def ev(expr):
            r = await cmd("Runtime.evaluate", expression=expr,
                          awaitPromise=True, returnByValue=True)
            if "exceptionDetails" in r:
                return None
            return r.get("result", {}).get("value")

        async def wait_for(expr, timeout=18, interval=0.12):
            t0 = time.time()
            while time.time() - t0 < timeout:
                v = await ev(expr)
                if v:
                    return v
                await asyncio.sleep(interval)
            return None

        async def click(sel):
            return await ev("""(function(){
              var el=document.querySelector(%s);
              if(!el) return false;
              el.click();
              return true;
            })()""" % json.dumps(sel))

        async def drain_events():
            # 发一个空求值命令，顺带排空已到达的 CDP 事件
            await ev("1")

        await cmd("Page.enable")
        await cmd("Runtime.enable")
        await cmd("Log.enable")
        await cmd("Page.navigate", url=BASE + "/")
        await wait_for("document.readyState === 'complete'", 20)

        # ---------- U1 登录页 / local-login ----------
        print("\n[U1] 登录页与本地 local 登录")
        ok_login = await wait_for(
            "!!document.querySelector('#loginPage')", 20)
        check("U1 登录页渲染", bool(ok_login))
        # local-login 入口依赖 /api/auth/me 返回 local_login_enabled，等它异步渲染
        await wait_for("!!document.querySelector('#loginLocal')", 10)
        login_els = await ev("""(function(){
          return ['#loginUsername','#loginPassword','#loginSubmit',
                  '#loginLocal','#loginLang','#loginTheme'].filter(function(s){
            return !!document.querySelector(s);
          });
        })()""") or []
        check("U1 登录表单与本地登录入口齐全",
              set(login_els) >= {"#loginUsername", "#loginPassword",
                                 "#loginSubmit", "#loginLocal"},
              str(login_els))
        # 登录页主题 / 语言可切换
        lang0 = await ev("document.documentElement.lang")
        await click("#loginLang")
        await asyncio.sleep(0.25)
        lang1 = await ev("document.documentElement.lang")
        check("U1 登录页可切换中英文", bool(lang0) and bool(lang1) and lang0 != lang1,
              "%s -> %s" % (lang0, lang1))
        await click("#loginLang")
        await asyncio.sleep(0.2)
        theme0 = await ev("document.documentElement.dataset.theme || 'dark'")
        await click("#loginTheme")
        await asyncio.sleep(0.2)
        theme1 = await ev("document.documentElement.dataset.theme || 'dark'")
        check("U1 登录页可切换深浅色", theme0 != theme1,
              "%s -> %s" % (theme0, theme1))
        await click("#loginTheme")
        await asyncio.sleep(0.15)
        clicked = await click("#loginLocal")
        entered = await wait_for(
            "!document.querySelector('#loginPage') && "
            "!!document.querySelector('#globalSearch') && "
            "!!document.querySelector('#tree')", 25)
        if not check("U1 点击 local 登录进入工作台",
                     bool(clicked) and bool(entered),
                     "clicked=%s entered=%s" % (clicked, entered)):
            return
        tok = await ev("localStorage.getItem('uvcat.token') || ''")
        check("U1 登录后保存认证令牌", bool(tok))

        # ---------- U2 核心模块 ----------
        print("\n[U2] 核心模块")
        await wait_for(
            "document.querySelectorAll('#modList .mod-btn').length > 0", 15)
        await wait_for(
            "document.querySelectorAll('#tree .tree-row.conn').length > 0", 15)
        # 等待对象树自动展开（startMain 会打开第一个连接）
        await wait_for("document.querySelector('.tree-row.conn.is-open')", 15)
        tree_ok = await ev("""(function(){
          var panel=document.querySelector('#pnlObjects');
          var tree=document.querySelector('#tree');
          var conn=document.querySelector('#tree .tree-row.conn');
          return !!(panel && tree && conn &&
                    conn.getAttribute('data-name') === 'ui_smoke_conn');
        })()""")
        check("U2 对象树面板与已保存连接渲染", bool(tree_ok),
              str(await ev("document.querySelector('#tree') ? document.querySelector('#tree').innerText.slice(0,120) : 'no tree'")))

        # 查询面板
        await click("#btnNewQuery")
        qok = await wait_for(
            "!!document.querySelector('#sqlInput') && "
            "!!document.querySelector('#btnRun')", 15)
        check("U2 打开查询面板（SQL 编辑器 + 运行按钮）", bool(qok))

        # 确认处于数据库功能模式
        async def switch_module_mode(index):
            ok = await ev("""(function(idx){
              var tabs=document.querySelectorAll('#modSwitch .ms-tab');
              if (!tabs.length || tabs.length <= idx) return false;
              if (tabs[idx].disabled) return false;
              tabs[idx].click();
              return true;
            })(%d)""" % index)
            await asyncio.sleep(0.3)
            return ok

        if not await ev("!!document.querySelector('#modList .mod-btn[data-mod=\"backup\"]')"):
            await switch_module_mode(0)

        async def open_module(mod, marker, label):
            await ev("""(function(){
              var b=document.querySelector('#modList .mod-btn[data-mod=%s]');
              if(!b) return false;
              b.click();
              return true;
            })()""" % json.dumps(mod))
            ok = await wait_for(
                "!!document.querySelector(%s) && "
                "((document.querySelector('#tabs .tab.active') || "
                "{getAttribute: function(){return ''}}).getAttribute('data-id') "
                "=== 'mod-%s' || "
                "!!document.querySelector('[data-tab=\"mod-%s\"]'))" %
                (json.dumps(marker), mod, mod), 18)
            check("U2 打开核心模块：%s" % label, bool(ok))
            return bool(ok)

        ok_backup = await open_module("backup", "#bkWrap", "备份与还原")
        ok_import = await open_module("import", "#imDrop", "导入向导")
        ok_export = await open_module("export", "#exGo", "导出")
        job_panels = await ev(
            "document.querySelectorAll('.jp-card').length") or 0
        check("U2 任务记录面板（JobPanel）渲染",
              ok_backup and ok_import and ok_export and job_panels >= 1,
              "jp-card=%s" % job_panels)

        # 系统模块：资源清理 / 服务设置
        await switch_module_mode(1)
        await wait_for(
            "!!document.querySelector('#modList .mod-btn[data-mod=\"storage-cleaner\"]')",
            12)
        ok_storage = await open_module("storage-cleaner", "#storageCleaner",
                                       "资源清理")
        await wait_for("!!document.querySelector('#storageCleaner')", 15)
        summary_ok = await wait_for(
            "!!document.querySelector('#scSummary') || "
            "!!document.querySelector('#scDenied')", 15)
        check("U2 资源清理模块渲染统计或权限提示", bool(ok_storage and summary_ok))
        # 切回系统模式后打开服务设置
        if not await ev("!!document.querySelector('#modList .mod-btn[data-mod=\"server-settings\"]')"):
            await switch_module_mode(1)
        ok_settings = await open_module("server-settings", "#serverSettingsPane",
                                        "服务设置")
        settings_fields = await wait_for(
            "!!document.querySelector('#serverBind') && "
            "!!document.querySelector('#serverPort')", 12)
        check("U2 服务设置表单字段", bool(ok_settings) and bool(settings_fields))

        # ---------- U3 全局搜索下拉 ----------
        print("\n[U3] 全局搜索下拉")
        await ev("""(function(){
          var el=document.querySelector('#globalSearch');
          if(!el) return false;
          el.focus();
          el.value='ui_smoke';
          el.dispatchEvent(new Event('input',{bubbles:true}));
          return true;
        })()""")
        pop = await wait_for(
            "document.querySelectorAll('#globalSearchPop .os-item').length > 0",
            10)
        pop_info = await ev("""(function(){
          var pop=document.querySelector('#globalSearchPop');
          if(!pop) return null;
          return {
            items: pop.querySelectorAll('.os-item').length,
            text: (pop.textContent || '').slice(0,200)
          };
        })()""")
        check("U3 全局搜索下拉有结果",
              bool(pop) and bool(pop_info) and pop_info.get("items", 0) > 0,
              str(pop_info))
        await ev("""(function(){
          var el=document.querySelector('#globalSearch');
          if(el){ el.value=''; el.dispatchEvent(new Event('input',{bubbles:true})); }
          document.dispatchEvent(new KeyboardEvent('keydown',{key:'Escape',bubbles:true}));
        })()""")
        await asyncio.sleep(0.2)

        # ---------- U4 中英文 / 深浅色 ----------
        print("\n[U4] 中英文与深浅色切换")
        lang_a = await ev("document.documentElement.lang")
        label_a = await ev("(document.querySelector('#btnNewQuery')||{}).textContent||''")
        await click("#btnLang")
        await wait_for("document.documentElement.lang !== %s" % json.dumps(lang_a), 6)
        lang_b = await ev("document.documentElement.lang")
        label_b = await ev("(document.querySelector('#btnNewQuery')||{}).textContent||''")
        check("U4 中英文切换生效",
              lang_a != lang_b and bool(lang_a) and bool(lang_b) and
              label_a != label_b,
              "%s/%s -> %s/%s" % (lang_a, label_a, lang_b, label_b))
        await click("#btnLang")
        await asyncio.sleep(0.25)
        theme_a = await ev("document.documentElement.dataset.theme || 'dark'")
        bg_a = await ev("getComputedStyle(document.documentElement).getPropertyValue('--bg').trim() || getComputedStyle(document.body).backgroundColor")
        await click("#btnTheme")
        await wait_for(
            "(document.documentElement.dataset.theme || 'dark') !== %s" %
            json.dumps(theme_a), 6)
        theme_b = await ev("document.documentElement.dataset.theme || 'dark'")
        bg_b = await ev("getComputedStyle(document.documentElement).getPropertyValue('--bg').trim() || getComputedStyle(document.body).backgroundColor")
        check("U4 深浅色切换生效",
              theme_a != theme_b and bool(bg_a) and bool(bg_b) and bg_a != bg_b,
              "%s/%s -> %s/%s" % (theme_a, bg_a, theme_b, bg_b))

        # ---------- U5 无 JS 异常 / console error ----------
        print("\n[U5] JS 异常与 console error")
        await drain_events()
        await asyncio.sleep(0.3)
        await drain_events()
        check("U5 无 JS 未捕获异常", len(js_exceptions) == 0,
              " | ".join(js_exceptions[:3]))
        check("U5 无 console error", len(console_errors) == 0,
              " | ".join(console_errors[:3]))

        # ---------- U6 375px 无横向溢出 ----------
        print("\n[U6] 375px 视口无横向溢出")
        # 回到查询标签，避免某个模块内部宽表格影响整体布局判断
        await ev("""(function(){
          var el=document.querySelector('#btnNewQuery');
          if(el) el.click();
        })()""")
        await asyncio.sleep(0.4)
        await cmd("Emulation.setDeviceMetricsOverride",
                  width=375, height=750, deviceScaleFactor=1, mobile=True)
        await asyncio.sleep(0.6)
        dims = await ev("""(function(){
          var de=document.documentElement;
          var b=document.body;
          return {
            inner: window.innerWidth,
            doc: de.scrollWidth,
            body: b ? b.scrollWidth : 0,
            client: de.clientWidth
          };
        })()""")
        check("U6 375px 无横向溢出",
              bool(dims) and max(dims.get("doc", 0), dims.get("body", 0))
              <= dims.get("inner", 375) + 1,
              str(dims))
        await cmd("Emulation.clearDeviceMetricsOverride")

        try:
            await ws.close()
        except Exception:
            pass
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass
        shutil.rmtree(profile, ignore_errors=True)
        shutil.rmtree(prep_dir, ignore_errors=True)


def run_browser():
    try:
        asyncio.run(browser_checks())
    except Exception as e:
        check("UI 浏览器验证执行", False, repr(e))


def main():
    global BASE, TOKEN
    if not (ROOT / "build" / "uvcat").exists():
        print("FAIL 缺少构建产物 build/uvcat")
        return 2
    env = UvcatTestEnv(start_proxy=False)
    try:
        env.start()
    except Exception as e:
        print("FAIL 临时实例启动失败: %s" % e)
        return 2
    try:
        BASE = env.direct_url
        TOKEN = env.token
        print("=" * 66)
        print("uvcat 前端冒烟 E2E（headless Chrome/CDP）")
        print("实例: %s  data-dir: %s" % (BASE, env.data_dir))
        print("=" * 66)
        run_browser()
    finally:
        env.stop()
    print("\n" + "=" * 66)
    print("PASS %d  FAIL %d  SKIP %d" % (len(PASS), len(FAIL), len(SKIP)))
    if FAIL:
        print("失败用例:", FAIL)
    print("=" * 66)
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
