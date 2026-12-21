#!/usr/bin/env python3
"""定时备份调度验收（GET /api/schedule/* + 持久化 + 重启恢复）

只依赖标准库。服务需已启动（run-all-tests.sh 会先拉起）。
密码一律打印成 ***。
"""
from verify_creds import cred as _vc
import json
import os
import re
import shutil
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
OUT = "/tmp/uvcat-sched-test"
OUT_PERSIST = "/tmp/uvcat-sched-test-persist"
DATA_DIR = str(managed_data_dir(os.environ.get("UVCAT_SCHED_DATA_DIR", str(ROOT / "build" / "data"))))
API_PORT = 80
try:
    from urllib.parse import urlparse
    API_PORT = managed_direct_port() or (urlparse(API).port or 80)
except Exception:
    pass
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


def _request(path, payload=None, method=None, timeout=30):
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
    except Exception as e:  # 连接失败等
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


def list_tasks():
    _, _, b = get("/api/schedule/list")
    return b.get("tasks", []) if b.get("ok") else []


def find_task(tid):
    return next((t for t in list_tasks() if t.get("id") == tid), None)


def files_state(directory):
    """递归列出目录下所有文件：相对路径 -> (mtime_ns, size)。"""
    out = {}
    if not os.path.isdir(directory):
        return out
    for root, _dirs, names in os.walk(directory):
        for name in names:
            p = os.path.join(root, name)
            try:
                st = os.stat(p)
            except OSError:
                continue
            out[os.path.relpath(p, directory)] = (st.st_mtime_ns, st.st_size)
    return out


def has_backup_files(directory):
    return any(n.endswith((".sql", ".gz", ".dump", ".bak", ".archive"))
               for n in files_state(directory))


def wait_for(pred, timeout, step=0.5):
    end = time.time() + timeout
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(step)
    return None


def remove_task(tid):
    if not tid:
        return
    try:
        post("/api/schedule/remove", {"id": tid})
    except Exception:
        pass


SERVICE_ENV_KEYS = ("LD_LIBRARY_PATH", "MARIADB_PLUGIN_DIR",
                    "ODBCSYSINI", "TNS_ADMIN")


def _uvcat_pids_for_port():
    """只匹配监听目标端口的 uvcat 进程，避免误伤其它端口（例如主工作区 8730）。"""
    out = []
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        try:
            raw = open(f"/proc/{name}/cmdline", "rb").read()
        except OSError:
            continue
        args = [a.decode(errors="replace") for a in raw.split(b"\0") if a]
        if not args or os.path.basename(args[0]) != "uvcat":
            continue
        port = 8730
        for i, a in enumerate(args):
            if a == "--port" and i + 1 < len(args):
                try: port = int(args[i + 1])
                except Exception: pass
            elif a.startswith("--port="):
                try: port = int(a.split("=", 1)[1])
                except Exception: pass
        if port == API_PORT:
            out.append(int(name))
    return out


