#!/usr/bin/env python3
"""服务监听设置 / 重启自切换 / 访问白名单与黑名单 / 内置 local 账号语义验收。

探针自行启动临时 uvcat 实例（临时 data-dir + 随机端口），不触碰 8730。
只依赖标准库；需先构建 build/uvcat（可用 UVCAT_BIN 指定可执行文件）。
"""
import json
import os
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIN = os.environ.get("UVCAT_BIN", str(ROOT / "build" / "uvcat"))
WEB_ROOT = str(ROOT / "web")
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  " + str(detail)) if detail else ""), flush=True)
    return bool(cond)


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def child_env():
    env = dict(os.environ)
    libs = [
        str(ROOT / "third_party" / "mysql-client" / "lib"),
        "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
        "/home/zwy/.local/opt/pg-client/lib",
        "/home/zwy/.local/opt/sqlite-client/lib",
        "/home/zwy/.local/opt/odbc-client/lib",
        "/home/zwy/.local/opt/mongo-client/lib",
        "/home/zwy/.local/opt/oracle-client/lib",
    ]
    old = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = ":".join(libs + ([old] if old else []))
    return env


def request(base, path, payload=None, method=None, token=None, timeout=20,
            headers=None):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
    h = {"Content-Type": "application/json; charset=utf-8"}
    if headers:
        h.update(headers)
    if token:
        h["Authorization"] = "Bearer " + token
    req = urllib.request.Request(
        base + path, data=data, headers=h,
        method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        status = e.code
    except Exception as e:
        return 0, str(e), {"ok": False, "error": "%s: %s" % (type(e).__name__, e)}
    try:
        body = json.loads(raw)
    except Exception:
        body = {"ok": False, "error": "非 JSON 响应: " + raw[:200]}
    return status, raw, body


def get(base, path, token=None, headers=None, timeout=20):
    return request(base, path, None, "GET", token=token, headers=headers,
                   timeout=timeout)


def post(base, path, payload=None, token=None, headers=None, timeout=20):
    return request(base, path, payload if payload is not None else {}, "POST",
                   token=token, headers=headers, timeout=timeout)


def wait_health(base, timeout=12.0):
    end = time.time() + timeout
    while time.time() < end:
        st, _, r = get(base, "/api/health", timeout=2)
        if st == 200 and r.get("ok") is True:
            return True
        time.sleep(0.15)
    return False


def local_login(base):
    st, raw, r = post(base, "/api/auth/local-login", {})
    if st == 200 and r.get("ok") is True:
        return r.get("token") or ""
    return ""


def port_is_closed(port, timeout=8.0):
    end = time.time() + timeout
    while time.time() < end:
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.settimeout(0.3)
        try:
            s.connect(("127.0.0.1", port))
            s.close()
            time.sleep(0.15)
        except Exception:
            s.close()
            return True
    return False


def pids_for_dir(data_dir):
    out = []
    marker = data_dir.encode("utf-8")
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        pid = int(name)
        if pid == os.getpid():
            continue
        try:
            with open("/proc/%d/cmdline" % pid, "rb") as f:
                raw = f.read()
        except Exception:
            continue
        if marker in raw and b"uvcat" in raw:
            out.append(pid)
    return out


def stop_pids(pids):
    for pid in pids:
        try:
            os.kill(pid, signal.SIGTERM)
        except Exception:
            pass
    end = time.time() + 4.0
    while time.time() < end:
        alive = []
        for pid in pids:
            try:
                os.kill(pid, 0)
                alive.append(pid)
            except Exception:
                pass
        if not alive:
            return
        time.sleep(0.1)
    for pid in pids:
        try:
            os.kill(pid, signal.SIGKILL)
        except Exception:
            pass


def start_instance(data_dir, port, extra=None):
    cmd = [BIN, "--data-dir", data_dir, "--web-root", WEB_ROOT,
           "--port", str(port)]
    if extra:
        cmd.extend(extra)
    log_path = os.path.join(data_dir, "instance.log")
    log = open(log_path, "ab")
    proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                            stdin=subprocess.DEVNULL, start_new_session=True,
                            env=child_env())
    base = "http://127.0.0.1:%d" % port
    ok = wait_health(base, timeout=15)
    if not ok:
        try:
            proc.terminate()
        except Exception:
            pass
        print(open(log_path, encoding="utf-8", errors="replace").read()[-2000:])
    return proc, base, log, ok


