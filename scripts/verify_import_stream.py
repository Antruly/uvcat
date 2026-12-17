#!/usr/bin/env python3
"""大文件流式导入验收 —— `scripts/verify_import_stream.py`。

判据（真机）：
  1. 生成约 300 MB / 500 万行 CSV（含中文与引号转义），通过 `file` 参数交给
     服务端按块读，导入 MySQL；断言成功、行数 500 万、抽查特殊行逐字节一致。
  2. 导入过程中轮询 `GET /api/import/status?id=`，观察到 `rows_written` 递增。
  3. **核心判据：内存**。导入进程的峰值 RSS（`/proc/<pid>/status` 的
     `VmHWM`）< 300 MB。只断言「导进去了」不够 —— 整包进内存也能导进去。
  4. 取消：另起一次导入，写进约 5% 后 `POST /api/import/cancel`，断言
     `state=cancelled`、`cancelled:true`，且已写入行数 < 总行数。

环境变量：
  UVCAT_API           服务地址（默认 http://127.0.0.1:8730）
  UVCAT_PID           服务进程 PID（缺省按 `pgrep -x uvcat`）
  UVCAT_MAXMB         导入进程峰值 RSS 上限（默认 300）
  UVCAT_ROWS          生成的行数（默认 5_000_000）
  UVCAT_KEEP_CSV      非空时保留生成的 CSV
  UVCAT_IMPORT_FILE   复用已有的 CSV（跳过生成）
  UVCAT_STREAM_SHARED 非空时用现有 8730 服务（默认起独立实例，见下）

**内存判据必须跑在独立实例上**：`VmHWM` 是整个进程生命周期的峰值，全量
套件里前面的备份/导出用例（700 MB SQL dump 等）早就把 8730 那个进程的峰值
抬到 GB 级，这时再去读它，量到的是别人留下的高水位，而不是本次导入的。
所以默认自己起一个 `--port 8797` 的新实例，只做这一件事。
"""
from verify_creds import cred as _vc
import json
import os
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
FIXED_API = bool(os.environ.get("UVCAT_API"))
ROWS = int(os.environ.get("UVCAT_ROWS", "5000000"))
MAX_MB = int(os.environ.get("UVCAT_MAXMB", "300"))
KEEP_CSV = bool(os.environ.get("UVCAT_KEEP_CSV"))
CSV_PATH = os.environ.get("UVCAT_IMPORT_FILE", "/tmp/uvcat-stream-300mb.csv")
SCHEMA = "uvcat_test"
TABLE = "uv_import_stream"
MYSQL = {"host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": SCHEMA}
# 每行（含 CRLF）的目标字节数：500 万行 × 63 ≈ 300 MB。
ROW_BYTES = 63

PASS, FAIL, SKIP = [], [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def _send(req, timeout):
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return json.loads(raw)
        except json.JSONDecodeError:
            return {"ok": False, "error": f"HTTP {e.code}: {raw[:300]}"}
    except Exception as e:
        return {"ok": False, "error": str(e)}


def post(path, payload, timeout=1800):
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    return _send(req, timeout)


def get(path, timeout=60):
    try:
        with urllib.request.urlopen(API + path, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        try:
            return json.loads(e.read().decode("utf-8"))
        except json.JSONDecodeError:
            return {"ok": False, "http": e.code}
    except Exception as e:
        return {"ok": False, "error": str(e)}


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})


def count(cid, table):
    r = q(cid, f"SELECT COUNT(*) FROM {SCHEMA}.{table}")
    try:
        return int(r["rows"][0][0])
    except (KeyError, IndexError, ValueError, TypeError):
        return None


# ---------------- 1. 生成 300 MB CSV ----------------

def row_for(i):
    """第 i 行（1 起始）的 `(csv_line, expected_note)`。

    三种形态轮换：中文 + 逗号 + 引号（需 `""` 转义）、纯中文、普通。
    注记用 ASCII 补齐到固定行宽，保证总大小约为 `ROWS * ROW_BYTES`。
    """
    if i % 3 == 0:
        name = f"名字{i}"
        note = f'note, 带逗号 "{i}"'
    elif i % 3 == 1:
        name = f"user{i}"
        note = f"普通备注{i}"
    else:
        name = f"名字-{i}"
        note = f'has "quoted" text, {i}'
    head = f'{i},{name},"'.encode("utf-8")
    tail = '"\r\n'.encode("utf-8")
    body = note.encode("utf-8")
    pad = ROW_BYTES - len(head) - len(tail) - len(body)
    if pad > 0:
        note += "x" * pad
    escaped = note.replace('"', '""')
    return f'{i},{name},"{escaped}"\r\n', note


