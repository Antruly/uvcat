#!/usr/bin/env python3
"""查询历史检索 / 翻页 / 回放验收（task-75）

覆盖：
  1. 造 30 条历史（成功/失败、不同库、不同耗时、带表名）→
     `q` / `min_ms` / `ok`（以及 database / table）过滤结果各自正确；
  2. `before_id` 游标翻页两页不重不漏（并验证 next_before_id / has_more）；
  3. replay 用当前连接真正重跑，结果与首次一致；连接被删/断开后回
     `code:"connection_gone"`，不会静默换成别的连接；
  4. 每条记录带 id / connection_kind / database / error_code / tables[]，
     sql 超过 2 KB 截断；
  5. 读 1 万行历史时只扫尾部、不把文件整体读进内存：用 ~300 MB 的
     jsonl 做探针，重启后历史可用且进程峰值 RSS < 200 MB。

脚本会重启本机 uvcat（pkill -x uvcat + build/uvcat），全程使用
`build/data` 作为数据目录；结束时恢复默认配置并清空历史。只依赖标准库。
"""
from verify_creds import cred as _vc
import json
import os
import shutil
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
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
PASSWORD = _vc("UVCAT_MYSQL_PASSWORD")
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=120):
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json"},
        method=method or ("POST" if data is not None else "GET"))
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


def server_env():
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


def health_ok(timeout=8):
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


def start_server(extra=None, wait=12):
    if managed_active():
        return bool(start_managed_server(extra or [], wait=wait)) and health_ok(wait)
    subprocess.run(["pkill", "-x", "uvcat"], check=False)
    time.sleep(0.8)
    cmd = [str(BUILD / "uvcat"), "--data-dir", str(DATA_DIR)] + (extra or [])
    subprocess.Popen(cmd, cwd=str(BUILD),
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     start_new_session=True, env=server_env())
    return health_ok(wait)


def connect(database="uvcat_test"):
    _, _, body = post("/api/connect", {
        "kind": "mysql", "host": "127.0.0.1", "port": 3306,
        "user": "dev", "password": PASSWORD, "database": database,
    })
    return body.get("connection_id") if body.get("ok") else None


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})


def hist(query=""):
    return get("/api/history" + query)


def clear():
    return post("/api/history/clear", {})


def server_pid():
    if managed_active():
        return managed_server_pid()
    for p in Path("/proc").glob("[0-9]*/status"):
        try:
            head = p.read_text(errors="replace")[:2000]
        except OSError:
            continue
        if "Name:\tuvcat" not in head:
            continue
        pid = int(p.parent.name)
        try:
            cmdline = (p.parent / "cmdline").read_bytes()
        except OSError:
            continue
        if b"--port" in cmdline and b"8730" not in cmdline:
            continue
        return pid
    return None


def rss_kb(pid):
    try:
        with open(f"/proc/{pid}/status", encoding="utf-8") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1])
    except OSError:
        pass
    return 0


def item_by_sql(items, sql):
    for it in items:
        if it.get("sql") == sql:
            return it
    return None


print("=" * 66)
print("查询历史检索 / 翻页 / 回放验收")
print("=" * 66)

if not start_server():
    print("无法启动 uvcat，放弃")
    print("PASS 0  FAIL 1")
    sys.exit(1)

clear()

cid = connect("uvcat_test")
if not cid:
    print("无法连接 MySQL（dev/***@127.0.0.1:3306/uvcat_test），放弃")
    print("PASS 0  FAIL 1")
    sys.exit(1)
check("H0 建立临时连接", bool(cid), str(cid))

# 第二个连接指向另一个库（uvcat_test 之外的真实库），用来验证 database 过滤。
cid2 = connect("devdb")
check("H0 建立第二个连接（devdb）", bool(cid2), str(cid2))