def main():
    if not os.path.isfile(BIN) or not os.access(BIN, os.X_OK):
        print("FAIL 找不到可执行文件: %s" % BIN)
        return 1
    tmp_dirs = []
    procs = []
    logs = []
    try:
        d1 = tempfile.mkdtemp(prefix="uvcat-srvset-main-")
        tmp_dirs.append(d1)
        port1 = free_port()
        proc1, base1, log1, ok = start_instance(d1, port1)
        procs.append(proc1)
        logs.append(log1)
        if not check("临时实例启动成功（随机端口 %d）" % port1, ok):
            return 1
        boot_log = ""
        try:
            with open(os.path.join(d1, "instance.log"), encoding="utf-8", errors="replace") as lf:
                boot_log = lf.read()
        except Exception:
            pass
        check("启动日志打印实际生效 bind/port 与设置文件路径",
              ("listening : http://127.0.0.1:%d" % port1) in boot_log and
              ("settings  : %s/server_settings.json" % d1) in boot_log,
              boot_log[:260].replace("\n", " | "))

        print("\n[S1] 默认配置 / 首次启动登录门槛 / 鉴权与权限")
        st, raw, r = get(base1, "/api/auth/me")
        check("S1 空 data-dir 首次访问未认证（显示登录页而非直接放行）",
              st == 200 and r.get("ok") is True and
              r.get("authenticated") is False and
              r.get("local_login_enabled") is True and
              r.get("is_local_request") is True, raw[:220])
        st, raw, r = get(base1, "/api/connections")
        check("S1 未登录访问受保护接口 → 401",
              st == 401 and r.get("ok") is False, raw[:160])
        st, raw, r = get(base1, "/api/server/settings")
        check("S1 未登录访问 GET /api/server/settings → 401",
              st == 401 and r.get("ok") is False, raw[:160])
        st, raw, _ = get(base1, "/")
        check("S1 首页 HTML 可正常返回（前端登录页壳）",
              st == 200 and "index" in raw.lower() or "<!doctype" in raw.lower(),
              "HTTP %s len=%d" % (st, len(raw)))

        tok = local_login(base1)
        check("S1 本机 local 登录成功", bool(tok))

        st, raw, r = get(base1, "/api/server/settings", token=tok)
        acc = r.get("access") or {}
        check("S1 GET settings 字段完整（保存值/当前值/restart_required/data_dir/binary_path）",
              st == 200 and r.get("ok") is True and
              r.get("bind") == "127.0.0.1" and r.get("port") == 8730 and
              acc.get("whitelist_enabled") is False and
              acc.get("blacklist_enabled") is False and
              acc.get("whitelist") == ["127.0.0.1"] and
              acc.get("blacklist") == [] and
              r.get("current_bind") == "127.0.0.1" and
              r.get("current_port") == port1 and
              r.get("restart_required") is True and
              r.get("data_dir") == d1 and
              isinstance(r.get("binary_path"), str) and
              r.get("binary_path").endswith("/uvcat"), raw[:320])
        check("S1 默认只监听 127.0.0.1 而非 0.0.0.0（CLI 覆盖未写回设置文件）",
              r.get("bind") == "127.0.0.1" and r.get("current_bind") == "127.0.0.1")

        st, raw, r = post(base1, "/api/security/users", {
            "username": "probe_real", "role": "real", "password": "Probe1234",
            "enabled": True}, token=tok)
        real_tok = r.get("token") or ""
        check("S1 创建普通 real 用户", st == 200 and r.get("ok") is True and bool(real_tok),
              raw[:180])
        st, raw, r = get(base1, "/api/server/settings", token=real_tok)
        check("S1 无 security:manage 权限 GET settings → 403",
              st == 403 and r.get("ok") is False, raw[:160])
        st, raw, r = post(base1, "/api/server/settings", {"port": 9001}, token=real_tok)
        check("S1 无 security:manage 权限 POST settings → 403",
              st == 403 and r.get("ok") is False, raw[:160])

        print("\n[S2] 非法配置校验（400 且旧配置不变）")
        bad_cases = [
            ("非法主机名 bind", {"bind": "localhost"}),
            ("非法 IPv4 bind", {"bind": "999.1.1.1"}),
            ("空 bind", {"bind": "  "}),
            ("端口 0", {"port": 0}),
            ("端口 65536", {"port": 65536}),
            ("端口非整数", {"port": "abc"}),
            ("端口负数", {"port": -5}),
            ("非法 CIDR（前缀超界）", {"access": {"whitelist": ["10.0.0.0/33"]}}),
            ("非法 IPv6 CIDR", {"access": {"blacklist": ["::1/129"]}}),
            ("非法 IP 列表项", {"access": {"whitelist": ["not-an-ip"]}}),
            ("空列表项", {"access": {"blacklist": ["   "]}}),
            ("非法 CIDR 多斜杠", {"access": {"whitelist": ["192.168.1.0/24/1"]}}),
            ("超过 256 条上限", {"access": {"whitelist": ["10.0.%d.%d" % (i // 256, i % 256)
                                                          for i in range(257)]}}),
        ]
        for label, payload in bad_cases:
            st, raw, r = post(base1, "/api/server/settings", payload, token=tok)
            check("S2 %s → 400" % label,
                  st == 400 and r.get("ok") is False, raw[:200])
        st, raw, r = get(base1, "/api/server/settings", token=tok)
        check("S2 非法请求后旧配置保持不变",
              st == 200 and r.get("bind") == "127.0.0.1" and r.get("port") == 8730 and
              (r.get("access") or {}).get("whitelist") == ["127.0.0.1"] and
              (r.get("access") or {}).get("whitelist_enabled") is False, raw[:240])

        print("\n[S3] 合法保存：去空白/去重/IPv6 CIDR + 白名单本机放行 + 审计")
        st, raw, r = post(base1, "/api/server/settings", {
            "bind": " 127.0.0.1 ",
            "port": port1,
            "access": {
                "whitelist_enabled": False,
                "blacklist_enabled": False,
                "whitelist": [" 127.0.0.1 ", "127.0.0.1", "::1/128"],
                "blacklist": [" 10.0.0.0/8 "]
            }
        }, token=tok)
        acc = r.get("access") or {}
        check("S3 列表去空白/去重且接受 IPv6 CIDR",
              st == 200 and r.get("ok") is True and
              acc.get("whitelist") == ["127.0.0.1", "::1/128"] and
              acc.get("blacklist") == ["10.0.0.0/8"], raw[:240])
        check("S3 保存为当前端口后 restart_required=false",
              r.get("restart_required") is False and r.get("current_port") == port1,
              "restart_required=%s" % r.get("restart_required"))

        st, raw, r = post(base1, "/api/server/settings", {
            "access": {
                "whitelist_enabled": True,
                "blacklist_enabled": False,
                "whitelist": ["127.0.0.1"],
                "blacklist": []
            }
        }, token=tok)
        check("S3 白名单启用仅 127.0.0.1 保存成功", st == 200 and r.get("ok") is True,
              raw[:200])
        st, raw, r = get(base1, "/api/health")
        check("S3 白名单命中本机 → health 放行", st == 200 and r.get("ok") is True, raw[:160])
        st, raw, r = get(base1, "/api/server/settings", token=tok)
        check("S3 白名单下本机管理请求正常", st == 200 and r.get("ok") is True, raw[:160])
        st, raw, r = get(base1, "/api/audit?action=server_settings_update&limit=10", token=tok)
        entries = r.get("entries") or []
        hit = [e for e in entries if e.get("action") == "server_settings_update"
               and e.get("actor") == "local"]
        check("S3 规则变更记录审计（操作者 local + 新旧内容）",
              st == 200 and bool(hit) and "whitelist" in str(hit[0].get("detail") or ""),
              raw[:260])

        st, raw, r = post(base1, "/api/server/settings", {
            "access": {
                "whitelist_enabled": True,
                "whitelist": ["10.0.0.1"]
            }
        }, token=tok)
        check("S3 会锁死当前管理的规则 → 400 would_lock_out",
              st == 400 and r.get("code") == "would_lock_out", raw[:240])
        st, raw, r = get(base1, "/api/server/settings", token=tok)
        check("S3 锁死拒绝后白名单仍包含 127.0.0.1",
              st == 200 and (r.get("access") or {}).get("whitelist") == ["127.0.0.1"],
              raw[:200])
        st, raw, r = post(base1, "/api/server/settings", {
            "access": {
                "whitelist_enabled": False,
                "blacklist_enabled": False,
                "whitelist": ["127.0.0.1"],
                "blacklist": []
            }
        }, token=tok)
        check("S3 关闭白名单恢复默认", st == 200 and r.get("ok") is True, raw[:160])

        print("\n[S4] local 内置账号不可创建/删除")
        st, raw, r = post(base1, "/api/security/users", {
            "username": "local", "role": "admin", "password": "Probe1234"
        }, token=tok)
        check("S4 创建/覆盖 username=local → 400",
              st == 400 and r.get("ok") is False, raw[:200])
        st, raw, r = post(base1, "/api/security/users/delete",
                          {"username": "local"}, token=tok)
        check("S4 删除 username=local → 400",
              st == 400 and r.get("ok") is False, raw[:200])
        st, raw, r = get(base1, "/api/security/users", token=tok)
        names = [u.get("username") for u in (r.get("users") or [])]
        check("S4 local 不在用户列表且未被创建", "local" not in names, str(names))

        print("\n[S5] 重启前端口占用检查")
        occupied = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        occupied.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        occupied.bind(("127.0.0.1", 0))
        occupied.listen(1)
        occ_port = occupied.getsockname()[1]
        st, raw, r = post(base1, "/api/server/settings", {
            "bind": "127.0.0.1", "port": occ_port}, token=tok)
        check("S5 保存占用中的端口成功", st == 200 and r.get("restart_required") is True,
              raw[:200])
        st, raw, r = post(base1, "/api/server/restart", {}, token=tok)
        check("S5 目标端口被占用时 restart → 400 port_in_use",
              st == 400 and r.get("code") == "port_in_use" and
              "占用" in (r.get("error") or ""), raw[:240])
        occupied.close()

        print("\n[S6] 修改端口 → 重启自切换 → 新端口验证 → 持久化")
        new_port = free_port()
        while new_port == port1:
            new_port = free_port()
        st, raw, r = post(base1, "/api/server/settings", {
            "bind": "127.0.0.1", "port": new_port}, token=tok)
        check("S6 保存新端口 → restart_required=true",
              st == 200 and r.get("ok") is True and r.get("port") == new_port and
              r.get("restart_required") is True, raw[:200])
        st, raw, r = post(base1, "/api/server/restart", {}, token=tok)
        check("S6 POST restart 返回 restarting/bind/port/url",
              st == 200 and r.get("ok") is True and r.get("restarting") is True and
              r.get("bind") == "127.0.0.1" and r.get("port") == new_port and
              str(r.get("url", "")).startswith("http://127.0.0.1:%d" % new_port),
              raw[:240])
        new_base = "http://127.0.0.1:%d" % new_port
        h_ok = wait_health(new_base, timeout=20)
        check("S6 新端口 /api/health 返回 ok", h_ok)
        check("S6 旧端口已关闭", port_is_closed(port1, timeout=10))
        st, raw, _ = get(new_base, "/")
        check("S6 新端口首页/登录页可访问", st == 200 and len(raw) > 100, "HTTP %s" % st)
        tok2 = local_login(new_base)
        check("S6 新端口 local 登录与 API 正常", bool(tok2))
        st, raw, r = get(new_base, "/api/server/settings", token=tok2)
        check("S6 重启后配置持久化且实际监听匹配",
              st == 200 and r.get("bind") == "127.0.0.1" and
              r.get("port") == new_port and
              r.get("current_bind") == "127.0.0.1" and
              r.get("current_port") == new_port and
              r.get("restart_required") is False, raw[:300])
        p = os.path.join(d1, "server_settings.json")
        mode = stat.S_IMODE(os.stat(p).st_mode)
        disk = json.load(open(p, encoding="utf-8"))
        check("S6 server_settings.json 落盘 0600 且内容为新端口",
              mode == 0o600 and disk.get("bind") == "127.0.0.1" and
              disk.get("port") == new_port, "mode=%o %s" % (mode, disk))

        print("\n[S7] 独立实例：黑名单命中本机 → 403（含 health）")
        d2 = tempfile.mkdtemp(prefix="uvcat-srvset-black-")
        tmp_dirs.append(d2)
        port2 = free_port()
        proc2, base2, log2, ok2 = start_instance(d2, port2)
        procs.append(proc2)
        logs.append(log2)
        check("S7 独立实例启动", ok2)
        tok_b = local_login(base2)
        st, raw, r = post(base2, "/api/server/settings", {
            "access": {"blacklist_enabled": True, "blacklist": ["127.0.0.1"]}
        }, token=tok_b)
        check("S7 黑名单会阻止当前管理来源 → 400 would_lock_out",
              st == 400 and r.get("code") == "would_lock_out", raw[:220])
        st, raw, r = get(base2, "/api/health")
        check("S7 拒绝后 health 仍可访问", st == 200 and r.get("ok") is True, raw[:160])
        st, raw, r = post(base2, "/api/server/settings", {
            "confirm_lockout": True,
            "access": {"blacklist_enabled": True, "blacklist": ["127.0.0.1"]}
        }, token=tok_b)
        check("S7 confirm_lockout=true 允许保存黑名单", st == 200 and r.get("ok") is True,
              raw[:200])
        st, raw, r = get(base2, "/api/health")
        check("S7 黑名单命中本机 → /api/health 403 ip_blacklisted",
              st == 403 and r.get("ok") is False and
              r.get("code") == "ip_blacklisted", raw[:200])
        st, raw, r = get(base2, "/api/security/status",
                         headers={"X-Forwarded-For": "10.1.2.3"})
        check("S7 黑名单命中 → 其他 API 403（X-Forwarded-For 无法绕过）",
              st == 403 and r.get("code") == "ip_blacklisted", raw[:200])
        st, raw, r = get(base2, "/")
        check("S7 黑名单命中 → 首页同样 403",
              st == 403 and r.get("code") == "ip_blacklisted", raw[:160])
    finally:
        for lg in logs:
            try:
                lg.close()
            except Exception:
                pass
        for proc in procs:
            try:
                if proc.poll() is None:
                    proc.terminate()
            except Exception:
                pass
        for d in tmp_dirs:
            stop_pids(pids_for_dir(d))
        for proc in procs:
            try:
                proc.wait(timeout=3)
            except Exception:
                try:
                    proc.kill()
                except Exception:
                    pass
        for d in tmp_dirs:
            # 确保重启后的 detached 进程也被清理
            stop_pids(pids_for_dir(d))
            try:
                import shutil
                shutil.rmtree(d, ignore_errors=True)
            except Exception:
                pass

    print("\n" + "=" * 66)
    print("PASS %d  FAIL %d" % (len(PASS), len(FAIL)))
    if FAIL:
        print("失败用例:", FAIL)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