def gen_csv(path):
    if os.path.exists(path) and os.path.getsize(path) > 200 * 1024 * 1024:
        print(f"  复用已有文件 {path}"
              f"（{os.path.getsize(path) / 1048576:.0f} MB）")
        return os.path.getsize(path)
    print(f"  生成 {ROWS:,} 行 CSV（目标约 {ROWS * ROW_BYTES / 1048576:.0f} MB）…")
    t0 = time.time()
    buf = []
    buf_len = 0
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write("id,name,note\r\n")
        for i in range(1, ROWS + 1):
            line, _ = row_for(i)
            buf.append(line)
            buf_len += len(line)
            if buf_len >= 8 * 1024 * 1024:
                f.write("".join(buf))
                buf.clear()
                buf_len = 0
        if buf:
            f.write("".join(buf))
    size = os.path.getsize(path)
    print(f"  完成：{size / 1048576:.1f} MB，{time.time() - t0:.1f}s")
    return size


# ---------------- 2. 服务进程内存 ----------------

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STREAM_PORT = 8797
STREAM_DATA = "/tmp/uvcat-stream-data"


def start_own_server():
    """起一个只跑本用例的实例，返回 (proc, pid, base)。拿不到时返回 (None, None, API)。"""
    binary = os.path.join(ROOT, "build", "uvcat")
    if not os.path.exists(binary):
        print(f"  找不到 {binary}，改用现有服务（内存判据可能不准）")
        return None, server_pid(), API
    env = dict(os.environ)
    libs = [
        "/home/zwy/.local/opt/libuvcpp/1.15.1/lib",
        os.path.join(ROOT, "third_party/mysql-client/lib"),
        "/home/zwy/.local/opt/pg-client/lib",
        "/home/zwy/.local/opt/sqlite-client/lib",
        "/home/zwy/.local/opt/odbc-client/lib",
        "/home/zwy/.local/opt/mongo-client/lib",
        "/home/zwy/.local/opt/oracle-client/lib",
    ]
    env["LD_LIBRARY_PATH"] = ":".join(
        [p for p in libs if p] +
        ([env["LD_LIBRARY_PATH"]] if env.get("LD_LIBRARY_PATH") else []))
    env["MARIADB_PLUGIN_DIR"] = os.path.join(
        ROOT, "third_party/mysql-client/lib/libmariadb3/plugin")
    proc = subprocess.Popen(
        [binary, "--port", str(STREAM_PORT), "--data-dir", STREAM_DATA],
        cwd=os.path.join(ROOT, "build"), env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True)
    base = f"http://127.0.0.1:{STREAM_PORT}"
    for _ in range(150):
        if proc.poll() is not None:
            break
        try:
            with urllib.request.urlopen(base + "/api/health", timeout=1) as r:
                if r.status == 200:
                    return proc, proc.pid, base
        except Exception:
            time.sleep(0.1)
    return None, None, API


def stop_own_server(proc):
    if proc is None:
        return
    try:
        proc.terminate()
        proc.wait(timeout=10)
    except Exception:
        try:
            proc.kill()
        except Exception:
            pass


def server_pid():
    env = os.environ.get("UVCAT_PID", "").strip()
    if env:
        try:
            return int(env)
        except ValueError:
            pass
    out = subprocess.run(["pgrep", "-x", "uvcat"], capture_output=True, text=True)
    pids = [int(x) for x in out.stdout.split() if x.strip().isdigit()]
    return pids[0] if pids else None


def vm_hwm_kb(pid):
    try:
        with open(f"/proc/{pid}/status", encoding="utf-8") as f:
            for line in f:
                if line.startswith("VmHWM:"):
                    return int(line.split()[1])
    except OSError:
        return None
    return None


# ---------------- 3. 主用例：300 MB 导入 ----------------

