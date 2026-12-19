#!/usr/bin/env python3
"""Issue #140: Redis connection / db node context menu must be Redis, not MySQL (Vue dev)."""
import asyncio, json, os, subprocess, sys, tempfile, time, urllib.request
import websockets

BASE = os.environ.get("BASE", "http://127.0.0.1:8757")
SCRATCH = "/home/zwy/.hermes/cache/scratch"
PORT = 9391
PASS, FAIL = [], []

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""), flush=True)

STEP_JS = r"""async (args) => {
  const [connName, nodeType, nodeName] = args;
  const wait = ms => new Promise(r => setTimeout(r, ms));
  const rows = () => [...document.querySelectorAll('#tree .tree-row')];
  const ensure = async (fn, n) => { for (let i = 0; i < (n || 120); i++) { if (fn()) return true; await wait(150); } return false; };
  const closeMenu = async () => { document.body.click(); await wait(120); };
  await closeMenu();
  let row = rows().find(x => x.dataset.type === 'connection' && x.dataset.name === connName);
  if (!row) return { err: 'no conn row', names: rows().map(x => x.dataset.name + ':' + x.dataset.type).slice(0, 30) };
  if (nodeType !== 'connection') {
    if (!row.querySelector('.chev.open')) { row.click(); await wait(900); }
    await ensure(() => rows().some(x => x.dataset.type === nodeType && x.dataset.name === nodeName), 120);
    row = rows().find(x => x.dataset.type === nodeType && x.dataset.name === nodeName);
    if (!row) return { err: 'no node row', names: rows().map(x => x.dataset.name + ':' + x.dataset.type).slice(0, 60) };
  }
  const r = row.getBoundingClientRect();
  row.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: Math.round(r.left + 60), clientY: Math.round(r.top + 10) }));
  await wait(350);
  const m = document.getElementById('treeCtxMenu');
  if (!m) return { err: 'no menu' };
  const title = (m.querySelector('.menu-title') || {}).textContent || '';
  const items = [...m.querySelectorAll('button')].map(b => b.textContent.trim() + (b.disabled ? ' [disabled]' : ''));
  return { ok: true, title, items };
}"""

OPEN_FIRST_JS = r"""async () => {
  const wait = ms => new Promise(r => setTimeout(r, ms));
  const ensure = async (fn, n) => { for (let i = 0; i < (n || 80); i++) { if (fn()) return true; await wait(150); } return false; };
  const rows = () => [...document.querySelectorAll('#tree .tree-row')];
  const row = rows().find(x => x.dataset.type === 'connection' && x.dataset.name === 'local-redis');
  if (!row) return { err: 'no redis conn row', names: rows().map(x => x.dataset.name + ':' + x.dataset.type).slice(0, 30) };
  if (!row.querySelector('.chev.open')) { row.click(); await wait(1200); }
  const kids = rows().filter(x => x.dataset.conn === 'local-redis' && x.dataset.type === 'db').map(x => x.dataset.name);
  return { opened: true, redisDbs: kids, count: kids.length };
}"""

CLICK_ITEM_JS = r"""async (label) => {
  const wait = ms => new Promise(r => setTimeout(r, ms));
  const m = document.getElementById('treeCtxMenu');
  if (!m) return { err: 'no menu' };
  const b = [...m.querySelectorAll('button')].find(x => x.textContent.includes(label));
  if (!b) return { err: 'no item ' + label };
  b.click();
  await wait(900);
  const tabs = [...document.querySelectorAll('#tabs .tab, .doc-tab, .tab')].map(x => x.textContent.replace(/\s+/g, ' ').trim()).slice(0, 20);
  return { ok: true, tabs, active: (document.querySelector('#tabs .tab.active') || document.querySelector('.tab.active') || {}).textContent || '' };
}"""

ERRORS_JS = "window.__errs140 || []"

class CDP:
    def __init__(self, ws):
        self.ws = ws; self.i = 0
    async def call(self, method, params=None):
        self.i += 1; mid = self.i
        await self.ws.send(json.dumps({"id": mid, "method": method, "params": params or {}}))
        while True:
            msg = json.loads(await self.ws.recv())
            if msg.get("id") == mid:
                return msg
    async def ev(self, expr):
        r = await self.call("Runtime.evaluate", {"expression": expr, "awaitPromise": True, "returnByValue": True})
        res = r.get("result", {}).get("result", {})
        if "value" in res:
            return res["value"]
        return {"err": "eval", "detail": r.get("result", {})}
    async def step(self, conn, typ, name):
        expr = "(" + STEP_JS + ")(" + json.dumps([conn, typ, name], ensure_ascii=False) + ")"
        return await self.ev(expr)

