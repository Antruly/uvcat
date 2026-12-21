#!/usr/bin/env python3
"""查询历史验收（/api/history 列表 / 清空 / 回放 + 落盘 + 重启恢复）

覆盖：
  1. 连跑 5 条不同 SQL → GET /api/history 倒序 5 条，elapsed_ms 与 ok 正确
  2. 一条错 SQL → ok:false 且 error 有内容
  3. 重启服务 → 历史还在，条数与重启前一致
  4. clear 后为 0 条，且文件被清空
  5. 长 SQL（>4KB）被截断且 truncated:true
  6. 只记录用户查询：/api/query/page 与 SQL 导入记（source 不同），
     元数据查询（/api/meta/*）不记
  7. 分页（limit/offset）与 ok_only 过滤
  8. replay 只返回 connection_id/sql，不执行、不新增历史
  9. --history-size 生效（环形缓冲只留最后 N 条）
 10. 文件 0600、每行一条合法 JSON

脚本会重启本机 uvcat（pkill -x uvcat + build/uvcat），
结束前恢复默认配置。只依赖标准库。
"""
from verify_creds import cred as _vc
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")

try:
    from lib.uvcat_test_env import (managed_active, managed_data_dir,
                                    managed_direct_port, managed_server_pid,
                                    start_managed_server)
except Exception:  # 独立运行且 scripts/lib 不可见时保持旧行为
    def managed_active(): return False
    def managed_data_dir(default=None): return default
    def managed_direct_port(): return 0
    def managed_server_pid(): return None
    def start_managed_server(*a, **k): return None

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
DATA_DIR = managed_data_dir(BUILD / "data")
HISTORY_FILE = DATA_DIR / "history.jsonl"
CONN_NAME = "verify-history"
PASSWORD = _vc("UVCAT_MYSQL_PASSWORD")
LONG_MARK = "H" * 6000
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=60):
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json"},
        method=method or ("POST" if data else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode()
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        status = e.code
    except Exception as e:
        return 0, str(e), {"ok": False, "error": str(e)}
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:300]}
    return status, raw, body


def post(path, payload):
    return _request(path, payload, "POST")


def get(path):
    return _request(path, None, "GET")


def connect():
    _, raw, body = post("/api/connect", {
        "kind": "mysql", "host": "127.0.0.1", "port": 3306,
        "user": "dev", "password": PASSWORD, "database": "uvcat_test",
    })
    return body.get("connection_id") if body.get("ok") else None


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})


def hist(query=""):
    return get("/api/history" + query)


