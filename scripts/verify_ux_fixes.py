#!/usr/bin/env python3
"""UX/i18n/重启缺陷回归验收（#143 #144 #145 #147 #148 #149 #150）。

覆盖：
  R1 systemd 托管（默认 KillMode=control-group）下改端口重启：同 PID 自 exec、unit 保持 active、新端口可用
  R2 非 systemd 直接启动方式重启仍正常
  U1 #143 打开备份模块不对历史备份任务弹 toast；英文备份任务卡无中文残留
  U2 #144 调度标签页已打开时再次从备份页预填（定时导出 SQL）刷新 kind/连接/库/目标目录
  U3 #147/#148 JobPanel 目录还原 result.objects 可读摘要，无 [object Object]；英文界面各任务面板无中文混杂
  U4 #149 「还原已上传文件」英文弹窗无中文残留
  U5 #150 英文系统模块栏「服务设置」译为 Server Settings，12 个系统模块按钮无中文
  U6 #143 用户新创建的备份任务完成后只提示一次
"""
import asyncio
import atexit
import base64
import json
import os
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIN = os.environ.get("UVCAT_BIN", str(ROOT / "build" / "uvcat"))
WEB = Path(os.environ.get("UVCAT_WEB_ROOT", str(ROOT / "web")))
PASS, FAIL, NOTES = [], [], []
STATE = {"procs": [], "dirs": [], "files": [], "units": []}
SHOTS = tempfile.mkdtemp(prefix="uvcat-uxfix-shots-", dir="/tmp")
STATE["dirs"].append(SHOTS)


def check(name, cond, detail=""):
    cond = bool(cond)
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)[:260]) if detail else ""), flush=True)
    return cond


def note(msg):
    NOTES.append(msg)
    print("  [INFO]", msg, flush=True)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def child_env(extra=None):
    env = dict(os.environ)
    for k in ("INVOCATION_ID", "JOURNAL_STREAM", "NOTIFY_SOCKET"):
        env.pop(k, None)
    libs = [
        str(ROOT / "third_party" / "mysql-client" / "lib"),
        "/home/zwy/.local/opt/libuvcpp/1.16.0/lib",
        "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
        "/home/zwy/.local/opt/pg-client/lib",
        "/home/zwy/.local/opt/sqlite-client/lib",
        "/home/zwy/.local/opt/odbc-client/lib",
        "/home/zwy/.local/opt/mongo-client/lib",
        "/home/zwy/.local/opt/oracle-client/lib",
    ]
    parts = list(libs)
    for p in env.get("LD_LIBRARY_PATH", "").split(":"):
        if p and p not in parts:
            parts.append(p)
    env["LD_LIBRARY_PATH"] = ":".join(parts)
    env["MARIADB_PLUGIN_DIR"] = str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin")
    if extra:
        env.update(extra)
    return env