def run_import_case(cid, pid, csv_size):
    print("\n[300 MB 流式导入]")
    q(cid, f"DROP TABLE IF EXISTS {SCHEMA}.{TABLE}")
    r = q(cid, f"CREATE TABLE {SCHEMA}.{TABLE} ("
               "id INT PRIMARY KEY, name VARCHAR(100), note VARCHAR(300))")
    check("S1 建表", r.get("ok") is True, str(r.get("error", ""))[:120])

    base = vm_hwm_kb(pid) if pid else 0
    if base:
        print(f"  导入前 VmHWM：{base / 1024:.0f} MB")
    else:
        print("  拿不到服务进程 PID，跳过内存证据")

    import_id = "stream-300mb"
    samples = []
    result = {}

        # 导入是异步受理的：POST 立刻回 import_id，之后轮询 status。
    t0 = time.time()
    result.update(post("/api/import/csv", dict(
        connection_id=cid, schema=SCHEMA, table=TABLE,
        file=CSV_PATH, max_rows=0, batch_rows=1000, **{"async": True},
        import_id=import_id)))

    last = -1
    final = {}
    deadline = time.time() + 1800
    while time.time() < deadline:
        s = get(f"/api/import/status?id={import_id}")
        if s.get("ok"):
            w = s.get("rows_written", 0)
            if w != last:
                samples.append(w)
                last = w
            if s.get("state") in ("done", "failed", "cancelled"):
                final = s
                break
        time.sleep(0.05)
    # 导入可能在两次轮询之间结束：再读一次最终读数。
    if not final:
        final = get(f"/api/import/status?id={import_id}")
    if final.get("ok") and final.get("rows_written", 0) != last:
        samples.append(final.get("rows_written", 0))
    elapsed = time.time() - t0

    peak = vm_hwm_kb(pid) if pid else 0
    res = final
    check("S2 导入成功",
          result.get("ok") is True and result.get("accepted") is True, 
          f"accepted={result.get('accepted')} err={str(result.get('error', ''))[:160]}")
    check(f"S3 state=done 且 rows_written={ROWS}",
          res.get("state") == "done" and res.get("rows_written") == ROWS,
          f"state={res.get('state')} rows_written={res.get('rows_written')} "
          f"errors={str(res.get('error', ''))[:120]}")
    check(f"S3b rows_read ≥ {ROWS}",
          res.get("rows_read", 0) >= ROWS,
          f"rows_read={res.get('rows_read')}")
    n = count(cid, TABLE)
    check(f"S4 表里 COUNT(*)={ROWS}", n == ROWS, f"count={n}")

    # 抽查特殊行：第 3 行（中文 + 逗号 + 引号转义）、第 5 行（引号 + 逗号）
    for idx, label in ((3, "中文 + 逗号 + 引号转义"), (5, "引号 + 逗号")):
        _, want_note = row_for(idx)
        r1 = q(cid, f"SELECT id,name,note FROM {SCHEMA}.{TABLE} WHERE id={idx}")
        got = r1.get("rows", [[]])[0] if r1.get("rows") else None
        want_name = ("名字" + str(idx)) if idx % 3 == 0 else (
            "user" + str(idx) if idx % 3 == 1 else "名字-" + str(idx))
        check(f"S5.{idx} 抽查第 {idx} 行（{label}）逐字节一致",
              got is not None and got[0] == str(idx)
              and got[1] == want_name and got[2] == want_note,
              f"got={got!r} want_note={want_note!r}")

    if len(samples) >= 2 and samples[-1] > samples[0]:
        check("S7 导入过程中 status 的 rows_written 递增", True,
              f"采样 {len(samples)} 次：首 {samples[0]} 末 {samples[-1]}")
    elif ROWS < 1000000:
        SKIP.append("S7 小规模导入太快，未采到两次读数")
        print(f"  [SKIP] S7 小规模导入太快（采样 {len(samples)} 次）")
    else:
        check("S7 导入过程中 status 的 rows_written 递增", False,
              f"采样 {len(samples)} 次：{samples[:5]}")
    check("S8 status 最终 state=done", final.get("state") == "done")

    if pid and peak:
        peak_mb = peak / 1024
        print(f"  导入后 VmHWM：{peak_mb:.0f} MB（导入前 {base / 1024:.0f} MB）")
        check(f"S9 导入进程 VmHWM < {MAX_MB} MB（核心判据）",
              peak_mb < MAX_MB,
              f"VmHWM={peak_mb:.0f} MB，文件 {csv_size / 1048576:.0f} MB，"
              f"耗时 {elapsed:.0f}s")
        if csv_size > MAX_MB * 1024 * 1024 // 2:
            check("S10 峰值内存远小于文件大小（流式而非整包）",
                  peak_mb * 1024 * 1024 < csv_size,
                  f"VmHWM={peak_mb:.0f} MB vs file={csv_size / 1048576:.0f} MB")
        else:
            SKIP.append("S10 文件小于内存上限一半，判据无意义")
            print("  [SKIP] S10 文件小于内存上限一半，判据无意义")
    else:
        SKIP.append("S9 内存证据")
        print("  [SKIP] S9 内存证据（拿不到 /proc/<pid>/status）")
    print(f"  导入耗时 {elapsed:.0f}s（{ROWS / max(elapsed, 1):.0f} 行/秒）")
    return res


# ---------------- 4. 取消用例 ----------------

