#!/usr/bin/env python3
"""定时任务多时间模式验收（间隔/每周/指定日期 + 次数 + 持久化）。

覆盖：
  1. 旧请求只给 interval_sec 仍兼容（>=60），结构化字段回显齐全；
  2. 间隔模式秒级（2 秒）真实触发、执行失败也消耗次数、达到 max_runs 停用；
     真实 MySQL 2 秒间隔备份落盘到 out_dir；
  3. 每周固定时间：星期/时间归一化、next_run 本地时区换算、到点触发；
  4. 指定日历日期时间：过去日期报错、到点触发后 completed/enabled=false；
  5. 校验：非法单位、次数<0、星期为空/越界、非法时间/日期、date max_runs>1；
  6. manual run_now 不消耗计划次数；
  7. schedules.json 持久化，重启 uvcat 后任务字段/runs_done/调度继续生效。

只依赖标准库；服务需已启动（UVCAT_API 可覆盖端口，UVCAT_SCHED_DATA_DIR 指定数据目录）。
"""
from verify_creds import cred as _vc
import datetime
import json
import os
import shutil
import signal
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path
from urllib.parse import urlparse

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")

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

API_PORT = managed_direct_port() or (urlparse(API).port or 80)
ROOT = Path(__file__).resolve().parent.parent
DATA_DIR = str(managed_data_dir(os.environ.get("UVCAT_SCHED_DATA_DIR", str(ROOT / "build" / "data"))))
OUT = "/tmp/uvcat-schedmodes-out"
MYSQL_PASS = _vc("UVCAT_MYSQL_PASSWORD")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "dev", "password": MYSQL_PASS, "database": "devdb"}
DUMMY = {"kind": "mysql", "host": "127.0.0.1", "port": 1, "user": "x",
         "password": "x", "database": "d"}
PASS, FAIL = [], []


def mask(s):
    return str(s).replace(MYSQL_PASS, "***")


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""), flush=True)
    return cond


def _request(path, payload=None, method=None, timeout=20):
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(
        API + path, data=data, headers={"Content-Type": "application/json"},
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
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:200]}
    return status, raw, body


def post(path, payload):
    return _request(path, payload, "POST")


def get(path):
    return _request(path, None, "GET")


def add_task(**kw):
    base = {"name": "schedmode-test", "kind": "schema",
            "connection": DUMMY, "schema": "d", "out_dir": OUT,
            "enabled": False}
    base.update(kw)
    return post("/api/schedule/add", base)


def find_task(tid):
    _, _, b = get("/api/schedule/list")
    return next((t for t in (b.get("tasks") or []) if t.get("id") == tid), None)


def wait_for(pred, timeout, step=0.2):
    end = time.time() + timeout
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(step)
    return None


def cleanup_task(tid):
    if tid:
        try:
            post("/api/schedule/remove", {"id": tid})
        except Exception:
            pass


SERVICE_ENV_KEYS = ("LD_LIBRARY_PATH", "MARIADB_PLUGIN_DIR",
                    "ODBCSYSINI", "TNS_ADMIN")


def _uvcat_pids_for_port():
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
    env = dict(os.environ)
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


def health_ok():
    try:
        _, _, b = get("/api/health")
        return b.get("ok") is True
    except Exception:
        return False


def restart_server():
    if managed_active():
        return bool(start_managed_server([], wait=20)) and bool(
            wait_for(health_ok, 20, step=0.3))
    env = service_env()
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
        subprocess.Popen(cmd, cwd=str(ROOT / "build"),
                         stdout=log, stderr=subprocess.STDOUT,
                         stdin=subprocess.DEVNULL, start_new_session=True,
                         env=env)
    return bool(wait_for(health_ok, 20, step=0.3))


def iso_to_local_fields(s):
    dt = datetime.datetime.strptime(s, "%Y-%m-%dT%H:%M:%SZ").replace(
        tzinfo=datetime.timezone.utc).astimezone()
    return dt