# ---------- H1 造 30 条历史 ----------
print("\n[H1] 造 30 条历史")
# 结构：每组 3 条——成功 SELECT、失败 SELECT、慢查询（SLEEP）。10 组。
# 不同库：偶数组在 uvcat_test，奇数组在 devdb。不同表名便于 table 过滤。
made = []          # (tag, sql, ok, db, cid)
for i in range(10):
    use = cid if i % 2 == 0 else cid2
    db = "uvcat_test" if i % 2 == 0 else "devdb"
    tag = f"tag{i:02d}"
    # 1) 成功，快
    sql_ok = (f"SELECT '{tag}' AS tag, {i} AS n "
             f"FROM information_schema.tables LIMIT 1")
    _, _, r = q(use, sql_ok)
    made.append((tag, sql_ok, True, db))
    # 2) 失败（表不存在），SQL 里带不同的表名
    sql_bad = f"SELECT * FROM {tag}_missing"
    _, _, r = q(use, sql_bad)
    made.append((tag, sql_bad, False, db))
    # 3) 慢查询：SLEEP 保证 elapsed_ms 明显高于其它组
    #    （SLEEP 在 devdb 上也合法；同一连接串行执行）
    sleep_ms = 20 + i * 10
    sql_slow = f"SELECT SLEEP({sleep_ms / 1000.0:.3f}) AS s, '{tag}' AS tag"
    _, _, r = q(use, sql_slow)
    made.append((tag, sql_slow, True, db))

_, raw, body = hist("?limit=500")
items = body.get("items") or []
check("H1 历史总数 30", body.get("total") == 30 and len(items) == 30,
      f"total={body.get('total')} count={len(items)}")
check("H1 倒序（最新在前）",
      items and items[0].get("sql") == made[-1][1], raw[:160])

# 每条都有新字段
missing_fields = []
for it in items:
    for f in ("id", "ts", "connection_kind", "database", "elapsed_ms",
              "ok", "error_code", "rows", "sql", "tables"):
        if f not in it:
            missing_fields.append((it.get("id"), f))
check("H1 每条都有 id/ts/connection_kind/database/elapsed_ms/ok/"
      "error_code/rows/sql/tables",
      not missing_fields, str(missing_fields[:5]))
check("H1 id 唯一且严格递减",
      len({it["id"] for it in items}) == len(items) and
      all(items[i]["id"] > items[i + 1]["id"] for i in range(len(items) - 1)),
      str([it["id"] for it in items[:4]]))
check("H1 connection_kind=mysql",
      all(it.get("connection_kind") == "mysql" for it in items),
      str({it.get("connection_kind") for it in items}))

# 成功/失败标记与 error_code
ok_items = [it for it in items if it["ok"]]
bad_items = [it for it in items if not it["ok"]]
check("H1 成功 20 条 / 失败 10 条",
      len(ok_items) == 20 and len(bad_items) == 10,
      f"ok={len(ok_items)} bad={len(bad_items)}")
check("H1 失败记录 error_code=failed 且 error 非空",
      all(it.get("error_code") == "failed" and it.get("error")
          for it in bad_items),
      str([(it.get("error_code"), bool(it.get("error")))
           for it in bad_items[:3]]))

# database 字段：成功查询与失败查询都应带上执行时的库
db_ok = all(it.get("database") in ("uvcat_test", "devdb") for it in items)
check("H1 database 记录了执行时的库", db_ok,
      str({it.get("database") for it in items}))
check("H1 两个库都有记录",
      {it.get("database") for it in items} == {"uvcat_test", "devdb"},
      str({it.get("database") for it in items}))

# tables 粗解析
sql_ok0 = made[0][1]
it_ok0 = item_by_sql(items, sql_ok0)
check("H1 tables 从 SQL 解析出表名",
      it_ok0 is not None and
      it_ok0.get("tables") == ["information_schema.tables"],
      str(it_ok0.get("tables") if it_ok0 else None))
it_bad0 = item_by_sql(items, made[1][1])
check("H1 失败记录的 tables 也解析",
      it_bad0 is not None and it_bad0.get("tables") == ["tag00_missing"],
      str(it_bad0.get("tables") if it_bad0 else None))

# ---------- H2 q 过滤 ----------
print("\n[H2] q（SQL 子串）过滤")
status, raw, body = hist("?q=" + urllib.parse.quote("tag03") + "&limit=500")
q_items = body.get("items") or []
expect = [m for m in made if "tag03" in m[1]]
check("H2 q=tag03 的条数正确", len(q_items) == len(expect),
      f"got={len(q_items)} want={len(expect)}")