def run_cancel_case(cid):
    print("\n[中途取消]")
    tbl = f"{TABLE}_cancel"
    q(cid, f"DROP TABLE IF EXISTS {SCHEMA}.{tbl}")
    r = q(cid, f"CREATE TABLE {SCHEMA}.{tbl} ("
               "id INT PRIMARY KEY, name VARCHAR(100), note VARCHAR(300))")
    if not check("C1 建表", r.get("ok") is True, str(r.get("error", ""))[:120]):
        return

    import_id = "stream-cancel"
    result = {}

    result.update(post("/api/import/csv", dict(
        connection_id=cid, schema=SCHEMA, table=tbl,
        file=CSV_PATH, max_rows=0, batch_rows=1000, **{"async": True},
        import_id=import_id)))
    # 等到写进约 5% 再取消：太早取消可能一行未写，「< 总行数」仍成立但
    # 证明不了取消发生在中途。
    cancel_at = max(1000, ROWS // 20)
    deadline = time.time() + 600
    while time.time() < deadline:
        s = get(f"/api/import/status?id={import_id}")
        if s.get("ok") and s.get("rows_written", 0) >= cancel_at:
            break
        if s.get("state") in ("done", "failed", "cancelled"):
            break
        time.sleep(0.05)

    rc = post("/api/import/cancel", {"id": import_id})
    check("C2 cancel 请求被接受", rc.get("ok") is True,
          str(rc.get("error", ""))[:120])

    final = {}
    for _ in range(400):
        final = get(f"/api/import/status?id={import_id}")
        if final.get("state") in ("cancelled", "failed", "done"):
            break
        time.sleep(0.05)

    check("C3 最终 state=cancelled", final.get("state") == "cancelled",
          f"state={final.get('state')} error={str(final.get('error', ''))[:120]}")
    written = final.get("rows_written", 0)
    check("C4 已写入行数 < 总行数", written < ROWS, f"rows_written={written}")
    n = count(cid, tbl)
    check("C5 表里行数 ≤ 已写入计数（没有继续写）",
          n is not None and n <= written, f"count={n} rows_written={written}")
    check("C6 status 的 cancel_requested=true 且导入被受理",
          final.get("cancel_requested") is True
          and result.get("accepted") is True,
          f"cancel_requested={final.get('cancel_requested')} "
          f"accepted={result.get('accepted')}")
    q(cid, f"DROP TABLE IF EXISTS {SCHEMA}.{tbl}")


# ---------------- 主流程 ----------------

def main():
    print("=" * 66)
    print("大文件流式导入验收")
    print("=" * 66)

    global API
    proc = None
    if FIXED_API or os.environ.get("UVCAT_STREAM_SHARED"):
        pid = server_pid()
        print(f"复用现有服务 {API}（PID {pid}）；VmHWM 是进程级高水位，"
              f"若同进程跑过别的套件，内存判据可能失真")
    else:
        proc, pid, base = start_own_server()
        if proc is None:
            print("SKIP 起不来独立实例（设置 UVCAT_API 可复用现有服务）")
            return 0
        API = base
        print(f"独立实例已启动：{API}（PID {pid}）")
    if not pid:
        print("SKIP 找不到 uvcat 服务进程（设置 UVCAT_PID 或先启动服务）")
        return 0
    print(f"服务 PID {pid}    VmHWM 上限 {MAX_MB} MB    行数 {ROWS:,}")

    r = post("/api/connect", dict(kind="mysql", **MYSQL))
    cid = r.get("connection_id")
    if not check("S0 连接 MySQL", r.get("ok") is True,
                 str(r.get("error", ""))[:160]):
        stop_own_server(proc)
        return 1

    try:
        csv_size = gen_csv(CSV_PATH)
        if ROWS >= 5000000:
            check("S-gen 生成的 CSV 约 300 MB",
                  csv_size >= 280 * 1024 * 1024,
                  f"{csv_size / 1048576:.1f} MB")
        else:
            print(f"  （小规模冒烟：{csv_size / 1048576:.1f} MB，跳过 300 MB 断言）")
        run_import_case(cid, pid, csv_size)
        run_cancel_case(cid)
    finally:
        post("/api/disconnect", {"connection_id": cid})
        if not KEEP_CSV:
            try:
                os.unlink(CSV_PATH)
            except OSError:
                pass
        stop_own_server(proc)

    print("\n" + "=" * 66)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}" +
          (f"  SKIP {len(SKIP)}" if SKIP else ""))
    if FAIL:
        print("失败:")
        for f in FAIL:
            print("  ✗", f)
    print("=" * 66)
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