def main():
    print("=" * 66)
    print("uvcat 定时任务多时间模式验收")
    print("=" * 66)
    if not health_ok():
        print("  [FAIL] 服务未启动（" + API + "）")
        return 1
    shutil.rmtree(OUT, ignore_errors=True)
    # 清理上次遗留测试任务
    for t in (get("/api/schedule/list")[2].get("tasks") or []):
        if str(t.get("name", "")).startswith("schedmode-test"):
            cleanup_task(t.get("id"))
    ids = []
    try:
        print("\n[1] 旧 interval_sec 兼容与结构化字段回显")
        st, raw, r = add_task(interval_sec=60, enabled=False)
        check("1.1 旧请求 interval_sec=60 可添加", st == 200 and r.get("ok"), raw[:160])
        lid = r.get("id"); ids.append(lid)
        t = find_task(lid)
        check("1.2 回显 mode/interval_value/unit/max_runs",
              t and t.get("mode") == "interval" and t.get("interval_value") == 60 and
              t.get("interval_unit") == "second" and t.get("max_runs") == 0 and
              t.get("runs_done") == 0 and t.get("remaining_runs") is None and
              t.get("completed") is False, json.dumps(t, ensure_ascii=False)[:300])
        st, raw, r = add_task(interval_sec=30)
        check("1.3 旧请求 interval_sec<60 仍被拒绝", st == 400 and not r.get("ok"), raw[:160])

        print("\n[2] 间隔模式：校验与秒级触发")
        for name, kw in [
            ("非法单位", dict(mode="interval", interval_value=5, interval_unit="week")),
            ("数值<=0", dict(mode="interval", interval_value=0, interval_unit="second")),
            ("次数<0", dict(mode="interval", interval_value=5, interval_unit="second", max_runs=-1)),
            ("未知 mode", dict(mode="cron", interval_value=5, interval_unit="second")),
        ]:
            st, raw, r = add_task(**kw)
            check("2.1 拒绝 " + name, st == 400 and not r.get("ok"), raw[:160])

        st, raw, r = add_task(mode="interval", interval_value=2, interval_unit="second",
                              max_runs=2, connection=MYSQL, schema="devdb",
                              enabled=True)
        check("2.2 2 秒间隔任务添加成功", st == 200 and r.get("ok"), mask(raw[:200]))
        iid = r.get("id"); ids.append(iid)
        t0 = find_task(iid)
        check("2.3 新结构化间隔正常回显",
              t0 and t0.get("interval_sec") == 2 and t0.get("remaining_runs") == 2 and
              bool(t0.get("next_run")), json.dumps(t0, ensure_ascii=False)[:260])

        def done_timer():
            x = find_task(iid)
            return x if x and x.get("completed") and x.get("last_status") not in ("", "running") else None

        t = wait_for(done_timer, 120)
        check("2.4 2 秒间隔触发 2 次后完成", bool(t),
              json.dumps(t, ensure_ascii=False)[:300])
        if t:
            check("2.5 completed=true / enabled=false / remaining=0 / next_run=null",
                  t.get("runs_done") == 2 and t.get("completed") is True and
                  t.get("enabled") is False and t.get("remaining_runs") == 0 and
                  t.get("next_run") is None, json.dumps(t, ensure_ascii=False)[:300])
            files = [n for _r, _d, fs in os.walk(OUT) for n in fs]
            check("2.6 定时备份执行成功并生成文件（输出目录规则）",
                  t.get("last_status") == "ok" and "manifest.json" in files and len(files) > 1,
                  "%s files=%s" % (t.get("last_status"), str(sorted(files)[:5])))

        print("\n[3] 每周固定时间")
        for name, kw in [
            ("星期为空", dict(mode="weekly", weekdays=[], time="03:30:00")),
            ("星期越界", dict(mode="weekly", weekdays=[8], time="03:30:00")),
            ("非法时间", dict(mode="weekly", weekdays=[1], time="25:00:00")),
        ]:
            st, raw, r = add_task(**kw)
            check("3.1 拒绝 " + name, st == 400 and not r.get("ok"), raw[:160])
        st, raw, r = add_task(mode="weekly", weekdays=[3, 1], time="3:30",
                              max_runs=2, enabled=True)
        check("3.2 每周任务添加成功", st == 200 and r.get("ok"), raw[:200])
        wid = r.get("id"); ids.append(wid)
        t = find_task(wid)
        check("3.3 星期排序去重/时间归一化",
              t and t.get("weekdays") == [1, 3] and t.get("time") == "03:30:00" and
              t.get("max_runs") == 2 and t.get("remaining_runs") == 2,
              json.dumps(t, ensure_ascii=False)[:260])
        if t and t.get("next_run"):
            local = iso_to_local_fields(t["next_run"])
            check("3.4 next_run 本地时区匹配星期与时分秒",
                  local.isoweekday() in (1, 3) and local.strftime("%H:%M:%S") == "03:30:00",
                  str(local))

        # 每周实际到点触发（按当前时间 +4 秒计算目标星期/时间）
        target = datetime.datetime.now() + datetime.timedelta(seconds=4)
        st, raw, r = add_task(mode="weekly", weekdays=[target.isoweekday()],
                              time=target.strftime("%H:%M:%S"), max_runs=1,
                              enabled=True)
        check("3.5 近期每周任务添加成功", st == 200 and r.get("ok"), raw[:200])
        wlive = r.get("id"); ids.append(wlive)
        t = wait_for(lambda: (lambda x: x if x and x.get("completed") and x.get("last_status") == "error" else None)(
            find_task(wlive)), 12)
        check("3.6 每周到点触发并完成（失败也消耗次数）",
              bool(t) and t.get("runs_done") == 1 and t.get("completed") is True and
              t.get("enabled") is False and t.get("last_status") == "error",
              json.dumps(t, ensure_ascii=False)[:300] if t else "未触发")

        print("\n[4] 指定日历日期时间")
        for name, kw in [
            ("非法日期", dict(mode="date", date="2026-02-30", time="08:00:00")),
            ("过去日期", dict(mode="date", date="2020-01-01", time="08:00:00")),
            ("max_runs>1", dict(mode="date", date="2099-01-01", time="08:00:00", max_runs=2)),
            ("非法时间", dict(mode="date", date="2099-01-01", time="24:00:00")),
        ]:
            st, raw, r = add_task(**kw)
            check("4.1 拒绝 " + name, st == 400 and not r.get("ok"), raw[:160])
        fut = (datetime.datetime.now() + datetime.timedelta(days=2)).strftime("%Y-%m-%d")
        st, raw, r = add_task(mode="date", date=fut, time="08:00:00", enabled=True)
        check("4.2 未来日期任务添加成功", st == 200 and r.get("ok"), raw[:200])
        did = r.get("id"); ids.append(did)
        t = find_task(did)
        check("4.3 date 默认 max_runs=1 且 next_run 正确",
              t and t.get("max_runs") == 1 and t.get("remaining_runs") == 1 and
              t.get("time") == "08:00:00" and t.get("date") == fut and
              t.get("next_run"), json.dumps(t, ensure_ascii=False)[:280])
        if t and t.get("next_run"):
            local = iso_to_local_fields(t["next_run"])
            check("4.4 next_run 本地日期时间一致",
                  local.strftime("%Y-%m-%d %H:%M:%S") == fut + " 08:00:00",
                  str(local))

        # 日期到点触发
        target = datetime.datetime.now() + datetime.timedelta(seconds=4)
        st, raw, r = add_task(mode="date", date=target.strftime("%Y-%m-%d"),
                              time=target.strftime("%H:%M:%S"), enabled=True)
        check("4.5 近期日期任务添加成功", st == 200 and r.get("ok"), raw[:200])
        dlive = r.get("id"); ids.append(dlive)
        t = wait_for(lambda: (lambda x: x if x and x.get("completed") and x.get("last_status") not in ("", "running") else None)(
            find_task(dlive)), 12)
        check("4.6 指定日期到点触发后标记完成并停用",
              bool(t) and t.get("runs_done") == 1 and t.get("max_runs") == 1 and
              t.get("completed") is True and t.get("enabled") is False and
              t.get("next_run") is None and t.get("runs_done") == 1,
              json.dumps(t, ensure_ascii=False)[:300] if t else "未触发")

        print("\n[5] manual run_now 不消耗计划次数")
        st, raw, r = add_task(mode="interval", interval_value=100,
                              interval_unit="second", max_runs=1,
                              enabled=False)
        mid = r.get("id"); ids.append(mid)
        st, raw, r = post("/api/schedule/run_now", {"id": mid})
        check("5.1 run_now 接受", st == 200 and r.get("ok"), raw[:160])
        wait_for(lambda: (lambda x: x if x and x.get("last_status") not in ("running", "") else None)(
            find_task(mid)), 10)
        t = find_task(mid)
        check("5.2 run_now 后 runs_done 仍为 0 且未完成",
              t and t.get("runs_done") == 0 and t.get("completed") is False and
              t.get("remaining_runs") == 1, json.dumps(t, ensure_ascii=False)[:260])

        print("\n[6] 持久化与重启后继续调度")
        st, raw, r = add_task(mode="interval", interval_value=3,
                              interval_unit="second", max_runs=2, enabled=True)
        pid = r.get("id"); ids.append(pid)
        t = wait_for(lambda: (lambda x: x if x and x.get("runs_done", 0) >= 1 else None)(
            find_task(pid)), 10)
        check("6.1 重启前已定时触发一次", bool(t) and t.get("runs_done") == 1,
              json.dumps(t, ensure_ascii=False)[:240] if t else "未触发")
        sched_file = Path(DATA_DIR) / "schedules.json"
        txt = sched_file.read_text() if sched_file.exists() else ""
        check("6.2 schedules.json 含结构化字段与 next_due",
              '"mode":"interval"' in txt and '"max_runs":2' in txt and '"next_due":' in txt)
        check("6.3 重启 uvcat", restart_server())
        t = find_task(pid)
        check("6.4 重启后任务仍在且字段/runs_done 保留",
              bool(t) and t.get("mode") == "interval" and
              t.get("interval_value") == 3 and t.get("max_runs") == 2 and
              t.get("runs_done") == 1 and t.get("enabled") is True,
              json.dumps(t, ensure_ascii=False)[:280] if t else "任务丢失")
        t = wait_for(lambda: (lambda x: x if x and x.get("completed") and x.get("last_status") not in ("", "running") else None)(
            find_task(pid)), 12)
        check("6.5 重启后继续调度并完成剩余一次",
              bool(t) and t.get("runs_done") == 2 and t.get("completed") is True and
              t.get("enabled") is False,
              json.dumps(t, ensure_ascii=False)[:280] if t else "未完成")
    finally:
        for i in ids:
            cleanup_task(i)
        shutil.rmtree(OUT, ignore_errors=True)

    print("\n" + "=" * 66)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    if FAIL:
        print("失败:")
        for f in FAIL:
            print("  ✗", f)
    print("=" * 66)
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
