#!/usr/bin/env python3
"""Issue #140 production check on 8730: login via local admin, right-click local-redis connection node."""
import asyncio, json, os, subprocess, sys, tempfile, time, urllib.request
import websockets

BASE = os.environ.get("BASE", "http://127.0.0.1:8730")
SCRATCH = "/home/zwy/.hermes/cache/scratch"
PORT = 9397
PASS, FAIL = [], []

def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""), flush=True)

LOGIN_JS = r"""async () => {
  const wait = ms => new Promise(r => setTimeout(r, ms));
  for (let i = 0; i < 60; i++) {
    const b = document.getElementById('loginLocal');
    if (b) { b.click(); await wait(2500); return { clicked: true, rows: document.querySelectorAll('#tree .tree-row').length }; }
    if (document.querySelector('#tree .tree-row')) return { clicked: false, rows: document.querySelectorAll('#tree .tree-row').length };
    await wait(200);
  }
  return { clicked: false, rows: 0, body: (document.body.innerText || '').slice(0, 120) };
}"""

MENU_JS = r"""async () => {
  const wait = ms => new Promise(r => setTimeout(r, ms));
  const rows = () => [...document.querySelectorAll('#tree .tree-row')];
  let row = null;
  for (let i = 0; i < 60; i++) { row = rows().find(x => x.dataset.type === 'connection' && x.dataset.name === 'local-redis'); if (row) break; await wait(200); }
  if (!row) return { err: 'no redis row', rows: rows().map(x => x.dataset.name).slice(0, 20) };
  const r = row.getBoundingClientRect();
  row.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: Math.round(r.left + 60), clientY: Math.round(r.top + 10) }));
  await wait(400);
  const m = document.getElementById('treeCtxMenu');
  if (!m) return { err: 'no menu' };
  return { title: (m.querySelector('.menu-title') || {}).textContent || '', items: [...m.querySelectorAll('button')].map(b => b.textContent.trim()) };
}"""

class CDP:
    def __init__(self, ws): self.ws = ws; self.i = 0
    async def call(self, method, params=None):
        self.i += 1; mid = self.i
        await self.ws.send(json.dumps({"id": mid, "method": method, "params": params or {}}))
        while True:
            msg = json.loads(await self.ws.recv())
            if msg.get("id") == mid: return msg
    async def ev(self, expr):
        r = await self.call("Runtime.evaluate", {"expression": expr, "awaitPromise": True, "returnByValue": True})
        res = r.get("result", {}).get("result", {})
        if "value" in res: return res["value"]
        return {"err": str(r.get("result"))[:600]}

async def run():
    profile = tempfile.mkdtemp(prefix="uvcat-chrome-140p-", dir=SCRATCH)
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
                if pg: ws_url = pg[0]["webSocketDebuggerUrl"]; break
            except Exception: pass
            time.sleep(0.25)
        async with websockets.connect(ws_url, max_size=20_000_000) as ws:
            c = CDP(ws)
            await c.call("Page.enable"); await c.call("Runtime.enable")
            await c.ev("window.__errs140p=[]; window.addEventListener('error', e=>window.__errs140p.push(String(e.message))); 1")
            await c.call("Emulation.setDeviceMetricsOverride", {"width": 1440, "height": 900, "deviceScaleFactor": 1, "mobile": False})
            await c.call("Page.navigate", {"url": BASE + "/"})
            await asyncio.sleep(5)
            lg = await c.ev("(" + LOGIN_JS + ")()")
            print("  login:", json.dumps(lg, ensure_ascii=False)[:400])
            r = await c.ev("(" + MENU_JS + ")()")
            print("  prod redis conn menu:", json.dumps(r, ensure_ascii=False)[:600])
            items = r.get("items", []) if isinstance(r, dict) else []
            j = " | ".join(items)
            check("prod: redis menu has 打开键浏览器", "打开键浏览器" in j)
            check("prod: redis menu has 打开 Redis 命令窗口", "打开 Redis 命令窗口" in j)
            check("prod: redis menu has 备份 RDB", "备份 RDB" in j)
            check("prod: redis menu no SQL items", all(x not in j for x in ["新建数据库", "查看 ER 关系图", "导出 SQL 文件", "打开 SQL 命令窗口"]))
            errs = await c.ev("window.__errs140p || []")
            check("prod: no js errors", not errs, str(errs)[:200])
            # asset hash served
            asset = await c.ev("(()=>{const s=[...document.scripts].map(x=>x.src).find(x=>x.includes('/static/assets/index-')); return s||''})()")
            print("  asset:", asset)
    finally:
        try: proc.terminate(); proc.wait(timeout=10)
        except Exception: proc.kill()
    print(f"\nPASS {len(PASS)} FAIL {len(FAIL)}")
    if FAIL: print("FAILED:", FAIL); sys.exit(1)

asyncio.run(run())