check("H2 q 过滤的每条 SQL 都含子串",
      all("tag03" in it["sql"] for it in q_items),
      str([it["sql"] for it in q_items])[:200])
check("H2 q 过滤 total 与条数一致",
      body.get("total") == len(q_items), str(body.get("total")))
# 大小写不敏感
_, _, body_lc = hist("?q=" + urllib.parse.quote("TAG03") + "&limit=500")
check("H2 q 大小写不敏感",
      len(body_lc.get("items") or []) == len(expect),
      str(len(body_lc.get("items") or [])))
# 无命中
_, _, body_none = hist("?q=no_such_substring_zzz&limit=500")
check("H2 q 无命中返回空",
      body_none.get("total") == 0 and body_none.get("items") == [],
      str(body_none.get("total")))

# ---------- H3 min_ms 过滤 ----------
print("\n[H3] min_ms 过滤")
_, raw, full = hist("?limit=500")
all_items = full.get("items") or []
threshold = 40
_, raw, body = hist(f"?min_ms={threshold}&limit=500")
ms_items = body.get("items") or []
expected_ms = [it for it in all_items if it["elapsed_ms"] >= threshold]
check("H3 min_ms 过滤条数正确",
      len(ms_items) == len(expected_ms),
      f"got={len(ms_items)} want={len(expected_ms)}")
check("H3 min_ms 过滤结果都 >= 阈值",
      all(it["elapsed_ms"] >= threshold for it in ms_items),
      str([it["elapsed_ms"] for it in ms_items if
           it["elapsed_ms"] < threshold][:5]))
# 慢查询（SLEEP 20..110ms）都在里面
slow_sqls = {m[1] for m in made if "SLEEP" in m[1]}
check("H3 所有 SLEEP 查询都过了 min_ms=40",
      all(item_by_sql(ms_items, s) is not None
          for s in slow_sqls if any(m[1] == s and m[0] >= "tag02"
                                    for m in made)),
      str(sorted(slow_sqls))[:200])

# ---------- H4 ok 过滤 ----------
print("\n[H4] ok 过滤")
_, raw, body_true = hist("?ok=true&limit=500")
_, raw, body_false = hist("?ok=false&limit=500")
check("H4 ok=true 只返回成功项",
      all(it["ok"] is True for it in (body_true.get("items") or [])),
      str(len(body_true.get("items") or [])))
check("H4 ok=false 只返回失败项",
      all(it["ok"] is False for it in (body_false.get("items") or [])),
      str(len(body_false.get("items") or [])))
check("H4 ok=true + ok=false 之和 = 全部",
      (body_true.get("total") or 0) + (body_false.get("total") or 0) ==
      len(all_items),
      f"{body_true.get('total')}+{body_false.get('total')} vs {len(all_items)}")
# 旧接口 ok_only 仍然可用
_, _, body_only = hist("?ok_only=true&limit=500")
check("H4 旧参数 ok_only=true 等价于 ok=true",
      body_only.get("total") == body_true.get("total"),
      f"{body_only.get('total')} vs {body_true.get('total')}")

# ---------- H4b database / table 过滤 ----------
print("\n[H4b] database / table 过滤")
_, raw, body = hist("?database=devdb&limit=500")
db_items = body.get("items") or []
want_db = [it for it in all_items if it.get("database") == "devdb"]
check("H4b database=devdb 过滤正确",
      db_items and len(db_items) == len(want_db) and
      all(it.get("database") == "devdb" for it in db_items),
      f"got={len(db_items)} want={len(want_db)}")
_, raw, body = hist("?table=tag04_missing&limit=500")
tb_items = body.get("items") or []
check("H4b table 过滤命中唯一一条",
      len(tb_items) == 1 and tb_items[0]["sql"] == made[4 * 3 + 1][1],
      str([it["sql"] for it in tb_items])[:200])
_, raw, body = hist("?database=devdb&ok=false&limit=500")
check("H4b database + ok 组合过滤",
      all(it.get("database") == "devdb" and it["ok"] is False
          for it in (body.get("items") or [])) and
      body.get("total", 0) > 0,
      str(body.get("total")))