def service_env():
    """重启服务所需的环境：优先沿用当前进程的环境（run-all-tests.sh
    已导出这些变量），再按同一份清单补齐缺失项。"""
    env = dict(os.environ)

    # 服务当前进程的环境最可信（含 run-all-tests.sh 选定的 libuvcpp 版本）
    for pid in _uvcat_pids_for_port()[:1]:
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
    uv_lib = "/home/zwy/.local/opt/libuvcpp/1.15.1/lib"
    parts = [p for p in env.get("LD_LIBRARY_PATH", "").split(":")
             if p and p != uv_lib]
    parts.insert(0, uv_lib)
    for p in lib_dirs:
        if p not in parts:
            parts.append(p)
    env["LD_LIBRARY_PATH"] = ":".join(parts)

    env.setdefault("MARIADB_PLUGIN_DIR",
                   str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin"))
    env.setdefault("ODBCSYSINI", "/home/zwy/.local/opt/odbc-client/etc-onlydrv")
    env.setdefault("TNS_ADMIN", "/home/zwy/.local/opt/oracle-client/etc-net")
    return env


def restart_server():
    if managed_active():
        return bool(start_managed_server([], wait=20)) and bool(
            wait_for(health_ok, 20, step=0.3))
    # 先取旧进程的环境（含运行库路径），再停（只停目标端口的实例）
    env = service_env()
    import signal
    for pid in _uvcat_pids_for_port():
        try:
            os.kill(pid, signal.SIGTERM)
        except OSError:
            pass
    if not wait_for(lambda: not health_ok(), 15, step=0.3):
        return False
    cmd = ["./uvcat"]
    if API_PORT != 8730:
        cmd += ["--port", str(API_PORT)]
    cmd += ["--data-dir", DATA_DIR]
    with open("/tmp/uvcat-test.log", "a") as log:
        # 显式 --data-dir：默认目录是 ~/.local/share/uvcat，断言的是 build/data。
        subprocess.Popen(cmd, cwd=str(ROOT / "build"),
                         stdout=log, stderr=subprocess.STDOUT,
                         stdin=subprocess.DEVNULL, start_new_session=True,
                         env=env)
    return bool(wait_for(health_ok, 20, step=0.3))


# ---------------------------------------------------------------------------
print("=" * 66)
print("uvcat 定时备份调度验收")
print("=" * 66)

if not health_ok():
    print("  [FAIL] 服务未启动（" + API + "）")
    print("\n" + "=" * 66)
    print("PASS 0  FAIL 1")
    sys.exit(1)

shutil.rmtree(OUT, ignore_errors=True)
shutil.rmtree(OUT_PERSIST, ignore_errors=True)

# 清掉上一次异常中断留下的同名任务 / 同输出目录任务，
# 避免它们写进本次断言用的目录
for _t in list_tasks():
    if (_t.get("name", "").startswith("sched-test") or
            _t.get("out_dir") in (OUT, OUT_PERSIST)):
        try:
            post("/api/schedule/remove", {"id": _t["id"]})
        except Exception:
            pass

tasks_file = Path(DATA_DIR) / "schedules.json"
main_id = None
persist_id = None

try:
    # ---------- [1] add ----------
    print("\n[1] 新增定时任务")
    base = {"name": "sched-test", "kind": "schema",
            "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                           "user": "dev", "password": PASSWORD,
                           "database": SCHEMA},
            "schema": SCHEMA, "out_dir": OUT, "interval_sec": 60}
    st, raw, r = post("/api/schedule/add", base)
    check("1.1 add 返回 ok", st == 200 and r.get("ok") is True, mask(raw[:300]))
    main_id = r.get("id")
    check("1.2 返回服务端 id", bool(main_id), f"id={main_id}")

    # ---------- [2] list ----------
    print("\n[2] 列表与口令脱敏")
    st, raw, r = get("/api/schedule/list")
    task = find_task(main_id)
    check("2.1 list 含新任务", task is not None, mask(raw[:300]))
    dump = json.dumps(task or {}, ensure_ascii=False)
    check("2.2 响应无 password 字段", "password" not in (task or {}))
    check("2.3 响应无口令明文", PASSWORD not in raw)
    check("2.4 has_password=true", (task or {}).get("has_password") is True)
    check("2.5 interval_sec=60", (task or {}).get("interval_sec") == 60)
    check("2.6 kind=schema", (task or {}).get("kind") == "schema")
    check("2.6b 列表文本未泄漏口令", PASSWORD not in json.dumps(r))

    # ---------- [3] 60 秒自动执行 ----------
    print("\n[3] 定时触发（首次 ≤75 秒）")
    ok = wait_for(lambda: (has_backup_files(OUT) and
                           (find_task(main_id) or {}).get("last_status") == "ok"),
                  75)
    task = find_task(main_id) or {}
    check("3.1 out_dir 下出现备份文件", has_backup_files(OUT),
          str(sorted(files_state(OUT))[:5]))
    check("3.2 last_status=ok", task.get("last_status") == "ok",
          mask(task.get("last_error", "")))
    check("3.3 last_run 已填写", bool(task.get("last_run")),
          task.get("last_run", ""))
    first_run = task.get("last_run", "")
    first_files = files_state(OUT)

    print("\n[4] 第二个自动周期（间隔 60 秒）")
    ok2 = wait_for(lambda: (find_task(main_id) or {}).get("last_run", "") !=
                   first_run, 90)
    task2 = find_task(main_id) or {}
    check("4.1 60 秒后再次自动执行", bool(ok2),
          f"{first_run} -> {task2.get('last_run', '')}")
    second_files = files_state(OUT)
    changed = [n for n in second_files
               if first_files.get(n) and second_files[n][0] > first_files[n][0]]
    check("4.2 备份文件时间戳更新", bool(changed), ",".join(changed[:4]))
    check("4.3 本次仍为 ok", task2.get("last_status") == "ok",
          mask(task2.get("last_error", "")))

    # ---------- [5] run_now ----------
    print("\n[5] run_now 立即执行")
    before = files_state(OUT)
    st, raw, r = post("/api/schedule/run_now", {"id": main_id})
    check("5.1 run_now 接受请求", st == 200 and r.get("ok") is True,
          mask(raw[:300]))
    newer = wait_for(
        lambda: (lambda cur: [n for n in cur if before.get(n) and
                              cur[n][0] > before[n][0]])(files_state(OUT)),
        30)
    after = files_state(OUT)
    _ = after
    # 文件先落、状态后写：这里必须等「跑完」（last_status 不再是 running），
    # 否则读到的是运行中的中间态。原来直接断言，等于在赌文件写完与 finish() 的先后。
    wait_for(lambda: (find_task(main_id) or {}).get("last_status") != "running", 30,
             step=0.2)
    check("5.2 run_now 完成后 last_status=ok",
          (find_task(main_id) or {}).get("last_status") == "ok",
          mask((find_task(main_id) or {}).get("last_error", "")))
    check("5.3 文件时间戳再次更新", bool(newer), ",".join((newer or [])[:4]))
    check("5.4 列表无口令明文", PASSWORD not in
          json.dumps(find_task(main_id) or {}, ensure_ascii=False))

    # ---------- [6] enable / disable ----------
    print("\n[6] 启停开关")
    st, raw, r = post("/api/schedule/enable", {"id": main_id, "enabled": False})
    check("6.1 disable ok", st == 200 and r.get("ok") is True, mask(raw[:200]))
    check("6.2 list 里 enabled=false",
          (find_task(main_id) or {}).get("enabled") is False)
    last_before_enable = (find_task(main_id) or {}).get("last_run", "")
    st, raw, r = post("/api/schedule/enable", {"id": main_id, "enabled": True})
    check("6.3 enable ok", st == 200 and r.get("ok") is True, mask(raw[:200]))
    check("6.4 list 里 enabled=true",
          (find_task(main_id) or {}).get("enabled") is True)
    # enable 会把 next_due 置为当前时刻，下一次 tick（≤0.5s）立刻触发一次执行。
    # 必须先等这次执行完成（last_run 变化且不再 running）再删任务，否则
    # 在途执行稍后落盘会撞上 7.3 的「删除后无新备份」判据。
    wait_for(lambda: (lambda t: bool(t) and
                      t.get("last_run", "") != last_before_enable and
                      t.get("last_status") != "running")(find_task(main_id)),
             30, step=0.2)
    time.sleep(0.5)

    # ---------- [7] remove ----------
    print("\n[7] 删除后不再执行")
    st, raw, r = post("/api/schedule/remove", {"id": main_id})
    check("7.1 remove ok", st == 200 and r.get("ok") is True, mask(raw[:200]))
    check("7.2 列表里已无该任务", find_task(main_id) is None)
    removed_id, main_id = main_id, None
    snapshot = files_state(OUT)
    time.sleep(70)
    now_state = files_state(OUT)
    changed = [n for n in now_state
               if snapshot.get(n) is None or now_state[n] != snapshot[n]]
    check("7.3 删除后 70 秒无新备份", not changed, ",".join(changed[:4]))
    check("7.4 schedules.json 不再含该 id",
          removed_id not in (tasks_file.read_text() if tasks_file.exists()
                             else ""))
    check("7.5 schedules.json 权限 0600",
          tasks_file.exists() and (tasks_file.stat().st_mode & 0o777) == 0o600,
          oct(tasks_file.stat().st_mode & 0o777) if tasks_file.exists() else "缺失")

    # ---------- [8] 重启持久化 ----------
    print("\n[8] 重启后任务仍在（持久化）")
    st, raw, r = post("/api/schedule/add", {
        "name": "sched-persist", "kind": "schema",
        "connection": {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                       "user": "dev", "password": PASSWORD,
                       "database": SCHEMA},
        "schema": SCHEMA, "out_dir": OUT_PERSIST,
        "interval_sec": 60, "enabled": False})
    persist_id = r.get("id")
    check("8.1 新增持久化测试任务", st == 200 and bool(persist_id),
          mask(raw[:200]))

    import signal
    for _pid in _uvcat_pids_for_port():
        try:
            os.kill(_pid, signal.SIGTERM)
        except OSError:
            pass
    down = wait_for(lambda: not health_ok(), 15, step=0.3)
    check("8.2 服务已停止", bool(down))

    up = restart_server()
    check("8.3 服务重新启动", bool(up))
    task = find_task(persist_id) if up else None
    check("8.4 重启后任务仍在 list 里", task is not None,
          f"id={persist_id}")
    check("8.5 重启后仍是 disabled", (task or {}).get("enabled") is False)
    check("8.6 重启后响应仍无口令明文", PASSWORD not in json.dumps(task or {}))

finally:
    # 清理测试任务（主任务失败时也要删）
    remove_task(main_id)
    remove_task(persist_id)
    shutil.rmtree(OUT, ignore_errors=True)
    shutil.rmtree(OUT_PERSIST, ignore_errors=True)

print("\n" + "=" * 66)
print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败:")
    for f in FAIL:
        print("  ✗", f)
print("=" * 66)
sys.exit(1 if FAIL else 0)
