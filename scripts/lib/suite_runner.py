#!/usr/bin/env python3
"""统一验收套件运行器（被 run-all-tests.sh / run-ci-tests.sh 调用）。

职责：
  * 对每个 verify_*.py 套件选择运行方式：
      - self   : 脚本自己启动临时实例（verify_smart_search 等），直接运行；
      - direct : 夹具起临时实例（不经代理），UVCAT_API 指向实例本身，
                 适合自带 local-login 令牌或需要断言未登录 401 的脚本；
      - proxy  : 夹具起临时实例 + 认证注入代理，UVCAT_API 指向代理，
                 旧脚本无需改动即可带认证访问；
  * 每个套件使用独立的临时实例/临时 data-dir（失败互不污染，也不碰 8730）；
  * 解析脚本输出的 PASS n FAIL m [SKIP k]，汇总套件数与 PASS/FAIL/SKIP；
  * 失败 / 异常（退出码 0 但 PASS 0）/ 超时都会让进程返回非 0。
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "scripts"
sys.path.insert(0, str(SCRIPTS))

from lib.uvcat_test_env import (  # noqa: E402
    UvcatTestEnv, load_credentials, build_server_env,
)

# 自己启动临时实例、完全不依赖 UVCAT_API 的脚本
SELF_SUITES = {
    "verify_smart_search.py",
    "verify_upload_first_restore.py",
    "verify_job_delete.py",
    "verify_storage_cleaner.py",
    "verify_server_settings.py",
    "verify_ux_fixes.py",
    "verify_windows_service.py",
}

# 需要临时实例但自带令牌 / 验证未登录 401，不经过认证注入代理
DIRECT_ENV_SUITES = {
    "verify_admin.py",
    "verify_ai_governance.py",
    "verify_jobs_progress.py",
    "verify_local_login.py",
    "verify_terminal.py",
    "verify_mask_template.py",
    "verify_realistic_env.py",
    "verify_auth_required.py",
}

# 明确跳过的脚本（不计 PASS，单独列出并计数）
ALWAYS_SKIP = {
    "verify_creds.py": "公共凭据读取模块，不含可执行验收用例",
}

SUMMARY_RE = re.compile(
    r"PASS\s+(\d+)\s+FAIL\s+(\d+)(?:\s+SKIP\s+(\d+))?")


def unique(items):
    out = []
    for x in items:
        if x not in out:
            out.append(x)
    return out


def run_unit_tests(verbose=True):
    """运行纯单测二进制（存在才跑），返回 (pass, fail, failed_names)。"""
    total_p = total_f = 0
    failed = []
    for binary in ("uvcat-unit-test", "uvcat-format-test",
                   "uvcat-history-test", "uvcat-schedule-test"):
        path = ROOT / "build" / binary
        if not path.is_file():
            continue
        if verbose:
            print("\n########## build/%s ##########" % binary)
        try:
            proc = subprocess.run(
                [str(path)], cwd=str(ROOT), capture_output=True, text=True,
                timeout=300)
            out = (proc.stdout or "") + (proc.stderr or "")
            rc = proc.returncode
        except subprocess.TimeoutExpired as e:
            out = "TIMEOUT: %s" % e
            rc = 124
        if verbose:
            lines = out.splitlines()
            print("\n".join(lines[-4:]))
        last = None
        for m in SUMMARY_RE.finditer(out):
            last = m
        p, f = (int(last.group(1)), int(last.group(2))) if last else (0, 0)
        if rc != 0 and f == 0:
            f = 1
        total_p += p
        total_f += f
        if rc != 0 or f > 0:
            failed.append("build/" + binary)
    return total_p, total_f, failed


def run_one(script: Path, mode: str, timeout: float):
    """运行单个脚本，返回 result dict。"""
    name = script.name
    env = None
    t0 = time.time()
    out = ""
    rc = 0
    harness = None
    if mode in ("proxy", "direct"):
        harness = UvcatTestEnv(start_proxy=(mode == "proxy"))
        try:
            harness.start()
        except Exception as e:
            return {
                "name": name, "mode": mode, "rc": 3, "p": 0, "f": 1,
                "k": 0, "suite_skip": False, "out": str(e),
                "timed_out": False, "elapsed": time.time() - t0,
            }
        env = harness.env_vars(direct=(mode == "direct"))
    else:
        # 自启动脚本：清掉夹具变量，避免误连；仍加载测试凭据
        load_credentials()
        env = build_server_env()
        for key in ("UVCAT_API", "UVCAT_DATA_DIR", "UVCAT_PID",
                    "UVCAT_TEST_DIRECT_API", "UVCAT_TEST_DATA_DIR",
                    "UVCAT_TEST_PORT", "UVCAT_TEST_PID_FILE"):
            env.pop(key, None)
    timed_out = False
    try:
        proc = subprocess.run(
            [sys.executable, str(script)], cwd=str(ROOT), env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            errors="replace", timeout=timeout,
            start_new_session=True)
        out = proc.stdout or ""
        rc = proc.returncode
    except subprocess.TimeoutExpired as e:
        timed_out = True
        out = (e.stdout.decode("utf-8", "replace")
               if isinstance(e.stdout, bytes) else (e.stdout or ""))
        out += "\n[TIMEOUT] 超过 %.0fs" % timeout
        rc = 124
    finally:
        if harness is not None:
            try:
                harness.stop()
            except Exception:
                pass
    lines = out.splitlines()
    last = None
    for m in SUMMARY_RE.finditer(out):
        last = m
    p = int(last.group(1)) if last else 0
    f = int(last.group(2)) if last else 0
    k = int(last.group(3) or 0) if last else 0
    suite_skip = any(line.startswith("SKIP ") for line in lines)
    return {
        "name": name, "mode": mode, "rc": rc, "p": p, "f": f, "k": k,
        "suite_skip": suite_skip, "out": out, "timed_out": timed_out,
        "elapsed": time.time() - t0,
    }


def print_header(name: str):
    print("\n########## %s ##########" % name, flush=True)


def run_suite(script: Path, mode: str, timeout: float):
    print_header("scripts/" + script.name)
    res = run_one(script, mode, timeout)
    tail = res["out"].splitlines()[-8:]
    if tail:
        print("\n".join(tail), flush=True)
    return res


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="",
                    help="仅运行名字匹配该正则的套件（调试用）")
    ap.add_argument("--timeout", type=float, default=900.0,
                    help="单个套件超时秒数")
    ap.add_argument("--ci", action="store_true",
                    help="CI 白名单模式（传入具体脚本列表）")
    ap.add_argument("--no-unit", action="store_true")
    ap.add_argument("--title", default="汇总")
    ap.add_argument("--skip", action="append", default=[],
                    help="显式跳过的套件，格式：文件名=原因（可重复）")
    ap.add_argument("suites", nargs="*")
    args = ap.parse_args(argv)

    load_credentials()
    extra_skip = {}
    for item in args.skip:
        if "=" in item:
            k, v = item.split("=", 1)
            extra_skip[Path(k.strip()).name] = v.strip()
        elif item.strip():
            extra_skip[Path(item.strip()).name] = "显式跳过"

    if args.ci:
        suite_paths = [Path(s) if Path(s).is_absolute() else (ROOT / s)
                       for s in args.suites]
        # 显式跳过的套件也纳入统计（不静默遗漏）
        seen = {p.name for p in suite_paths}
        for k in extra_skip:
            if k not in seen:
                suite_paths.append(SCRIPTS / k)
    else:
        suite_paths = sorted(SCRIPTS.glob("verify_*.py"))
        if args.suites:
            wanted = set()
            for s in args.suites:
                wanted.add(Path(s).name if "/" in s else s)
            suite_paths = [p for p in suite_paths if p.name in wanted]
    if args.only:
        rx = re.compile(args.only)
        suite_paths = [p for p in suite_paths if rx.search(p.name)]

    total_pass = 0
    total_fail = 0
    total_skip = 0
    failed_suites = []
    skipped_suites = []
    abnormal_suites = []
    executed = 0
    suite_total = 0

    if not args.no_unit:
        up, uf, ufailed = run_unit_tests()
        total_pass += up
        total_fail += uf
        failed_suites.extend(ufailed)

    for path in suite_paths:
        if not path.is_file():
            print_header(str(path.relative_to(ROOT)))
            print("  SKIP 套件文件不存在")
            print("PASS 0  FAIL 0  SKIP 1")
            suite_total += 1
            total_skip += 1
            skipped_suites.append("%s（文件不存在）" % path)
            continue
        name = path.name
        suite_total += 1
        if name in extra_skip:
            reason = extra_skip[name]
            print_header(str(path.relative_to(ROOT)))
            print("  SKIP %s" % reason)
            print("PASS 0  FAIL 0  SKIP 1")
            total_skip += 1
            skipped_suites.append("%s（%s）" % (path, reason))
            continue
        if name in ALWAYS_SKIP:
            reason = ALWAYS_SKIP[name]
            print_header(str(path.relative_to(ROOT)))
            print("  SKIP %s" % reason)
            print("PASS 0  FAIL 0  SKIP 1")
            total_skip += 1
            skipped_suites.append("%s（%s）" % (path, reason))
            continue
        if name == "verify_detection_transfer.py" and not os.environ.get(
                "UVCAT_RUN_DETECTION_TRANSFER"):
            reason = ("需要本机 MySQL detection 约 580 万行大库（设置 "
                      "UVCAT_RUN_DETECTION_TRANSFER=1 可强制运行）")
            print_header(str(path.relative_to(ROOT)))
            print("  SKIP %s" % reason)
            print("PASS 0  FAIL 0  SKIP 1")
            total_skip += 1
            skipped_suites.append("%s（%s）" % (path, reason))
            continue

        if name in SELF_SUITES:
            mode = "self"
        elif name in DIRECT_ENV_SUITES:
            mode = "direct"
        else:
            mode = "proxy"
        executed += 1
        res = run_suite(path, mode, args.timeout)
        p, f, k = res["p"], res["f"], res["k"]
        rc = res["rc"]
        skip_suite = res["suite_skip"] and p == 0
        if skip_suite:
            reason = ""
            for line in res["out"].splitlines():
                if line.startswith("SKIP "):
                    reason = line[5:].strip()
                    break
            skipped_suites.append("%s（%s）" % (path, reason or "未给出原因"))
            if k == 0:
                k = 1
            total_skip += k
            if rc != 0:
                # 套件级 SKIP 应退出 0；非 0 视为异常
                total_fail += 1
                failed_suites.append("%s（SKIP 但退出码 %s）" % (path, rc))
            continue
        fail_count = f
        if rc != 0 and fail_count == 0:
            fail_count = 1
        total_pass += p
        total_fail += fail_count
        total_skip += k
        if fail_count > 0 or rc != 0:
            failed_suites.append(str(path))
        if p == 0 and rc == 0:
            abnormal_suites.append(
                "%s（退出码 0 但 PASS 0，一条判据都没跑）" % path)
        if res["timed_out"]:
            failed_suites.append("%s（超时）" % path)

    print()
    print("==============================================")
    print(" %s: 套件 %d（执行 %d，跳过 %d）" % (
        args.title, suite_total, executed, len(skipped_suites)))
    print(" 汇总: PASS %d  FAIL %d  SKIP %d" % (
        total_pass, total_fail, total_skip))
    if skipped_suites:
        for item in skipped_suites:
            print(" 跳过：%s" % item)
        print(" 注意：SKIP 表示缺依赖/显式豁免，不代表通过")
    if abnormal_suites:
        print(" 异常套件（PASS 0 却退出 0，不能算通过）:")
        for item in abnormal_suites:
            print("   ✗ %s" % item)
    # 去重失败列表（超时可能重复加入）
    failed_unique = unique(failed_suites)
    if failed_unique:
        print(" 失败套件: %s" % " ".join(failed_unique))
        return 1
    if abnormal_suites:
        return 1
    print(" 全部通过")
    print("==============================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