# ---------- H5 limit 上限 / 默认 ----------
print("\n[H5] limit 边界")
_, raw, body = hist("?limit=500")
check("H5 limit=500 正常", body.get("limit") == 500 and body.get("ok") is True,
      raw[:120])
_, raw, body = hist("?limit=9999")
check("H5 limit 超上限被夹到 500",
      body.get("limit") == 500 and body.get("truncated") is True,
      raw[:160])
status, raw, body = hist("?limit=-1")
check("H5 负 limit 返回 400", status == 400, raw[:160])
status, raw, body = hist("?min_ms=abc")
check("H5 非数字 min_ms 返回 400", status == 400, raw[:160])
status, raw, body = hist("?ok=maybe")
check("H5 非法 ok 返回 400", status == 400, raw[:160])
status, raw, body = hist("?before_id=0")
check("H5 before_id=0 返回 400", status == 400, raw[:160])

# ---------- H6 before_id 翻页 ----------
print("\n[H6] before_id 翻页")
# 先追加 12 条，让总数超过一页，保证两页都有内容。
for i in range(12):
    q(cid, f"SELECT 'page{i:02d}' AS p FROM (SELECT 1) AS page_t")
_, raw, base = hist("?limit=500")
base_total = base.get("total") or 0
check("H6 翻页前总数 > 10", base_total > 10, str(base_total))

status, raw, p1 = hist("?limit=5")
p1_items = p1.get("items") or []
check("H6 第一页 5 条", len(p1_items) == 5, str(len(p1_items)))
check("H6 第一页 has_more=true", p1.get("has_more") is True,
      str(p1.get("has_more")))
cursor = p1.get("next_before_id")
check("H6 next_before_id 等于本页最后一条的 id",
      cursor == p1_items[-1]["id"], f"{cursor} vs {p1_items[-1]['id']}")

status, raw, p2 = hist(f"?limit=5&before_id={cursor}")
p2_items = p2.get("items") or []
check("H6 第二页 5 条", len(p2_items) == 5, str(len(p2_items)))
check("H6 第二页 total 不含游标之后的记录",
      p2.get("total") == base_total - 5,
      f"{p2.get('total')} vs {base_total - 5}")

ids1 = [it["id"] for it in p1_items]
ids2 = [it["id"] for it in p2_items]
check("H6 两页无重复", len(set(ids1) & set(ids2)) == 0,
      f"{ids1} / {ids2}")
check("H6 两页拼接严格递减（不重不漏）",
      ids1 + ids2 == sorted(ids1 + ids2, reverse=True) and
      ids2[0] < ids1[-1], f"{ids1} / {ids2}")
check("H6 两页覆盖完整倒序前 10 条",
      ids1 + ids2 == [it["id"] for it in
                      (hist("?limit=10")[2].get("items") or [])],
      "")

# 再翻一页，确认第三页接得上且末尾 has_more=false（若有足够记录）
if base_total > 10:
    status, raw, p3 = hist(f"?limit=5&before_id={p2.get('next_before_id')}")
    ids3 = [it["id"] for it in (p3.get("items") or [])]
    check("H6 第三页与第二页不重",
          len(set(ids3) & set(ids2)) == 0, str(ids3))
    check("H6 第三页仍按 id 递减",
          all(ids3[i] > ids3[i + 1] for i in range(len(ids3) - 1)),
          str(ids3))

# ---------- H7 2 KB 截断 ----------
print("\n[H7] sql 截断 2 KB")
long_mark = "L" * 6000
long_sql = "SELECT '" + long_mark + "' AS big FROM (SELECT 1) AS big_t"
_, _, r = q(cid, long_sql)
check("H7 长 SQL 执行成功", r.get("ok") is True, str(r)[:120])
_, raw, body = hist("?limit=1")
it = (body.get("items") or [{}])[0]
check("H7 truncated=true", it.get("truncated") is True,
      str(it.get("truncated")))
