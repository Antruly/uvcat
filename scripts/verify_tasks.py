#!/usr/bin/env python3
"""任务运行历史验收（/api/tasks/runs）

判据：
  1. 手动 run_now 成功后，历史里出现一条 status=ok、source=manual 的记录，
     带 task_id / task_name / kind / schema / output / duration_ms / ts。
  2. 失败运行（连接口令错）记 status=error 且 error 非空；任务本身仍保留。
  3. 定时触发（source=timer）也会记；上一次没跑完而跳过的不污染历史。
  4. 过滤：task_id / status / source 各自正确；非法取值回 400。
  5. 游标翻页：limit=1 时 next_before_id 能翻出下一页、不重不漏；
     has_more 与条数一致。
  6. 落盘 `<data-dir>/task_runs.jsonl`（0600），重启后历史仍在。
  7. `POST /api/tasks/runs/clear` 清空内存与文件。
  8. `--task-history-size 0` 时不记录（独立实例验证）。
  9. Redis 这类非 SQL 后端不适用 —— 任务历史与后端无关，不设该用例；
     改为验证「流式导入/查询历史不受影响」不做，避免重复覆盖。

只依赖标准库。服务需已启动（run-all-tests.sh 会先拉起）。
密码打印成 ***。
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
RUNS_FILE = DATA_DIR / "task_runs.jsonl"
OUT = "/tmp/uvcat-taskruns-test"
SCHEMA = "devdb"
PASSWORD = _vc("UVCAT_MYSQL_PASSWORD")
MASK = "***"

PASS, FAIL = [], []


def mask(text):
    return str(text).replace(PASSWORD, MASK)


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=60):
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


def health_ok():
    try:
        _, _, b = get("/api/health")
        return b.get("ok") is True
    except Exception:
        return False


def wait_for(pred, timeout, step=0.3):
    end = time.time() + timeout
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(step)
    return None


SERVICE_ENV_KEYS = ("LD_LIBRARY_PATH", "MARIADB_PLUGIN_DIR",
                    "ODBCSYSINI", "TNS_ADMIN")


def service_env():
    env = dict(os.environ)
    pids = subprocess.run(["pgrep", "-x", "uvcat"],
                          capture_output=True, text=True).stdout.split()
    for pid in pids[:1]:
        try:
            raw = open(f"/proc/{pid}/environ", "rb").read()
        except OSError:
            break
        for item in raw.split(b"\0"):
            key, sep, val = item.partition(b"=")
            if sep and key.decode(errors="replace") in SERVICE_ENV_KEYS:
                env[key.decode()] = val.decode(errors="replace")
        break
    lib_dirs = [str(ROOT / "third_party/mysql-client/lib"),
                "/home/zwy/.local/opt/pg-client/lib",
                "/home/zwy/.local/opt/sqlite-client/lib",
                "/home/zwy/.local/opt/odbc-client/lib",
                "/home/zwy/.local/opt/mongo-client/lib",
                "/home/zwy/.local/opt/oracle-client/lib"]
    parts = [p for p in env.get("LD_LIBRARY_PATH", "").split(":") if p]
    if not any("libuvcpp" in p for p in parts):
        parts.insert(0, "/home/zwy/.local/opt/libuvcpp/1.15.1/lib")
    for p in lib_dirs:
        if p not in parts:
            parts.append(p)
    env["LD_LIBRARY_PATH"] = ":".join(parts)
    env.setdefault("MARIADB_PLUGIN_DIR",
                   str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin"))
    env.setdefault("ODBCSYSINI", "/home/zwy/.local/opt/odbc-client/etc-onlydrv")
    env.setdefault("TNS_ADMIN", "/home/zwy/.local/opt/oracle-client/etc-net")
    return env


def restart(extra_args=None):
    if managed_active():
        return bool(start_managed_server(extra_args or [], wait=25)) and bool(
            wait_for(health_ok, 25))
    env = service_env()
    subprocess.run(["pkill", "-x", "uvcat"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if not wait_for(lambda: not health_ok(), 15):
        return False
    # 等旧进程彻底退出（它在停机流程里写 schedules.json / task_runs.jsonl），
    # 否则新进程会和它撞同一个数据目录。实测撞出过启动段错误。
    for _ in range(50):
        if not subprocess.run(["pgrep", "-x", "uvcat"],
                              capture_output=True).stdout.strip():
            break
        time.sleep(0.1)
    subprocess.run(["pkill", "-9", "-x", "uvcat"], check=False)
    time.sleep(0.2)
    args = ["./uvcat", "--data-dir", str(DATA_DIR)] + list(extra_args or [])
    with open("/tmp/uvcat-test.log", "a") as log:
        subprocess.Popen(args, cwd=str(BUILD), stdout=log,
                         stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                         start_new_session=True, env=env)
    return bool(wait_for(health_ok, 25))


def runs(query="?limit=200"):
    _, _, b = get("/api/tasks/runs" + query)
    return b


def make_task(name, password=PASSWORD, kind="schema", schema=SCHEMA):
    status, raw, body = post("/api/schedule/add", {
        "name": name, "kind": kind, "schema": schema,
        "out_dir": OUT, "interval_sec": 60,
        "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                       "user": "dev", "password": password,
                       "database": schema}})
    return body.get("id") if body.get("ok") else None


def remove_task(tid):
    if tid:
        post("/api/schedule/remove", {"id": tid})


def wait_idle(tid, timeout=180):
    """等任务的巡检首跑结束（新建任务 next_due=0，巡检会立刻跑一次）。

    新建任务在第一个 500ms 巡检拍点上就被触发（`source=timer`），这时立刻
    run_now 会撞上「任务正在运行中」。所以建完任务先等它出现一条 timer
    记录且不再处于 running，再手动触发。
    """
    def probe():
        tasks = get("/api/schedule/list")[2].get("tasks") or []
        t = next((x for x in tasks if x.get("id") == tid), None)
        if t is None:
            return True
        if t.get("last_status") == "running":
            return False
        return bool((runs("?task_id=%s&source=timer" % tid).get("runs") or []))
    return bool(wait_for(probe, timeout))


def wait_run(task_id, timeout=90, count=1, source=None, status=None):
    """等该任务累计出现 >= count 条（可按 source/status 收窄）历史，返回最新一条。

    注意：新建任务 `next_due=0`，巡检会立刻触发一次（source=timer）。所以
    断言 run_now 的语义时必须按 source 收窄，不能只看「出现了一条记录」。
    """
    def probe():
        q = "?task_id=%s&limit=200" % task_id
        if source:
            q += "&source=" + source
        if status:
            q += "&status=" + status
        got = runs(q).get("runs") or []
        return got if len(got) >= count else None
    got = wait_for(probe, timeout)
    return got[0] if got else None


print("=" * 66)
print("uvcat 任务运行历史验收")
print("=" * 66)

if not health_ok():
    print("  [FAIL] 服务未启动（" + API + "）")
    print(f"PASS 0  FAIL 1")
    sys.exit(1)

for tid in [t.get("id") for t in (get("/api/schedule/list")[2].get("tasks") or [])]:
    remove_task(tid)
post("/api/tasks/runs/clear", {})

# ---------- T1 手动运行成功 ----------
print("\n[T1] run_now 成功记录")
tid = make_task("tr-ok")
if not check("T1 建任务", tid is not None):
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    sys.exit(1)
# 等巡检首跑结束，否则 run_now 会撞「任务正在运行中」。
check("T1 等首轮定时跑完", wait_idle(tid))
status, raw, body = post("/api/schedule/run_now", {"id": tid})
check("T1 run_now 受理", status == 200 and body.get("ok") is True, raw[:160])
rec = wait_run(tid, 180, source="manual")
if check("T1 出现一条 manual 运行记录", rec is not None, str(rec)):
    check("T1 status=ok", rec.get("status") == "ok", rec.get("status"))
    check("T1 source=manual", rec.get("source") == "manual", rec.get("source"))
    check("T1 task_id 一致", rec.get("task_id") == tid, rec.get("task_id"))
    check("T1 task_name 一致", rec.get("task_name") == "tr-ok",
          rec.get("task_name"))
    check("T1 kind/schema 带出",
          rec.get("kind") == "schema" and rec.get("schema") == SCHEMA, str(rec))
    check("T1 output 非空", bool(rec.get("output")), rec.get("output"))
    check("T1 ts 是 ISO-8601",
          isinstance(rec.get("ts"), str) and rec["ts"].endswith("Z")
          and "T" in rec["ts"], rec.get("ts"))
    check("T1 duration_ms 是数字",
          isinstance(rec.get("duration_ms"), int), str(rec.get("duration_ms")))
    check("T1 记录里没有口令", PASSWORD not in json.dumps(rec))
    # 定时那一轮也应有记录，且 source=timer
check("T1 首轮定时触发也记了 source=timer",
      bool(runs("?task_id=%s&source=timer" % tid).get("runs")))

# ---------- T2 失败运行 ----------
print("\n[T2] 失败运行记录")
tid_bad = make_task("tr-bad", password="definitely-wrong-pass")
if check("T2 建任务（错口令）", tid_bad is not None):
    check("T2 等首轮定时跑完", wait_idle(tid_bad))
    _, raw, body = post("/api/schedule/run_now", {"id": tid_bad})
    rec = wait_run(tid_bad, 180, source="manual", status="error")
    if check("T2 出现 manual 失败记录", rec is not None, str(rec)):
        check("T2 status=error", rec.get("status") == "error", rec.get("status"))
        check("T2 error 非空", bool(rec.get("error")), rec.get("error"))
        check("T2 失败记录里没有口令", "definitely-wrong-pass" not in
              json.dumps(rec))

# ---------- T3 过滤 ----------
print("\n[T3] 过滤")
b = runs("?task_id=%s" % tid)
all_ok = (b.get("runs") or [])
check("T3 task_id 过滤只回该任务",
      all_ok and all(r.get("task_id") == tid for r in all_ok),
      str([r.get("task_id") for r in all_ok]))
b = runs("?status=error")
errs = b.get("runs") or []
check("T3 status=error 过滤",
      errs and all(r.get("status") == "error" for r in errs),
      str([r.get("status") for r in errs]))
b = runs("?source=manual")
mans = b.get("runs") or []
check("T3 source=manual 过滤",
      mans and all(r.get("source") == "manual" for r in mans),
      str([r.get("source") for r in mans]))
status, raw, _ = get("/api/tasks/runs?status=bogus")
check("T3 非法 status → 400", status == 400, raw[:120])
status, raw, _ = get("/api/tasks/runs?source=bogus")
check("T3 非法 source → 400", status == 400, raw[:120])

# ---------- T4 游标翻页 ----------
print("\n[T4] 游标翻页")
# 多跑几次，凑够 3 条以上
for _ in range(2):
    wait_idle(tid, 120)
    post("/api/schedule/run_now", {"id": tid})
wait_for(lambda: len((runs("?task_id=%s&limit=200" % tid).get("runs") or [])) >= 3,
         120)
first = runs("?task_id=%s&limit=1" % tid)
p1 = first.get("runs") or []
check("T4 第一页 1 条", len(p1) == 1, str(len(p1)))
check("T4 has_more=true", first.get("has_more") is True,
      str(first.get("has_more")))
cursor = first.get("next_before_id")
check("T4 next_before_id 有值", bool(cursor), str(cursor))
second = runs("?task_id=%s&limit=1&before_id=%s" % (tid, cursor))
p2 = second.get("runs") or []
check("T4 第二页 1 条", len(p2) == 1, str(len(p2)))
if p1 and p2:
    check("T4 两页不重", p1[0].get("id") != p2[0].get("id"),
          f"{p1[0].get('id')} vs {p2[0].get('id')}")
    check("T4 第二页 id 更小（更早）", p2[0].get("id") < p1[0].get("id"),
          f"{p2[0].get('id')} < {p1[0].get('id')}")
check("T4 全量按 id 倒序",
      [r.get("id") for r in (runs("?task_id=%s&limit=200" % tid).get("runs") or [])]
      == sorted([r.get("id") for r in (runs("?task_id=%s&limit=200" % tid).get("runs") or [])],
                reverse=True))

# ---------- T5 落盘 ----------
print("\n[T5] 落盘")
check("T5 task_runs.jsonl 存在", RUNS_FILE.exists(), str(RUNS_FILE))
mode = oct(RUNS_FILE.stat().st_mode & 0o777) if RUNS_FILE.exists() else "n/a"
check("T5 文件权限 600", mode == "0o600", mode)
if RUNS_FILE.exists():
    lines = [l for l in RUNS_FILE.read_text(encoding="utf-8").splitlines() if l]
    all_json = True
    for l in lines:
        try:
            json.loads(l)
        except Exception:
            all_json = False
            break
    check("T5 每行是合法 JSON", all_json and bool(lines), f"{len(lines)} 行")
    check("T5 文件里没有口令", PASSWORD not in RUNS_FILE.read_text(encoding="utf-8"))

before = runs("?limit=1000").get("total")
# 重启后巡检会立刻把仍然存在的任务再跑一次（next_due 从 0 重新算），会多出
# 记录。要断言「重启后条数不变」，先清掉任务，只留历史。
remove_task(tid)
remove_task(tid_bad)
check("T5 重启", restart())
after = runs("?limit=1000").get("total")
check("T5 重启后条数不变", before == after, f"{before} vs {after}")
check("T5 重启后仍能按 task_id 过滤", bool(runs("?task_id=%s" % tid).get("runs")))

# ---------- T6 清空 ----------
print("\n[T6] 清空")
status, raw, body = post("/api/tasks/runs/clear", {})
check("T6 clear 返回 ok", status == 200 and body.get("ok") is True, raw[:120])
check("T6 清空后 total=0", runs("?limit=10").get("total") == 0)
check("T6 文件已截断", (not RUNS_FILE.exists()) or
      RUNS_FILE.stat().st_size == 0,
      str(RUNS_FILE.stat().st_size if RUNS_FILE.exists() else "gone"))

# ---------- T7 capacity=0 不记录 ----------
print("\n[T7] --task-history-size 0 不记录")
check("T7 重启（capacity=0）", restart(["--task-history-size", "0"]))
tid0 = make_task("tr-off")
if check("T7 建任务", tid0 is not None):
    post("/api/schedule/run_now", {"id": tid0})
    wait_for(lambda: True, 0.1)
    time.sleep(4)  # 给工作线程跑完
    b = runs("?limit=10")
    check("T7 capacity 回 0", b.get("capacity") == 0, str(b.get("capacity")))
    check("T7 不产生记录", b.get("total") == 0, str(b.get("total")))
    remove_task(tid0)

# ---------- 清理 ----------
restart()
remove_task(tid)
remove_task(tid_bad)
post("/api/tasks/runs/clear", {})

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