def http(base, path, payload=None, method=None, token=None, timeout=15):
    data = None
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    elif method == "POST":
        data = b"{}"
    h = {"Accept": "application/json", "Content-Type": "application/json"}
    if token:
        h["Authorization"] = "Bearer " + token
    req = urllib.request.Request(base + path, data=data, headers=h,
                                 method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            st = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        st = e.code
    except Exception as e:
        return 0, {"ok": False, "error": "%s: %s" % (type(e).__name__, e)}
    try:
        return st, json.loads(raw) if raw else {}
    except Exception:
        return st, {"ok": False, "error": raw[:300]}


def wait_health(base, timeout=20):
    end = time.time() + timeout
    while time.time() < end:
        st, r = http(base, "/api/health", timeout=2)
        if st == 200 and r.get("ok") is True:
            return True
        time.sleep(0.15)
    return False


def port_closed(port, timeout=10):
    end = time.time() + timeout
    while time.time() < end:
        s = socket.socket()
        s.settimeout(0.3)
        try:
            s.connect(("127.0.0.1", port))
            s.close()
            time.sleep(0.12)
        except Exception:
            s.close()
            return True
    return False


def kill_dir_pids(data_dir):
    marker = data_dir.encode("utf-8")
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        pid = int(name)
        if pid == os.getpid():
            continue
        try:
            cmd = open("/proc/%d/cmdline" % pid, "rb").read()
        except Exception:
            continue
        if marker in cmd and b"uvcat" in cmd:
            try:
                os.kill(pid, signal.SIGKILL)
            except Exception:
                pass


def cleanup():
    for unit in STATE["units"]:
        subprocess.run(["systemctl", "--user", "stop", unit],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(["systemctl", "--user", "reset-failed", unit],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for p in STATE["procs"]:
        try:
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=4)
                except Exception:
                    p.kill()
        except Exception:
            pass
    for f in STATE["files"]:
        try:
            if os.path.exists(f):
                os.remove(f)
        except OSError:
            pass
    for d in STATE["dirs"]:
        try:
            kill_dir_pids(d)
            shutil.rmtree(d, ignore_errors=True)
        except Exception:
            pass


atexit.register(cleanup)


def start_instance(data_dir, port):
    log = open(os.path.join(data_dir, "instance.log"), "wb")
    proc = subprocess.Popen(
        [BIN, "--data-dir", data_dir, "--web-root", str(WEB),
         "--bind", "127.0.0.1", "--port", str(port)],
        stdout=log, stderr=subprocess.STDOUT, env=child_env(), cwd=str(ROOT))
    STATE["procs"].append(proc)
    base = "http://127.0.0.1:%d" % port
    return proc, base, log


def test_restart_systemd():
    print("\n[R1] systemd 托管（默认 KillMode=control-group）重启自切换")
    if not shutil.which("systemd-run"):
        check("R1 systemd-run 可用", False, "缺少 systemd-run")
        return
    probe = subprocess.run(["systemctl", "--user", "is-system-running"],
                           capture_output=True, text=True)
    if probe.returncode != 0 and probe.stdout.strip() not in (
            "running", "degraded", "starting", "initializing"):
        check("R1 systemd user bus 可用", False,
              (probe.stdout + probe.stderr).strip())
        return
    d = tempfile.mkdtemp(prefix="uvcat-uxfix-sd-", dir="/tmp")
    STATE["dirs"].append(d)
    p1, p2 = free_port(), free_port()
    while p2 == p1:
        p2 = free_port()
    unit = "uvcat-cc-test-%d" % os.getpid()
    STATE["units"].append(unit)
    base1 = "http://127.0.0.1:%d" % p1
    base2 = "http://127.0.0.1:%d" % p2
    env = child_env()
    cmd = [
        "systemd-run", "--user", "--unit=" + unit, "--collect",
        "--working-directory=" + str(ROOT),
        "/usr/bin/env", "LD_LIBRARY_PATH=" + env["LD_LIBRARY_PATH"],
        BIN, "--data-dir", d, "--web-root", str(WEB),
        "--bind", "127.0.0.1", "--port", str(p1),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if not check("R1 systemd-run 启动临时实例", r.returncode == 0,
                 (r.stdout + r.stderr).strip()[:200]):
        return
    try:
        check("R1 systemd 实例旧端口健康", wait_health(base1), base1)
        km = subprocess.run(
            ["systemctl", "--user", "show", "-p", "KillMode", "--value", unit],
            capture_output=True, text=True).stdout.strip()
        check("R1 临时 unit 使用默认 KillMode=control-group", km == "control-group", km)
        pid1 = subprocess.run(
            ["systemctl", "--user", "show", "-p", "MainPID", "--value", unit],
            capture_output=True, text=True).stdout.strip()
        st, r = http(base1, "/api/auth/local-login", {}, token="")
        tok = r.get("token") or ""
        check("R1 local-login 成功", st == 200 and bool(tok))
        st, r = http(base1, "/api/server/settings", {
            "bind": "127.0.0.1", "port": p2,
            "access": {"whitelist_enabled": False, "blacklist_enabled": False,
                       "whitelist": ["127.0.0.1"], "blacklist": []},
        }, token=tok)
        check("R1 保存新端口", st == 200 and r.get("ok") is True, str(r)[:160])
        st, r = http(base1, "/api/server/restart", {}, token=tok)
        check("R1 调用 restart 返回 restarting 与新端口",
              st == 200 and r.get("restarting") is True and r.get("port") == p2,
              str(r)[:160])
        ok2 = wait_health(base2, timeout=20)
        check("R1 新端口健康", ok2, base2)
        check("R1 旧端口已关闭", port_closed(p1, timeout=10))
        time.sleep(2.0)
        st, h = http(base2, "/api/health", timeout=3)
        active = subprocess.run(["systemctl", "--user", "is-active", unit],
                                capture_output=True, text=True).stdout.strip()
        pid2 = subprocess.run(
            ["systemctl", "--user", "show", "-p", "MainPID", "--value", unit],
            capture_output=True, text=True).stdout.strip()
        check("R1 2 秒后新端口仍可访问且 unit=active",
              st == 200 and h.get("ok") is True and active == "active",
              "health=%s active=%s" % (st, active))
        check("R1 同 PID 自 exec（PID 不变）", bool(pid1) and pid1 == pid2 and pid1 != "0",
              "pid1=%s pid2=%s" % (pid1, pid2))
        st, r = http(base2, "/api/auth/local-login", {}, token="")
        check("R1 重启后新端口业务 API 可用", st == 200 and bool(r.get("token")))
    finally:
        subprocess.run(["systemctl", "--user", "stop", unit],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(["systemctl", "--user", "reset-failed", unit],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def test_restart_direct():
    print("\n[R2] 非 systemd 直接启动方式重启回归")
    d = tempfile.mkdtemp(prefix="uvcat-uxfix-direct-", dir="/tmp")
    STATE["dirs"].append(d)
    p1, p2 = free_port(), free_port()
    while p2 == p1:
        p2 = free_port()
    base1 = "http://127.0.0.1:%d" % p1
    base2 = "http://127.0.0.1:%d" % p2
    proc, _, _ = start_instance(d, p1)
    check("R2 直接启动实例健康", wait_health(base1), base1)
    st, r = http(base1, "/api/auth/local-login", {}, token="")
    tok = r.get("token") or ""
    check("R2 local-login 成功", st == 200 and bool(tok))
    st, r = http(base1, "/api/server/settings", {
        "bind": "127.0.0.1", "port": p2,
        "access": {"whitelist_enabled": False, "blacklist_enabled": False,
                   "whitelist": ["127.0.0.1"], "blacklist": []},
    }, token=tok)
    check("R2 保存新端口", st == 200 and r.get("ok") is True, str(r)[:160])
    st, r = http(base1, "/api/server/restart", {}, token=tok)
    check("R2 调用 restart 返回重启信息",
          st == 200 and r.get("restarting") is True and r.get("port") == p2)
    check("R2 新端口健康", wait_health(base2, timeout=20), base2)
    check("R2 旧端口已关闭", port_closed(p1, timeout=10))
    time.sleep(1.0)
    st, h = http(base2, "/api/health")
    check("R2 新进程存活且新端口可访问",
          st == 200 and h.get("ok") is True, str(h)[:120])
    kill_dir_pids(d)


async def browser_checks(base, token, conn_name, restore_job_id, backup_job_id):
    try:
        import websockets
    except Exception as e:
        check("U 浏览器验证依赖 websockets", False, str(e))
        return
    chrome = shutil.which("google-chrome") or shutil.which("chromium") or shutil.which("chromium-browser")
    if not chrome:
        check("U 浏览器验证依赖 Chrome", False, "未找到 google-chrome/chromium")
        return
    cport = free_port()
    profile = tempfile.mkdtemp(prefix="uvcat-uxfix-chrome-", dir="/tmp")
    STATE["dirs"].append(profile)
    proc = subprocess.Popen(
        [chrome, "--headless=new", "--disable-gpu", "--no-sandbox",
         "--remote-debugging-port=%d" % cport, "--user-data-dir=" + profile,
         "--window-size=1440,1000", "--hide-scrollbars",
         "--disable-extensions", "--no-first-run", "about:blank"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    STATE["procs"].append(proc)
    ws = None
    try:
        ws_url = None
        for _ in range(100):
            try:
                with urllib.request.urlopen(
                        "http://127.0.0.1:%d/json/list" % cport, timeout=2) as rr:
                    for td in json.loads(rr.read().decode()):
                        if td.get("type") == "page":
                            ws_url = td.get("webSocketDebuggerUrl")
                            break
                if ws_url:
                    break
            except Exception:
                pass
            await asyncio.sleep(0.2)
        if not check("U Chrome 调试端口就绪", bool(ws_url)):
            return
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
                        raise RuntimeError(str(m["error"]))
                    return m.get("result", {})

        async def ev(expr):
            r = await cmd("Runtime.evaluate", expression=expr,
                          awaitPromise=True, returnByValue=True)
            if "exceptionDetails" in r:
                return {"__err": str(r["exceptionDetails"])[:240]}
            return r.get("result", {}).get("value")

        async def wait_for(expr, timeout=15, interval=0.12):
            end = time.time() + timeout
            while time.time() < end:
                v = await ev(expr)
                if v:
                    return v
                await asyncio.sleep(interval)
            return None

        async def shot(name):
            r = await cmd("Page.captureScreenshot", format="png")
            path = os.path.join(SHOTS, name)
            with open(path, "wb") as f:
                f.write(base64.b64decode(r.get("data", "")))
            return path

        async def switch_db_mode():
            await ev("""(function(){
              var tabs=document.querySelectorAll('#modSwitch .ms-tab');
              if(tabs && tabs.length) tabs[0].click();
              return true;
            })()""")
            await asyncio.sleep(0.25)

        async def switch_sys_mode():
            await ev("""(function(){
              var tabs=document.querySelectorAll('#modSwitch .ms-tab');
              if(tabs && tabs.length > 1) tabs[1].click();
              return true;
            })()""")
            await asyncio.sleep(0.25)

        async def open_module(mod, ready):
            await switch_db_mode()
            await wait_for("!!document.querySelector('#modList [data-mod=%s]')" % json.dumps(mod), 10)
            await ev("(function(){var b=document.querySelector('#modList [data-mod=%s]'); if(b) b.click(); return !!b;})()" % json.dumps(mod))
            return await wait_for(ready, 15)

        await cmd("Page.enable")
        await cmd("Runtime.enable")
        await cmd("Page.navigate", url=base + "/")
        await asyncio.sleep(0.8)
        await ev("localStorage.setItem('uvcat.token', %s); localStorage.setItem('uvcat.lang','zh'); localStorage.setItem('uvcat.theme','dark'); location.reload();" % json.dumps(token))
        await wait_for("!!document.querySelector('#modList')", 20)
        await asyncio.sleep(0.4)

        # ---------- U1 #143 ----------
        print("\n[U1] #143 备份历史任务不弹 toast / 英文任务卡")
        ok = await open_module("backup", "!!document.querySelector('.pane.active #bkWrap')")
        check("U1 打开备份模块", bool(ok))
        await wait_for("document.querySelectorAll('#bkJobList .bk-job').length > 0", 12)
        await asyncio.sleep(1.4)
        toasts = await ev("Array.from(document.querySelectorAll('#toasts .toast')).map(function(x){return (x.textContent||'').trim();})")
        job_rows = await ev("Array.from(document.querySelectorAll('#bkJobList .bk-job')).map(function(x){return (x.textContent||'').trim();})")
        check("U1 历史备份任务卡已渲染", bool(job_rows) and len(job_rows) >= 1,
              "rows=%d" % (len(job_rows or [])))
        hist_toasts = [x for x in (toasts or []) if any(w in x for w in ("备份完成", "压缩完成", "任务失败", "任务已取消", "Backup finished", "Compression finished", "Job failed"))]
        check("U1 打开备份模块不对历史任务弹任何 toast",
              len(toasts or []) == 0 and len(hist_toasts) == 0,
              json.dumps(toasts or [], ensure_ascii=False)[:220])
        await ev("document.querySelector('#btnLang').click()")
        await asyncio.sleep(0.6)
        en_card = await ev("(document.querySelector('#bkJobs')||{}).innerText||''")
        cjk_card = [c for c in (en_card or "") if "一" <= c <= "鿿"]
        check("U1 英文备份任务卡无中文残留且状态/按钮已翻译",
              not cjk_card and "Backup jobs" in en_card and
              ("Completed" in en_card or "Failed" in en_card or "Backup" in en_card),
              en_card[:260].replace("\n", " | "))
        await shot("u1-backup-en.png")

        # ---------- U3 #147/#148 JobPanel ----------
        print("\n[U3] #147/#148 JobPanel 对象摘要与英文面板")
        await wait_for("document.querySelectorAll('.pane.active .jp-card .jp-job').length > 0", 12)
        jp = await ev("(document.querySelector('.pane.active .jp-card')||{}).innerText||''")
        check("U3 目录还原 result.objects 无 [object Object] 且显示可读摘要",
              "[object Object]" not in jp and "table restore_t: ok" in jp and
              "+1200 rows" in jp, jp[:320].replace("\n", " | "))
        jpcjk = [c for c in (jp or "") if "一" <= c <= "鿿"]
        check("U3 备份页 JobPanel 英文无中文残留（含子类型/时间/操作人）",
              not jpcjk and "Directory backup" in jp and "Started" in jp and
              "开始" not in jp, jp[:320].replace("\n", " | "))
        await shot("u3-backup-jobpanel-en.png")

        # export module JobPanel
        ok = await open_module("export", "!!document.querySelector('.pane.active .jp-card')")
        await wait_for("document.querySelectorAll('.pane.active .jp-card .jp-job').length > 0", 10)
        ex = await ev("(document.querySelector('.pane.active .jp-card')||{}).innerText||''")
        check("U3 导出模块 JobPanel 英文无中文残留且子类型已翻译",
              bool(ok) and "Result export" in ex and
              not any("一" <= c <= "鿿" for c in ex),
              ex[:260].replace("\n", " | "))

        # import module JobPanel (failed SQL job)
        ok = await open_module("import", "!!document.querySelector('.pane.active .jp-card')")
        await wait_for("document.querySelectorAll('.pane.active .jp-card .jp-job').length > 0", 10)
        im = await ev("(document.querySelector('.pane.active .jp-card')||{}).innerText||''")
        check("U3 导入模块 JobPanel 英文无中文残留且服务端错误已英文映射",
              bool(ok) and "SQL import" in im and
              ("SQLite prepare statement failed" in im or "prepare statement failed" in im) and
              not any("一" <= c <= "鿿" for c in im),
              im[:280].replace("\n", " | "))

        # sqldump module JobPanel
        ok = await open_module("sqldump", "!!document.querySelector('.pane.active .jp-card')")
        await asyncio.sleep(0.5)
        sd = await ev("(document.querySelector('.pane.active .jp-card')||{}).innerText||''")
        check("U3 SQL 导出模块 JobPanel 英文无中文残留",
              bool(ok) and not any("一" <= c <= "鿿" for c in (sd or "")),
              (sd or "")[:200].replace("\n", " | "))

        # ---------- U4 #149 upload restore modal ----------
        print("\n[U4] #149 上传还原弹窗英文")
        ok = await open_module("backup", "!!document.querySelector('.pane.active #bkWrap')")
        await wait_for("!!document.querySelector('#bkFilePicker')", 10)
        await ev("""(function(){
          var input=document.querySelector('#bkFilePicker');
          var f=new File(["CREATE TABLE IF NOT EXISTS uxfix_up (id INTEGER PRIMARY KEY);\\n"],
            "uxfix-upload.sql", {type:"text/plain"});
          var dt=new DataTransfer(); dt.items.add(f);
          input.files=dt.files;
          input.dispatchEvent(new Event('change',{bubbles:true}));
          return true;
        })()""")
        appeared = await wait_for("""(function(){
          return Array.from(document.querySelectorAll('#bkUploads .bk-upload-row'))
            .some(function(r){ return (r.textContent||'').indexOf('uxfix-upload.sql')>=0; });
        })()""", 12)
        check("U4 上传 .sql 文件出现在已上传文件列表", bool(appeared))
        await ev("""(function(){
          var r=Array.from(document.querySelectorAll('#bkUploads .bk-upload-row'))
            .find(function(x){return (x.textContent||'').indexOf('uxfix-upload.sql')>=0;});
          if(r) r.querySelector('.bk-up-restore').click();
          return !!r;
        })()""")
        modal = await wait_for("!!document.querySelector('#bkUpRsGo')", 8)
        await asyncio.sleep(0.3)
        mtxt = await ev("(function(){var m=document.querySelector('#bkUpRsGo'); var b=m?m.closest('.modal'):null; return b?b.innerText:'';})()")
        check("U4 上传还原弹窗英文无中文且无「目标Connection」类替换",
              bool(modal) and "Target connection" in (mtxt or "") and
              "Target schema / database" in (mtxt or "") and
              "Submitted via POST /api/jobs/start: kind=restore, subtype=sql, upload_id" in (mtxt or "") and
              "目标Connection" not in (mtxt or "") and
              not any("一" <= c <= "鿿" for c in (mtxt or "")),
              (mtxt or "")[:320].replace("\n", " | "))
        await shot("u4-upload-restore-en.png")
        await ev("var b=document.querySelector('#bkUpRsCancel'); if(b) b.click();")

        # ---------- U5 #150 system module labels ----------
        print("\n[U5] #150 英文系统模块栏「服务设置」")
        await switch_sys_mode()
        await wait_for("document.querySelectorAll('#modList .mod-btn').length > 0 && !!document.querySelector('#modList [data-mod=\"server-settings\"]')", 10)
        await asyncio.sleep(0.5)
        mods = await ev("(function(){var out=[]; var bs=document.querySelectorAll('#modList .mod-btn'); for(var i=0;i<bs.length;i++){out.push({mod:bs[i].getAttribute('data-mod'), text:(bs[i].textContent||'').trim()});} return out;})()")
        ss = next((x for x in (mods or []) if x.get("mod") == "server-settings"), {})
        cjk_mods = [x for x in (mods or []) if any("一" <= c <= "鿿" for c in (x.get("text") or ""))]
        check("U5 server-settings 按钮英文为 Server Settings",
              ss.get("text") == "Server Settings", str(ss))
        check("U5 系统模块 12 个按钮英文均无中文残留",
              len(mods or []) == 12 and not cjk_mods,
              json.dumps(cjk_mods, ensure_ascii=False)[:220])

        # ---------- U2 #144 schedule prefill refresh ----------
        print("\n[U2] #144 已打开调度标签页时再次预填刷新")
        await open_module("backup", "!!document.querySelector('.pane.active #bkWrap')")
        await wait_for("!!document.querySelector('.pane.active #bkConn')", 10)
        await ev("""(function(){
          var c=document.querySelector('.pane.active #bkConn');
          if(c && c.value !== %s) { c.value=%s; c.dispatchEvent(new Event('change',{bubbles:true})); }
          var s=document.querySelector('.pane.active #bkSchema');
          if(s) { s.value='main'; s.dispatchEvent(new Event('input',{bubbles:true})); s.dispatchEvent(new Event('change',{bubbles:true})); }
          return c?c.value:'';
        })()""" % (json.dumps(conn_name), json.dumps(conn_name)))
        await asyncio.sleep(0.5)
        await ev("document.querySelector('.pane.active #bkSchedule').click()")
        ok1 = await wait_for("!!document.querySelector('.pane.active #schTaskKind')", 12)
        await wait_for("(function(){var s=document.querySelector('#schSchema');return s && s.value==='main';})()", 10)
        f1 = await ev("""(function(){
          var q=function(s){return document.querySelector(s);};
          return {kind:q('#schTaskKind')?q('#schTaskKind').value:null, conn:q('#schConn')?q('#schConn').value:null,
                  schema:q('#schSchema')?q('#schSchema').value:null, outDir:q('#schOutDir')?q('#schOutDir').value:null,
                  active:(q('[data-sch-tab="new"].on')||{}).textContent||''};
        })()""")
        check("U2 第一次预填 schema/连接/库",
              bool(ok1) and f1.get("kind") == "schema" and f1.get("conn") == conn_name and
              f1.get("schema") == "main", json.dumps(f1, ensure_ascii=False))
        # 在调度表单里留下旧的 outDir 值，验证第二次预填会重置
        await ev("""(function(){var o=document.querySelector('#schOutDir'); if(o){o.value='/tmp/old-out'; o.dispatchEvent(new Event('input',{bubbles:true}));} return true;})()""")
        await switch_db_mode()
        await wait_for("!!document.querySelector('#modList [data-mod=\"backup\"]')", 10)
        await ev("document.querySelector('#modList [data-mod=\"backup\"]').click()")
        await wait_for("!!document.querySelector('.pane.active #bkWrap')", 10)
        await wait_for("!!document.querySelector('.pane.active #bkScheduleSql')", 10)
        await ev("document.querySelector('.pane.active #bkScheduleSql').click()")
        ok2 = await wait_for("(function(){var k=document.querySelector('.pane.active #schTaskKind'); return k && k.value==='dump_sql';})()", 12)
        await asyncio.sleep(0.4)
        f2 = await ev("""(function(){
          var q=function(s){return document.querySelector('.pane.active ' + s) || document.querySelector(s);};
          return {kind:q('#schTaskKind')?q('#schTaskKind').value:null, conn:q('#schConn')?q('#schConn').value:null,
                  schema:q('#schSchema')?q('#schSchema').value:null, outDir:q('#schOutDir')?q('#schOutDir').value:null,
                  active:(document.querySelector('.pane.active [data-sch-tab="new"].on')||{}).textContent||'',
                  newTabOn:!!document.querySelector('.pane.active [data-sch-tab="new"].on'),
                  tabCount:document.querySelectorAll('#tabs .tab[data-id="mod-schedule"]').length};
        })()""")
        check("U2 调度标签页未关闭时再次预填切换为 dump_sql 并重置字段",
              bool(ok2) and f2.get("kind") == "dump_sql" and f2.get("conn") == conn_name and
              f2.get("schema") == "main" and f2.get("outDir") == "" and
              (f2.get("newTabOn") or "新建" in (f2.get("active") or "") or "New" in (f2.get("active") or "")),
              json.dumps(f2, ensure_ascii=False))
        await shot("u2-schedule-dumpsql.png")

        # ---------- U6 #143 new job completion toast once ----------
        print("\n[U6] #143 用户新建备份任务仅提示一次")
        await switch_db_mode()
        await wait_for("!!document.querySelector('#modList [data-mod=\"backup\"]')", 10)
        await ev("document.querySelector('#modList [data-mod=\"backup\"]').click()")
        await wait_for("!!document.querySelector('.pane.active #bkGo')", 10)
        await wait_for("!!document.querySelector('.pane.active #bkConn')", 10)
        await ev("""(function(){
          var c=document.querySelector('.pane.active #bkConn');
          if(c && c.value !== %s) { c.value=%s; c.dispatchEvent(new Event('change',{bubbles:true})); }
          var s=document.querySelector('.pane.active #bkSchema');
          if(s) { s.value='main'; s.dispatchEvent(new Event('input',{bubbles:true})); s.dispatchEvent(new Event('change',{bubbles:true})); }
          var f=document.querySelector('.pane.active #bkFmt');
          if(f) { f.value='uvb'; f.dispatchEvent(new Event('change',{bubbles:true})); }
          return true;
        })()""" % (json.dumps(conn_name), json.dumps(conn_name)))
        await asyncio.sleep(0.6)
        # 记录点击前的旧任务数
        before_ids = await ev("Array.from(document.querySelectorAll('#bkJobList .bk-job')).map(function(x){return x.getAttribute('data-job-id');})")
        await ev("document.querySelector('.pane.active #bkGo').click()")
        seen_toast_texts = []
        deadline = time.time() + 12
        done_seen = 0
        while time.time() < deadline:
            ts = await ev("Array.from(document.querySelectorAll('#toasts .toast')).map(function(x){return (x.textContent||'').trim();})")
            for x in (ts or []):
                if x not in seen_toast_texts:
                    seen_toast_texts.append(x)
                if "Backup finished" in x or "Compression finished" in x or "备份完成" in x or "压缩完成" in x:
                    done_seen = max(done_seen, sum(1 for y in (ts or []) if "Backup finished" in y or "Compression finished" in y or "备份完成" in y or "压缩完成" in y))
            await asyncio.sleep(0.15)
            if done_seen and any(("Backup finished" in x or "备份完成" in x) for x in seen_toast_texts):
                # 再多观察 1.2s 确认不重复弹
                if time.time() > deadline - 10.5:
                    break
        after_ids = await ev("Array.from(document.querySelectorAll('#bkJobList .bk-job')).map(function(x){return x.getAttribute('data-job-id');})")
        new_ids = [x for x in (after_ids or []) if x not in (before_ids or [])]
        fin_count = sum(1 for x in seen_toast_texts if ("Backup finished" in x or "压缩完成" in x or "Compression finished" in x or "备份完成" in x))
        check("U6 页面新建备份任务完成并出现新任务",
              bool(new_ids) and fin_count >= 1, "new=%s toasts=%s" % (new_ids, json.dumps(seen_toast_texts, ensure_ascii=False)[:240]))
        check("U6 完成事件只提示一次（不刷屏）", fin_count == 1 and done_seen <= 1,
              "fin_count=%s max_simultaneous=%s" % (fin_count, done_seen))
        await shot("u6-backup-complete-toast.png")

        print("  截图目录:", SHOTS)
    finally:
        if ws:
            try:
                await ws.close()
            except Exception:
                pass
        try:
            proc.terminate()
            proc.wait(timeout=4)
        except Exception:
            pass


def setup_ui_instance():
    d = tempfile.mkdtemp(prefix="uvcat-uxfix-ui-", dir="/tmp")
    STATE["dirs"].append(d)
    port = free_port()
    base = "http://127.0.0.1:%d" % port
    proc, base, log = start_instance(d, port)
    if not check("U0 临时 UI 实例启动并健康", wait_health(base), base):
        return None
    st, r = http(base, "/api/auth/local-login", {}, token="")
    tok = r.get("token") or ""
    if not check("U0 local-login 成功", st == 200 and bool(tok)):
        return None
    dbpath = os.path.join(d, "uxfix.sqlite")
    con = sqlite3.connect(dbpath)
    con.execute("CREATE TABLE restore_t (id INTEGER PRIMARY KEY, v TEXT)")
    con.executemany("INSERT INTO restore_t VALUES (?, ?)", [(i, "v%d" % i) for i in range(1, 1201)])
    con.commit()
    con.close()
    conn_name = "uxfix_conn"
    st, r = http(base, "/api/connections", {
        "name": conn_name, "kind": "sqlite", "database": dbpath}, token=tok)
    st, r = http(base, "/api/connections/open", {"name": conn_name}, token=tok)
    cid = r.get("connection_id") or ""
    check("U0 建立并打开 SQLite 连接", st == 200 and bool(cid), str(r)[:160])
    # 1) 历史备份任务（旧任务卡）
    st, r = http(base, "/api/backup/job/start", {
        "connection_id": cid, "schema": "main", "kind": "uvb", "scope": "full"}, token=tok)
    bkid = r.get("job_id")
    bj = {}
    if bkid:
        for _ in range(400):
            st, bj = http(base, "/api/backup/job?id=" + urllib.parse.quote(bkid), token=tok)
            if bj.get("state") in ("done", "failed", "cancelled"):
                break
            time.sleep(0.03)
    check("U0 生成历史备份任务（done）",
          bool(bkid) and bj.get("state") == "done",
          "id=%s state=%s err=%s" % (bkid, bj.get("state"), str(bj.get("error", ""))[:100]))
    # 2) 目录备份 + 目录还原任务（result.objects 数组）
    bdir = os.path.join(d, "dirdump")
    st, r = http(base, "/api/backup/schema", {
        "connection_id": cid, "schema": "main", "output_dir": bdir}, token=tok)
    check("U0 生成目录型备份", st == 200 and r.get("ok") is True, str(r)[:160])
    st, r = http(base, "/api/jobs/start", {
        "kind": "restore", "subtype": "dir", "connection_id": cid,
        "dir": bdir, "target_schema": "main", "overwrite": True}, token=tok)
    rjid = r.get("job_id")
    rj = {}
    if rjid:
        for _ in range(400):
            st, rj = http(base, "/api/job?id=" + urllib.parse.quote(rjid), token=tok)
            if rj.get("state") in ("done", "failed", "cancelled"):
                break
            time.sleep(0.03)
    objs = (rj.get("result") or {}).get("objects")
    check("U0 生成目录还原任务且 result.objects 为对象数组",
          rj.get("state") == "done" and isinstance(objs, list) and len(objs) >= 1,
          "id=%s state=%s objects=%s" % (rjid, rj.get("state"), json.dumps(objs, ensure_ascii=False)[:180]))
    # 3) 导出 result/table sql 任务 + 失败导入任务
    st, r = http(base, "/api/jobs/start", {
        "kind": "export", "subtype": "result", "connection_id": cid,
        "sql": "SELECT * FROM restore_t", "format": "csv",
        "schema": "main", "table": "restore_t"}, token=tok)
    ejid = r.get("job_id")
    if ejid:
        for _ in range(400):
            st, ej = http(base, "/api/job?id=" + urllib.parse.quote(ejid), token=tok)
            if ej.get("state") in ("done", "failed", "cancelled"):
                break
            time.sleep(0.03)
    check("U0 生成导出任务（done）", bool(ejid))
    st, r = http(base, "/api/jobs/start", {
        "kind": "import", "subtype": "sql", "connection_id": cid, "schema": "main",
        "sql": "THIS IS NOT VALID SQL;"}, token=tok)
    iid = r.get("job_id")
    if iid:
        for _ in range(200):
            st, ij = http(base, "/api/job?id=" + urllib.parse.quote(iid), token=tok)
            if ij.get("state") in ("done", "failed", "cancelled"):
                break
            time.sleep(0.03)
    check("U0 生成失败导入任务（failed）", bool(iid))
    return base, tok, conn_name, rjid, bkid


def main():
    print("=" * 72)
    print("uxfix 回归验收：", BIN)
    print("web root:", WEB)
    print("=" * 72)
    test_restart_systemd()
    test_restart_direct()
    ui = setup_ui_instance()
    if not ui:
        print("UI 准备失败")
    else:
        base, tok, conn_name, rjid, bkid = ui
        try:
            asyncio.run(browser_checks(base, tok, conn_name, rjid, bkid))
        except Exception as e:
            check("U 浏览器验证执行", False, "%s: %s" % (type(e).__name__, e))
    print("\n" + "=" * 72)
    print("PASS %d  FAIL %d" % (len(PASS), len(FAIL)))
    if NOTES:
        print("说明:")
        for x in NOTES:
            print("  -", x)
    if FAIL:
        print("失败:")
        for x in FAIL:
            print("  ✗", x)
    print("=" * 72)
    return 1 if FAIL else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        cleanup()