check("H7 sql 不超过 2048 字节",
      len((it.get("sql") or "").encode()) <= 2048,
      f"{len((it.get('sql') or '').encode())} bytes")
check("H7 保留 SQL 前缀", long_sql.startswith(it.get("sql") or "?"),
      (it.get("sql") or "")[:40])

# ---------- H8 replay 成功 ----------
print("\n[H8] replay 用当前连接重跑")
q_sql = "SELECT 123 AS a, 'rpy' AS b FROM (SELECT 1) AS rpy_t"
_, _, first = q(cid, q_sql)
check("H8 首次查询成功", first.get("ok") is True, str(first)[:120])
_, _, body = hist("?q=" + urllib.parse.quote("rpy_t") + "&limit=1")
target = (body.get("items") or [{}])[0]
check("H8 找到历史记录", bool(target.get("id")), str(target)[:120])
_, _, before = hist("?limit=0")
status, raw, body = post("/api/history/replay", {"id": target.get("id")})
check("H8 replay 返回 ok", status == 200 and body.get("ok") is True,
      raw[:200])
check("H8 replay 真正执行（executed:true）",
      body.get("executed") is True, str(body.get("executed")))
check("H8 replay 回放的是同一条", body.get("replay_of") == target.get("id"),
      str(body.get("replay_of")))
check("H8 replay 结果与首次一致（columns）",
      body.get("columns") == first.get("columns"),
      f"{body.get('columns')} vs {first.get('columns')}")
check("H8 replay 结果与首次一致（rows）",
      body.get("rows") == first.get("rows"),
      f"{body.get('rows')} vs {first.get('rows')}")
check("H8 replay 用同一个连接",
      body.get("connection_id") == cid, str(body.get("connection_id")))
# 回放本身记一条历史（source=replay），不污染被回放的原记录
_, _, after = hist("?limit=1")
latest = (after.get("items") or [{}])[0]
check("H8 回放新增一条 source=replay 的历史",
      latest.get("source") == "replay" and "rpy_t" in (latest.get("sql") or ""),
      str(latest.get("source")))

# ---------- H9 replay 连接已消失 ----------
print("\n[H9] 连接删除后 replay")
# 用第二个连接发一条，然后 disconnect 它，再用它的历史 replay
gone_sql = "SELECT 'gone' AS g FROM (SELECT 1) AS gone_t"
_, _, r = q(cid2, gone_sql)
check("H9 第二个连接查询成功", r.get("ok") is True, str(r)[:120])
_, _, body = hist("?q=" + urllib.parse.quote("gone_t") + "&limit=1")
gone = (body.get("items") or [{}])[0]
check("H9 找到第二个连接的历史", bool(gone.get("id")), str(gone)[:120])
check("H9 历史记的是第二个连接",
      gone.get("connection_id") == cid2, str(gone.get("connection_id")))
status, raw, body = post("/api/disconnect", {"connection_id": cid2})
check("H9 断开第二个连接", status == 200, raw[:120])
status, raw, body = post("/api/history/replay", {"id": gone.get("id")})
check("H9 连接消失后 replay 返回 connection_gone",
      body.get("ok") is False and body.get("code") == "connection_gone",
      raw[:200])
check("H9 connection_gone 不换成其它连接",
      "connection_id" not in body or body.get("connection_id") != cid,
      raw[:200])
# 不存在的 id
status, raw, body = post("/api/history/replay", {"id": 10 ** 12})
check("H9 不存在的 id 返回 404 + not_found",
      status == 404 and body.get("code") == "not_found", raw[:160])
status, raw, body = post("/api/history/replay", {})
check("H9 缺 id 返回 400", status == 400, raw[:160])
# 旧接口 index 仍可用：挑一条属于存活连接（cid）的记录。
status, raw, full = hist("?limit=500")
live_idx = next((it["index"] for it in (full.get("items") or [])
                 if it.get("connection_id") == cid), None)
check("H9 找到存活连接的历史下标", live_idx is not None, str(live_idx))
status, raw, body = post("/api/history/replay", {"index": live_idx})
check("H9 旧 index 接口仍可用", body.get("executed") is True, raw[:200])