async def run():
    profile = tempfile.mkdtemp(prefix="uvcat-chrome-140-", dir=SCRATCH)
    proc = subprocess.Popen(["google-chrome", "--headless=new", "--disable-gpu", "--no-sandbox",
                             f"--remote-debugging-port={PORT}", "--user-data-dir=" + profile,
                             "--window-size=1440,900", "--hide-scrollbars", "about:blank"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        ws_url = None
        for _ in range(80):
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/json/list", timeout=2) as rr:
                    tabs = json.loads(rr.read())
                pg = [t for t in tabs if t.get("type") == "page"]
                if pg:
                    ws_url = pg[0]["webSocketDebuggerUrl"]; break
            except Exception:
                pass
            time.sleep(0.25)
        if not ws_url:
            print("chrome failed"); sys.exit(1)
        async with websockets.connect(ws_url, max_size=20_000_000) as ws:
            c = CDP(ws)
            await c.call("Page.enable")
            await c.call("Runtime.enable")
            await c.ev("window.__errs140=[]; window.addEventListener('error', e=>window.__errs140.push(String(e.message))); window.addEventListener('unhandledrejection', e=>window.__errs140.push('rej:'+String(e.reason))); 1")
            await c.call("Emulation.setDeviceMetricsOverride", {"width": 1440, "height": 900, "deviceScaleFactor": 1, "mobile": False})
            await c.call("Page.navigate", {"url": BASE + "/"})
            await asyncio.sleep(5)
            op = await c.ev("(" + OPEN_FIRST_JS + ")()")
            print("  open redis:", json.dumps(op, ensure_ascii=False)[:600])
            check("redis conn expanded with db0 row", isinstance(op, dict) and op.get("opened") and "db0" in (op.get("redisDbs") or []), str(op.get("redisDbs")) if isinstance(op, dict) else "")

            r = await c.step("local-redis", "connection", "local-redis")
            print("  redis conn menu:", json.dumps(r, ensure_ascii=False)[:700])
            items = r.get("items", []) if isinstance(r, dict) else []
            joined = " | ".join(items)
            check("redis conn: title is redis", isinstance(r, dict) and "redis" in (r.get("title") or "").lower(), r.get("title") if isinstance(r, dict) else "")
            check("redis conn: has 打开键浏览器", "打开键浏览器" in joined)
            check("redis conn: has 打开 Redis 命令窗口", "打开 Redis 命令窗口" in joined)
            check("redis conn: has 备份 RDB", "备份 RDB" in joined)
            check("redis conn: has 导入 / 导出", "导入 / 导出" in joined)
            check("redis conn: no mysql items", all(x not in joined for x in ["新建数据库", "查看 ER 关系图", "导出 SQL 文件", "结构对比", "打开 SQL 命令窗口"]))

            # click item to ensure module opens with context
            r2 = await c.ev("(" + CLICK_ITEM_JS + ")('打开键浏览器')")
            print("  click 打开键浏览器:", json.dumps(r2, ensure_ascii=False)[:500])
            check("click 打开键浏览器 opened tab", isinstance(r2, dict) and r2.get("ok"))

            # db node menu
            r3 = await c.step("local-redis", "db", "db0")
            print("  redis db0 menu:", json.dumps(r3, ensure_ascii=False)[:700])
            it3 = r3.get("items", []) if isinstance(r3, dict) else []
            j3 = " | ".join(it3)
            check("redis db0: has 打开键浏览器", "打开键浏览器" in j3)
            check("redis db0: has FLUSHDB", "FLUSHDB" in j3)
            check("redis db0: no SQL db items", all(x not in j3 for x in ["新建表", "新建视图", "新建存储过程", "删除数据库", "新建查询"]))

            # regression: mysql conn + db
            r4 = await c.step("local-mysql", "connection", "local-mysql")
            j4 = " | ".join(r4.get("items", [])) if isinstance(r4, dict) else ""
            print("  mysql conn menu:", j4[:300])
            check("mysql conn: has 新建数据库", "新建数据库" in j4)
            check("mysql conn: has 导出 SQL 文件", "导出 SQL 文件" in j4)
            r5 = await c.step("local-mysql", "db", "devdb")
            j5 = " | ".join(r5.get("items", [])) if isinstance(r5, dict) else ""
            print("  mysql db menu:", j5[:300])
            check("mysql db: has 新建表", "新建表" in j5)
            check("mysql db: has 删除数据库", "删除数据库" in j5)

            errs = await c.ev(ERRORS_JS)
            print("  js errors:", errs)
            check("no js errors", not errs)
    finally:
        try: proc.terminate(); proc.wait(timeout=10)
        except Exception: proc.kill()
    print(f"\nPASS {len(PASS)} FAIL {len(FAIL)}")
    if FAIL:
        print("FAILED:", FAIL); sys.exit(1)

asyncio.run(run())