def _server_env():
    env = os.environ.copy()
    libs = [
        "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
        str(ROOT / "third_party/mysql-client/lib"),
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
    env.setdefault("MARIADB_PLUGIN_DIR",
                   str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin"))
    return env


def health_ok(timeout=6):
    end = time.time() + timeout
    while time.time() < end:
        try:
            _, _, b = get("/api/health")
            if b.get("ok") is True:
                return True
        except Exception:
            pass
        time.sleep(0.2)
    return False


def start_server(extra=None, wait=10):
    if managed_active():
        return bool(start_managed_server(extra or [], wait=wait)) and health_ok(wait)
    # 显式 --data-dir build/data：默认目录是 ~/.local/share/uvcat，
    # 验收用例只断言工作目录下的文件，也不该往用户主目录写测试数据。
    subprocess.run(["pkill", "-x", "uvcat"], check=False)
    time.sleep(0.8)
    cmd = [str(BUILD / "uvcat"), "--data-dir", str(DATA_DIR)] + (extra or [])
    subprocess.Popen(cmd, cwd=str(BUILD),
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     start_new_session=True, env=_server_env())
    return health_ok(wait)


def clear():
    return post("/api/history/clear", {})


def read_lines():
    if not HISTORY_FILE.exists():
        return []
    out = []
    for line in HISTORY_FILE.read_text().splitlines():
        if not line.strip():
            continue
        try:
            out.append(json.loads(line))
        except Exception:
            out.append(None)
    return out


print("=" * 66)
print("查询历史验收")
print("=" * 66)

# 用最新二进制重启，确保读的是本次构建；历史先清空。
if not start_server():
    print("无法启动 uvcat，放弃")
    print("PASS 0  FAIL 1")
    sys.exit(1)

status, raw, body = clear()
check("H0 初始清空返回 ok", status == 200 and body.get("ok") is True, raw[:160])
_, raw, body = hist()
check("H0 初始为空", body.get("total") == 0 and body.get("items") == [],
      raw[:160])

cid = connect()
if not cid:
    print("无法连接 MySQL（dev/***@127.0.0.1:3306/uvcat_test），放弃")
    print("PASS 0  FAIL 1")
    sys.exit(1)
check("H0 建立临时连接", bool(cid), str(cid))

# ---------- H1 五条查询 ----------
print("\n[H1] 连跑 5 条不同 SQL")
sqls = [
    ("SELECT 1 AS a", [["1"]]),
    ("SELECT 2 AS b", [["2"]]),
    ("SELECT 3 + 4 AS c", [["7"]]),
    ("SELECT 'five' AS d", [["five"]]),
    ("SELECT 6 * 7 AS e", [["42"]]),
]
sent = []
for sql, want in sqls:
    _, _, r = q(cid, sql)
    sent.append((sql, r.get("elapsed_ms"), r.get("ok")))
    check(f"H1 查询成功: {sql}", r.get("ok") is True and r.get("rows") == want,
          str(r)[:160])

_, raw, body = hist("?limit=50")
items = body.get("items") or []
check("H1 列表 ok 且总数 5", body.get("ok") is True and body.get("total") == 5,
      raw[:200])
check("H1 返回 5 条", len(items) == 5, str(len(items)))
order_ok = True
for i, (sql, elapsed, ok) in enumerate(sent):
    it = items[4 - i]  # 倒序：items[0] 是最新一条
    if not it:
        order_ok = False
        break
    if it.get("sql") != sql:
        order_ok = False
        print(f"    位置 {4 - i} 期望 {sql!r} 得到 {it.get('sql')!r}")
    check(f"H1 elapsed_ms 与 /api/query 一致: {sql}",
          it.get("elapsed_ms") == elapsed,
          f"history={it.get('elapsed_ms')} query={elapsed}")
    check(f"H1 ok 为 true: {sql}", it.get("ok") is True, str(it.get("ok")))
    check(f"H1 ts 非空: {sql}", bool(it.get("ts")), str(it.get("ts")))
    check(f"H1 source=query: {sql}", it.get("source") == "query",
          str(it.get("source")))
    check(f"H1 truncated=false: {sql}", it.get("truncated") is False,
          str(it.get("truncated")))
check("H1 倒序正确", order_ok)
check("H1 connection_id 正确", all(i.get("connection_id") == cid for i in items),
      str([i.get("connection_id") for i in items]))
check("H1 临时连接没有 connection_name",
      all("connection_name" not in i for i in items))

# ---------- H2 错 SQL ----------
print("\n[H2] 错 SQL 的 ok/error")
_, _, r = q(cid, "SELECT * FROM no_such_table_xyz")
check("H2 错 SQL 返回 ok:false", r.get("ok") is False, str(r)[:200])
_, raw, body = hist("?limit=1")
it = (body.get("items") or [{}])[0]
check("H2 历史记录 ok:false", it.get("ok") is False, str(it)[:200])
check("H2 历史记录 error 非空", bool(it.get("error")), str(it.get("error")))
check("H2 error 内容说明表不存在",
      "no_such_table_xyz" in (it.get("error") or ""),
      str(it.get("error"))[:200])

# ---------- H3 长 SQL ----------
print("\n[H3] 长 SQL 截断")
long_sql = "SELECT '" + LONG_MARK + "' AS big"
_, _, r = q(cid, long_sql)
check("H3 长 SQL 执行成功", r.get("ok") is True, str(r)[:120])
_, raw, body = hist("?limit=1")
it = (body.get("items") or [{}])[0]
check("H3 truncated=true", it.get("truncated") is True, str(it.get("truncated")))
check("H3 sql 长度不超过 4096", len((it.get("sql") or "").encode()) <= 4096,
      f"{len((it.get('sql') or '').encode())} bytes")
check("H3 保留的是 SQL 前缀", long_sql.startswith(it.get("sql") or "?"),
      (it.get("sql") or "")[:40])
check("H3 截断后仍是合法 UTF-8",
      isinstance(it.get("sql"), str) and it.get("sql").encode().decode("utf-8"),
      "")

# ---------- H4 page / import / meta ----------
print("\n[H4] 只记录用户查询")
_, _, page_before = hist("?limit=0")
base = page_before.get("total")
_, _, r = post("/api/query/page", {"connection_id": cid, "sql":
                                  "SELECT 1 AS p ORDER BY 1",
                                  "limit": 10, "offset": 0, "count": True})
check("H4 /api/query/page 成功", r.get("ok") is True, str(r)[:200])
_, raw, body = hist("?limit=1")
it = (body.get("items") or [{}])[0]
check("H4 page 记录 source=page", it.get("source") == "page", str(it.get("source")))
check("H4 page 记录原始 SQL", it.get("sql") == "SELECT 1 AS p ORDER BY 1",
      str(it.get("sql")))
check("H4 page 的 elapsed_ms 与响应一致",
      it.get("elapsed_ms") == r.get("elapsed_ms"),
      f"history={it.get('elapsed_ms')} resp={r.get('elapsed_ms')}")
check("H4 总数 +1", body.get("total") == base + 1,
      f"{body.get('total')} vs {base + 1}")

_, _, page_before = hist("?limit=0")
base = page_before.get("total")
status, raw, r = post("/api/import/sql", {
    "connection_id": cid,
    "sql": "SELECT 11 AS a; SELECT 22 AS b;",
})
check("H4 SQL 导入成功", r.get("ok") is True, raw[:200])
_, raw, body = hist("?limit=3")
items = body.get("items") or []
check("H4 导入记录条数 +2", body.get("total") == base + 2,
      f"{body.get('total')} vs {base + 2}")
check("H4 导入记录 source=import",
      len(items) >= 2 and all(i.get("source") == "import" for i in items[:2]),
      str([i.get("source") for i in items[:2]]))
check("H4 导入 record 语句正确（倒序）",
      [i.get("sql") for i in items[:2]] ==
      ["SELECT 22 AS b", "SELECT 11 AS a"],
      str([i.get("sql") for i in items[:2]]))

# dry_run 不执行、不记录
_, _, page_before = hist("?limit=0")
base = page_before.get("total")
post("/api/import/sql", {"connection_id": cid,
                         "sql": "SELECT 33 AS c;", "dry_run": True})
_, _, body = hist("?limit=0")
check("H4 导入 dry_run 不记录", body.get("total") == base,
      f"{body.get('total')} vs {base}")

# 元数据查询不记录
_, _, page_before = hist("?limit=0")
base = page_before.get("total")
_, raw, meta = get(f"/api/meta/schemas?connection_id={cid}")
check("H4 /api/meta/schemas 成功", meta.get("ok") is True, raw[:160])
_, _, body = hist("?limit=0")
check("H4 元数据查询不记录", body.get("total") == base,
      f"{body.get('total')} vs {base}")

# ---------- H5 分页与过滤 ----------
print("\n[H5] limit / offset / ok_only")
_, raw, full = hist("?limit=1000")
all_items = full.get("items") or []
n = len(all_items)
_, raw, p1 = hist("?limit=3&offset=1")
check("H5 offset=1&limit=3 返回 3 条",
      len(p1.get("items") or []) == 3, str(len(p1.get("items") or [])))
check("H5 分页内容与全量切片一致",
      [i.get("sql") for i in (p1.get("items") or [])] ==
      [i.get("sql") for i in all_items[1:4]],
      str([i.get("sql") for i in (p1.get("items") or [])]))
check("H5 index 字段与全局倒序下标一致",
      [i.get("index") for i in (p1.get("items") or [])] == [1, 2, 3],
      str([i.get("index") for i in (p1.get("items") or [])]))
_, _, only_ok = hist("?ok_only=true&limit=1000")
check("H5 ok_only=true 只返回成功项",
      all(i.get("ok") is True for i in (only_ok.get("items") or [])),
      str(len(only_ok.get("items") or [])))
check("H5 ok_only 的 total 等于成功条数",
      only_ok.get("total") ==
      sum(1 for i in all_items if i.get("ok") is True),
      f"{only_ok.get('total')}")
# ok_only 过滤不能改写 index：否则列表里的 index 拿去 replay 会指向别的记录。
where = {i.get("index"): i.get("sql") for i in all_items}
only_items = only_ok.get("items") or []
check("H5 ok_only 下 index 仍是全局倒序下标",
      len(only_items) > 0 and
      all(where.get(i.get("index")) == i.get("sql") for i in only_items),
      str([(i.get("index"), i.get("sql")) for i in only_items[:3]]))
status, raw, body = hist("?limit=-1")
check("H5 负 limit 返回 400", status == 400 and body.get("ok") is False,
      raw[:160])
status, raw, body = hist("?offset=abc")
check("H5 非数字 offset 返回 400", status == 400 and body.get("ok") is False,
      raw[:160])

# ---------- H6 replay ----------
print("\n[H6] 回放")
_, _, before = hist("?limit=0")
base = before.get("total")
_, _, latest = hist("?limit=1")
target = (latest.get("items") or [{}])[0]
status, raw, body = post("/api/history/replay", {"index": 0})
check("H6 replay 返回 ok", status == 200 and body.get("ok") is True, raw[:200])
check("H6 replay 返回 connection_id",
      body.get("connection_id") == target.get("connection_id"),
      str(body.get("connection_id")))
check("H6 replay 返回 sql", body.get("sql") == target.get("sql"),
      str(body.get("sql"))[:120])
# task-75 起 replay 用当前连接真正重跑，并记一条 source=replay 的历史。
check("H6 replay 真正执行（executed:true）", body.get("executed") is True,
      str(body.get("executed")))
check("H6 replay 带结果集",
      "columns" in body and "rows" in body, raw[:200])
_, _, after = hist("?limit=1")
first_after = (after.get("items") or [{}])[0]
check("H6 replay 新增一条 source=replay 的历史",
      first_after.get("source") == "replay" and after.get("total") == base + 1,
      f"{after.get('total')} vs {base + 1}, source={first_after.get('source')}")
status, raw, body = post("/api/history/replay", {"index": 10 ** 6})
check("H6 replay 越界返回 404", status == 404 and body.get("ok") is False,
      raw[:160])
status, raw, body = post("/api/history/replay", {"index": -1})
check("H6 replay 负数返回 400", status == 400 and body.get("ok") is False,
      raw[:160])
status, raw, body = post("/api/history/replay", {})
check("H6 replay 缺 index/id 返回 400",
      status == 400 and body.get("ok") is False, raw[:160])

# ---------- H7 连接名 ----------
print("\n[H7] 保存连接的历史带 connection_name")
post("/api/connections/delete", {"name": CONN_NAME})
_, raw, body = post("/api/connections", {
    "name": CONN_NAME, "kind": "mysql", "host": "127.0.0.1", "port": 3306,
    "user": "dev", "password": PASSWORD, "database": "uvcat_test",
    "save_password": True,
})
check("H7 保存连接", body.get("ok") is True, raw[:160])
_, raw, body = post("/api/connections/open", {"name": CONN_NAME})
named = body.get("connection_id")
check("H7 打开保存连接", body.get("ok") is True and named, raw[:160])
_, _, r = q(named, "SELECT 'named' AS who")
check("H7 保存连接查询成功", r.get("ok") is True, str(r)[:120])
_, raw, body = hist("?limit=1")
it = (body.get("items") or [{}])[0]
check("H7 connection_name 正确", it.get("connection_name") == CONN_NAME,
      str(it.get("connection_name")))
post("/api/disconnect", {"connection_id": named})
post("/api/connections/delete", {"name": CONN_NAME})

# ---------- H8 文件 ----------
print("\n[H8] 落盘文件")
check("H8 history.jsonl 存在", HISTORY_FILE.exists(), str(HISTORY_FILE))
mode = oct(HISTORY_FILE.stat().st_mode & 0o777) if HISTORY_FILE.exists() else "n/a"
check("H8 文件权限 600", mode == "0o600", mode)
lines = read_lines()
_, _, now = hist("?limit=1000")
now_items = now.get("items") or []
check("H8 每行都是合法 JSON",
      lines and all(x is not None for x in lines), f"{len(lines)} 行")
check("H8 文件行数不少于内存条数", len(lines) >= len(now_items),
      f"file={len(lines)} memory={len(now_items)}")
check("H8 最后一条是文件里最新的一条",
      lines and now_items and lines[-1].get("sql") == now_items[0].get("sql"),
      str(lines[-1].get("sql"))[:80] if lines else "空")

# ---------- H9 重启恢复 ----------
print("\n[H9] 重启后历史还在")
_, _, before_restart = hist("?limit=1000")
before_items = before_restart.get("items") or []
before_count = before_restart.get("total")
check("H9 重启前有历史", before_count > 0, str(before_count))
check("H9 服务重启成功", start_server())
_, raw, after_restart = hist("?limit=1000")
after_items = after_restart.get("items") or []
check("H9 重启后条数一致", after_restart.get("total") == before_count,
      f"{after_restart.get('total')} vs {before_count}")
check("H9 重启后内容一致",
      [i.get("sql") for i in after_items] ==
      [i.get("sql") for i in before_items],
      f"{len(after_items)} vs {len(before_items)}")
check("H9 重启后文件权限仍为 600",
      oct(HISTORY_FILE.stat().st_mode & 0o777) == "0o600",
      oct(HISTORY_FILE.stat().st_mode & 0o777))
# task-75 起 replay 用**当前**连接真正重跑，连接不存在时回 connection_gone。
# 重启后旧会话都没了，先新建连接并跑一条，再回放它（不能用重启前的下标）。
cid_restart = connect()
check("H9 重启后重新建立连接", bool(cid_restart), str(cid_restart))
if cid_restart:
    _, _, r = q(cid_restart, "SELECT 'after-restart' AS marker")
    check("H9 重启后查询成功", r.get("ok") is True, str(r)[:120])
    status, raw, body = post("/api/history/replay", {"index": 0})
    check("H9 重启后 replay 仍可用",
          status == 200 and body.get("ok") is True and
          body.get("executed") is True, raw[:200])

# ---------- H10 clear ----------
print("\n[H10] 清空")
status, raw, body = clear()
check("H10 clear 返回 ok", status == 200 and body.get("ok") is True, raw[:160])
_, raw, body = hist()
check("H10 清空后 0 条", body.get("total") == 0 and body.get("items") == [],
      raw[:160])
check("H10 文件被清空",
      HISTORY_FILE.exists() and HISTORY_FILE.stat().st_size == 0,
      str(HISTORY_FILE.stat().st_size) if HISTORY_FILE.exists() else "不存在")
_, raw, body = post("/api/history/replay", {"index": 0})
check("H10 清空后 replay 越界 404",
      body.get("ok") is False and "超出范围" in (body.get("error") or ""),
      raw[:160])

# ---------- H11 --history-size ----------
print("\n[H11] --history-size 环形缓冲")
check("H11 以 --history-size 3 重启", start_server(["--history-size", "3"]))
_, raw, body = clear()
cid2 = connect()
check("H11 重新建立连接", bool(cid2))
if cid2:
    for i in range(5):
        _, _, r = q(cid2, f"SELECT {i + 1} AS n")
        check(f"H11 查询 {i + 1}", r.get("ok") is True, str(r)[:100])
    _, raw, body = hist("?limit=1000")
    items = body.get("items") or []
    check("H11 只保留 3 条", body.get("total") == 3 and len(items) == 3,
          raw[:200])
    check("H11 保留的是最后 3 条",
          [i.get("sql") for i in items] ==
          ["SELECT 5 AS n", "SELECT 4 AS n", "SELECT 3 AS n"],
          str([i.get("sql") for i in items]))
    check("H11 capacity 字段为 3", body.get("capacity") == 3,
          str(body.get("capacity")))

# ---------- H11b --history-size 0 关闭记录 ----------
print("\n[H11b] --history-size 0 关闭记录")
check("H11b 以 --history-size 0 重启", start_server(["--history-size", "0"]))
size_before = HISTORY_FILE.stat().st_size if HISTORY_FILE.exists() else 0
cid3 = connect()
check("H11b 重新建立连接", bool(cid3))
if cid3:
    _, _, r = q(cid3, "SELECT 7 AS n")
    check("H11b 查询仍可执行", r.get("ok") is True, str(r)[:100])
    _, raw, body = hist("?limit=1000")
    check("H11b 不记录历史（capacity=0, total=0）",
          body.get("capacity") == 0 and body.get("total") == 0, raw[:200])
    size_after = HISTORY_FILE.stat().st_size if HISTORY_FILE.exists() else 0
    check("H11b 文件未被追加", size_after == size_before,
          f"{size_before} -> {size_after}")

# 恢复默认配置并清空，避免影响其它套件
print("\n[H12] 恢复正常配置")
check("H12 恢复默认启动", start_server())
clear()
_, _, body = hist()
check("H12 历史已清空", body.get("total") == 0)

print()
total = len(PASS) + len(FAIL)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  (共 {total} 项)")
if FAIL:
    print("失败项：")
    for name in FAIL:
        print("  - " + name)
sys.exit(1 if FAIL else 0)