# ---------- H10 1 万行 / 300 MB 探针 ----------
print("\n[H10] 大文件只扫尾部（300 MB 探针）")
# 造 1 万行历史：每行一条合法 JSON（SQL 1 KB 左右 → 约 10 MB），
# 前面再补一个 ~290 MB 的超大单行，让整个文件远大于进程应占用的量。
# 读历史必须只扫尾部，不能把文件整体读进内存。
if HISTORY_FILE.exists():
    HISTORY_FILE.write_text("")
LINE_SQL = "SELECT '" + ("x" * 1000) + "' AS s FROM (SELECT 1) AS bulk_t"
lines = []
for i in range(10000):
    lines.append(json.dumps({
        "id": i + 1, "ts": "2026-01-01T00:00:00.000Z",
        "connection_id": "c_bulk", "connection_kind": "mysql",
        "database": "bulkdb", "sql": LINE_SQL, "elapsed_ms": i % 50,
        "ok": i % 7 != 0, "error_code": "" if i % 7 else "failed",
        "error": "" if i % 7 else "boom", "rows": 1, "source": "query",
        "truncated": False, "tables": ["bulk_t"],
    }, ensure_ascii=False))
big_pad = "Z" * (290 * 1024 * 1024)
with open(HISTORY_FILE, "w", encoding="utf-8") as f:
    # 一条超大行（不会保留，但会把文件撑到 > 300 MB）
    f.write(json.dumps({"id": 0, "sql": big_pad, "ok": True,
                        "ts": "2026-01-01T00:00:00.000Z",
                        "connection_id": "c_bulk", "source": "query"}) + "\n")
    for ln in lines:
        f.write(ln + "\n")
del big_pad
del lines
probe_size = HISTORY_FILE.stat().st_size
check("H10 探针文件 > 300 MB", probe_size > 300 * 1024 * 1024,
      f"{probe_size / 1024 / 1024:.1f} MiB")

# 重启服务（capacity 默认 200）：记录进程峰值 RSS。
peak = [0]
stop = [False]


def monitor():
    while not stop[0]:
        pid = server_pid()
        if pid:
            peak[0] = max(peak[0], rss_kb(pid))
        time.sleep(0.01)


mon = threading.Thread(target=monitor, daemon=True)
mon.start()
# capacity 20000 > 1 万行：加载必须读完全部 1 万行，但因为只从尾部倒读，
# 永远不会碰到文件最前面那条 ~290 MB 的超大行。
started = start_server(["--history-size", "20000"])
_, _, body = hist("?limit=100")
stop[0] = True
mon.join(timeout=5)
peak_mb = peak[0] / 1024.0
check("H10 带 300 MB 历史启动成功", started)
check("H10 capacity=20000 时读回全部 1 万行",
      body.get("ok") is True and body.get("count") == 100 and
      body.get("total") == 10000 and body.get("capacity") == 20000,
      f"total={body.get('total')} count={body.get('count')} "
      f"capacity={body.get('capacity')}")

# 过滤只查内存窗口：q 过滤命中全部 1 万行
_, raw, body = hist("?q=" + urllib.parse.quote("bulk_t") + "&limit=500")
check("H10 大文件下 q 过滤可用",
      body.get("ok") is True and (body.get("count") or 0) > 0,
      f"count={body.get('count')}")
check("H10 读 1 万行历史时峰值 RSS < 200 MB",
      peak_mb < 200.0,
      f"峰值 RSS {peak_mb:.1f} MiB（文件 {probe_size / 1024 / 1024:.0f} MiB，"
      f"1 万行）")

# ---------- H11 恢复 ----------
print("\n[H11] 恢复正常配置")
check("H11 恢复默认启动", start_server())
clear()
_, _, body = hist()
check("H11 历史已清空", body.get("total") == 0, str(body.get("total")))
# 清掉探针留下的数据目录内文件，避免影响其它套件
try:
    HISTORY_FILE.write_text("")
except OSError:
    pass

print()
total = len(PASS) + len(FAIL)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  (共 {total} 项)")
if FAIL:
    print("失败项：")
    for name in FAIL:
        print("  - " + name)
sys.exit(1 if FAIL else 0)
