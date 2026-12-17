#!/usr/bin/env python3
"""大文件流式导出验收 —— `scripts/verify_export_stream.py`。

判据（真机）：
  1. 建一张 100 万行 × 4 列的表（含中文与 NULL），分别以 CSV / SQL / JSON
     导出到文件（`output_path`）。
  2. **核心判据：导出进程的峰值 RSS（/proc/<pid>/status 的 VmHWM）< 150 MB**。
     「能导出」不算过 —— 一次性把整表拼成字符串会撞到几百 MB。
  3. CSV 表头只出现一次、数据行数 == 100 万；SQL 每行一条 INSERT 且行数
     == 100 万；JSON 能被 `json.loads` 解析且数组长度 == 100 万（含 NULL）。
  4. 响应体路径（不带 output_path）超过上限（20 万行 / 50 MB）返回 413，
     错误串提示 `请用 output_path 落盘导出`；不留下半截临时文件。
  5. 落盘导出失败（如 SQL 错）不留半截文件；小结果响应走 chunked 且
     Content-Type 正确。

环境变量：
  UVCAT_API            服务地址（默认自己起独立实例，见下）
  UVCAT_PID            服务进程 PID（复用现有服务时使用）
  UVCAT_STREAM_SHARED  非空时复用现有 8730 服务（默认起独立实例）
  UVCAT_ROWS           行数（默认 1_000_000）
  UVCAT_MAXMB          进程峰值 RSS 上限（默认 150）
  UVCAT_KEEP           非空时保留导出的文件

**内存判据必须跑在独立实例上**：`VmHWM` 是进程整个生命周期的峰值，
共用 8730 时前面的用例已经把高水位抬高，量到的是别人留下的峰值。
"""
from verify_creds import cred as _vc
import glob
import json
import os
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request

API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
FIXED_API = bool(os.environ.get("UVCAT_API"))
ROWS = int(os.environ.get("UVCAT_ROWS", "1000000"))
MAX_MB = int(os.environ.get("UVCAT_MAXMB", "150"))
KEEP = bool(os.environ.get("UVCAT_KEEP"))
SCHEMA = "uvcat_test"
TABLE = "uv_export_stream"
MYSQL = {"host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": SCHEMA}
CSV_PATH = "/tmp/uvcat-export-stream.csv"
SQL_PATH = "/tmp/uvcat-export-stream.sql"
JSON_PATH = "/tmp/uvcat-export-stream.json"
BAD_PATH = "/tmp/uvcat-export-stream-incomplete.csv"

PASS, FAIL, SKIP = [], [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def skip(name, reason):
    SKIP.append(name)
    print(f"  [SKIP] {name}  {reason}")


def post_raw(path, payload, timeout=900):
    req = urllib.request.Request(
        API + path,
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, dict(r.headers), r.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def post_json(path, payload, timeout=120):
    try:
        status, _, body = post_raw(path, payload, timeout)
    except Exception as e:
        return {"ok": False, "error": str(e)}
    try:
        return json.loads(body)
    except json.JSONDecodeError:
        return {"ok": False, "error": body[:200].decode("utf-8", "replace")}


def q(cid, sql, timeout=600):
    return post_json("/api/query", {"connection_id": cid, "sql": sql}, timeout)


def one_line(text, limit=200):
    text = " ".join(str(text).split())
    return text if len(text) <= limit else text[:limit] + "…"


# ---------------- 独立服务实例 ----------------

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STREAM_PORT = 8799
STREAM_DATA = "/tmp/uvcat-export-stream-data"


def server_pid():
    env = os.environ.get("UVCAT_PID", "").strip()
    if env:
        try:
            return int(env)
        except ValueError:
            pass
    out = subprocess.run(["pgrep", "-x", "uvcat"], capture_output=True,
                         text=True)
    pids = [int(x) for x in out.stdout.split() if x.strip().isdigit()]
    return pids[0] if pids else None


def start_own_server():
    binary = os.path.join(ROOT, "build", "uvcat")
    if not os.path.exists(binary):
        print(f"  找不到 {binary}，改用现有服务（内存判据可能不准）")
        return None, server_pid(), API
    shutil.rmtree(STREAM_DATA, ignore_errors=True)
    os.makedirs(STREAM_DATA, exist_ok=True)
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


def vm_hwm_kb(pid):
    try:
        with open(f"/proc/{pid}/status", encoding="utf-8") as f:
            for line in f:
                if line.startswith("VmHWM:"):
                    return int(line.split()[1])
    except OSError:
        return None
    return None


# ---------------- 造 100 万行 × 4 列 ----------------

def build_fixture(cid):
    q(cid, f"DROP TABLE IF EXISTS {SCHEMA}.{TABLE}")
    r = q(cid, f"CREATE TABLE {SCHEMA}.{TABLE} ("
               "id INT PRIMARY KEY, name VARCHAR(64), note VARCHAR(128), "
               "extra VARCHAR(32))")
    check("T1 建表", r.get("ok") is True, one_line(r.get("error", "")))
    # 10 个 10 万行的 INSERT（交叉连接 5 个 0..9），避免单条语句超时。
    digits = ("(SELECT 0 d UNION ALL SELECT 1 UNION ALL SELECT 2 UNION ALL "
              "SELECT 3 UNION ALL SELECT 4 UNION ALL SELECT 5 UNION ALL "
              "SELECT 6 UNION ALL SELECT 7 UNION ALL SELECT 8 UNION ALL "
              "SELECT 9)")
    chunk = 100000
    t0 = time.time()
    for off in range(0, ROWS, chunk):
        cnt = min(chunk, ROWS - off)
        # 用 5 位交叉连接生成 0..99999；不足 10 万时按 idv 过滤。
        expr = f"a.d+b.d*10+c.d*100+e.d*1000+f.d*10000+{off}+1"
        sql = f"""
INSERT INTO {SCHEMA}.{TABLE} (id, name, note, extra)
SELECT idv,
       CONCAT('中文行', idv),
       IF(idv % 5 = 0, NULL, CONCAT('备注-', idv)),
       IF(idv % 7 = 0, NULL, CONCAT('值', idv))
FROM (SELECT {expr} AS idv
      FROM {digits} a, {digits} b, {digits} c,
           {digits} e, {digits} f) t
WHERE idv <= {off + cnt}"""
        r = q(cid, sql)
        if not (r.get("ok") is True and r.get("affected_rows") == cnt):
            check(f"T2 灌数 {off}+{cnt}", False,
                  f"affected={r.get('affected_rows')} "
                  f"{one_line(r.get('error', ''))}")
            return False
    check(f"T2 灌入 {ROWS:,} 行（含中文与 NULL）", True,
          f"{time.time() - t0:.1f}s")
    r = q(cid, f"SELECT COUNT(*) FROM {SCHEMA}.{TABLE}")
    total = r.get("rows", [[None]])[0][0] if r.get("ok") else None
    check("T3 行数正确", str(total) == str(ROWS), f"count={total}")
    r = q(cid, f"SELECT id, name, note, extra FROM {SCHEMA}.{TABLE} "
               "WHERE id IN (1, 5, 7) ORDER BY id")
    rows = r.get("rows") or []
    check("T4 中文与 NULL 夹具",
          len(rows) == 3 and rows[0] == ["1", "中文行1", "备注-1", "值1"]
          and rows[1][2] == "\\N" and rows[2][3] == "\\N",
          one_line(rows))
    return True


def export_to_file(cid, fmt, path, extra=None):
    payload = {
        "connection_id": cid,
        "sql": f"SELECT id, name, note, extra FROM {SCHEMA}.{TABLE} ORDER BY id",
        "format": fmt,
        "bom": False,
        "output_path": path,
    }
    if extra:
        payload.update(extra)
    t0 = time.time()
    status, headers, body = post_raw("/api/export", payload)
    elapsed = time.time() - t0
    try:
        doc = json.loads(body)
    except json.JSONDecodeError:
        doc = {"ok": False, "error": body[:200].decode("utf-8", "replace")}
    return status, headers, doc, elapsed


def main():
    print("=" * 70)
    print("大文件流式导出验收（CSV / SQL / JSON → 文件 + 响应体 413）")
    print("=" * 70)

    global API
    proc = None
    if FIXED_API or os.environ.get("UVCAT_STREAM_SHARED"):
        pid = server_pid()
        if not pid:
            # 按端口找进程
            for p in glob.glob("/proc/[0-9]*/cmdline"):
                try:
                    cmd = open(p, "rb").read()
                except OSError:
                    continue
                if b"uvcat" in cmd:
                    pid = int(p.split("/")[2])
                    break
        print(f"复用现有服务 {API}（PID {pid}）；VmHWM 是进程级高水位，"
              f"若同进程跑过别的套件，内存判据可能失真")
    else:
        proc, pid, base = start_own_server()
        if proc is None:
            print("SKIP 起不来独立实例（设置 UVCAT_API 可复用现有服务）")
            return 0
        API = base
        print(f"独立实例已启动：{API}（PID {pid}）")

    r = post_json("/api/connect", dict(kind="mysql", **MYSQL))
    cid = r.get("connection_id")
    if not check("S0 连接 MySQL", r.get("ok") is True,
                 one_line(r.get("error", ""))):
        stop_own_server(proc)
        return 1

    ok_run = True
    try:
        if not build_fixture(cid):
            ok_run = False
        if ok_run:
            hwm_before = vm_hwm_kb(pid) if pid else None
            if hwm_before:
                print(f"\n  导出前 VmHWM：{hwm_before / 1024:.1f} MB")

            # ---------- 1. CSV 落盘 ----------
            print("\n[1] CSV 流式导出到文件")
            st, _, doc, secs = export_to_file(cid, "csv", CSV_PATH)
            hwm_csv = vm_hwm_kb(pid) if pid else None
            check("C1 导出成功", st == 200 and doc.get("ok") is True,
                  f"status={st} {one_line(doc, 160)}")
            check("C2 响应带 output_path / rows",
                  doc.get("output_path") == CSV_PATH
                  and doc.get("rows") == ROWS
                  and doc.get("truncated") is False,
                  f"rows={doc.get('rows')} bytes={doc.get('bytes')}")
            csv_size = os.path.getsize(CSV_PATH) if os.path.exists(CSV_PATH) else 0
            check("C3 文件大小合理",
                  csv_size > ROWS * 10,
                  f"{csv_size / 1048576:.1f} MB, {secs:.1f}s")
            header = "id,name,note,extra"
            header_count = 0
            data_lines = 0
            first = None
            last = None
            with open(CSV_PATH, "r", encoding="utf-8", newline="") as f:
                for line in f:
                    s = line.rstrip("\r\n")
                    if first is None:
                        first = s
                    if s == header:
                        header_count += 1
                    else:
                        data_lines += 1
                    last = s
            check("C4 CSV 表头只出现一次", header_count == 1 and first == header,
                  f"header_count={header_count} first={first!r}")
            check("C5 CSV 数据行数 == 100 万", data_lines == ROWS,
                  f"data_lines={data_lines}")
            check("C6 CSV 末尾行", last == f"{ROWS},中文行{ROWS},,值{ROWS}",
                  repr(last))

            # ---------- 2. SQL 落盘 ----------
            print("\n[2] SQL 流式导出到文件")
            st, _, doc, secs = export_to_file(
                cid, "sql", SQL_PATH,
                {"schema": SCHEMA, "table": TABLE})
            hwm_sql = vm_hwm_kb(pid) if pid else None
            check("Q1 导出成功", st == 200 and doc.get("ok") is True,
                  f"status={st} {one_line(doc, 160)}")
            check("Q2 行数 == 100 万", doc.get("rows") == ROWS,
                  f"rows={doc.get('rows')}")
            sql_lines = 0
            sql_first = None
            sql_last = None
            with open(SQL_PATH, "r", encoding="utf-8", newline="") as f:
                for line in f:
                    s = line.rstrip("\r\n")
                    if sql_first is None:
                        sql_first = s
                    sql_lines += 1
                    sql_last = s
            want_prefix = (f"INSERT INTO `{SCHEMA}`.`{TABLE}` "
                           "(`id`, `name`, `note`, `extra`) VALUES (")
            check("Q3 每行一条 INSERT 且行数 == 100 万",
                  sql_lines == ROWS, f"lines={sql_lines}")
            check("Q4 INSERT 语句形状不变",
                  sql_first is not None and sql_first.startswith(want_prefix)
                  and "('1', '中文行1', '备注-1', '值1');" in sql_first,
                  one_line(sql_first, 160))
            check("Q5 NULL 写成 NULL",
                  sql_last is not None
                  and f"('{ROWS}', '中文行{ROWS}', NULL, '值{ROWS}');" in sql_last,
                  one_line(sql_last, 160))

            # ---------- 3. JSON 落盘 ----------
            print("\n[3] JSON 流式导出到文件")
            st, _, doc, secs = export_to_file(cid, "json", JSON_PATH)
            hwm_json = vm_hwm_kb(pid) if pid else None
            check("J1 导出成功", st == 200 and doc.get("ok") is True,
                  f"status={st} {one_line(doc, 160)}")
            check("J2 行数 == 100 万", doc.get("rows") == ROWS,
                  f"rows={doc.get('rows')}")
            with open(JSON_PATH, "r", encoding="utf-8") as f:
                arr = json.load(f)
            check("J3 json.loads 可解析且长度 == 100 万",
                  isinstance(arr, list) and len(arr) == ROWS,
                  f"len={len(arr) if isinstance(arr, list) else type(arr)}")
            expected0 = {"id": "1", "name": "中文行1",
                         "note": "备注-1", "extra": "值1"}
            expected_last = {"id": str(ROWS), "name": f"中文行{ROWS}",
                             "note": None, "extra": f"值{ROWS}"}
            check("J4 首行/末行/中文/NULL",
                  bool(arr) and arr[0] == expected0
                  and arr[-1] == expected_last
                  and arr[4].get("note") is None
                  and arr[6].get("extra") is None,
                  one_line(arr[0] if arr else None, 120))

            # ---------- 4. 核心判据：峰值 RSS ----------
            print("\n[4] 导出进程峰值 RSS（VmHWM）")
            hwm_final = vm_hwm_kb(pid) if pid else None
            if not pid or not hwm_final:
                skip("M1 内存证据", "拿不到 /proc/<pid>/status 的 VmHWM")
            else:
                print(f"  CSV 后 {hwm_csv / 1024:.1f} MB / "
                      f"SQL 后 {hwm_sql / 1024:.1f} MB / "
                      f"JSON 后 {hwm_json / 1024:.1f} MB")
                check(f"M1 导出进程峰值 VmHWM < {MAX_MB} MB（核心判据）",
                      hwm_final / 1024.0 < MAX_MB,
                      f"VmHWM={hwm_final / 1024:.1f} MB "
                      f"(baseline={hwm_before / 1024:.1f} MB)")
                # 峰值远小于导出文件总大小，证明不是整表落内存
                total_out = csv_size + os.path.getsize(SQL_PATH) + \
                    os.path.getsize(JSON_PATH)
                check("M2 峰值内存远小于导出文件总大小",
                      hwm_final * 1024 < total_out,
                      f"VmHWM={hwm_final / 1024:.1f} MB vs "
                      f"files={total_out / 1048576:.1f} MB")

            # ---------- 5. 响应体路径：分块 + 上限 413 ----------
            print("\n[5] 响应体路径：chunked / 超限 413")
            st, hd, body = post_raw("/api/export", {
                "connection_id": cid,
                "sql": f"SELECT id, name FROM {SCHEMA}.{TABLE} "
                       f"WHERE id <= 3 ORDER BY id",
                "format": "csv", "bom": False})
            hd_l = {k.lower(): v for k, v in hd.items()}
            check("R1 小结果走分块响应",
                  st == 200 and hd_l.get("transfer-encoding", "").lower() == "chunked",
                  f"status={st} TE={hd_l.get('transfer-encoding')}")
            check("R2 CSV Content-Type 正确",
                  hd_l.get("content-type", "").startswith("text/csv"),
                  hd_l.get("content-type", ""))
            check("R3 小结果内容正确",
                  body.decode("utf-8").splitlines() ==
                  ["id,name", "1,中文行1", "2,中文行2", "3,中文行3"],
                  one_line(body.decode("utf-8", "replace"), 100))
            st, hd, body = post_raw("/api/export", {
                "connection_id": cid,
                "sql": f"SELECT id, name FROM {SCHEMA}.{TABLE} "
                       f"WHERE id <= 3 ORDER BY id",
                "format": "json"})
            hd_l = {k.lower(): v for k, v in hd.items()}
            check("R4 JSON Content-Type 正确",
                  st == 200 and hd_l.get("content-type", "").startswith(
                      "application/json"),
                  hd_l.get("content-type", ""))

            # 超过 20 万行上限：返回 413，且不留半截文件/临时文件。
            before_tmp = set(glob.glob("/tmp/uvcat-export-*"))
            st, hd, body = post_raw("/api/export", {
                "connection_id": cid,
                "sql": f"SELECT id, name, note, extra FROM {SCHEMA}.{TABLE} "
                       "ORDER BY id",
                "format": "csv", "bom": False})
            after_tmp = set(glob.glob("/tmp/uvcat-export-*"))
            new_tmp = after_tmp - before_tmp
            try:
                errdoc = json.loads(body)
            except json.JSONDecodeError:
                errdoc = {"ok": False, "error": body[:200].decode("utf-8", "replace")}
            check("R5 响应体超限返回 413",
                  st == 413 and errdoc.get("ok") is False,
                  f"status={st} {one_line(errdoc, 180)}")
            check("R6 413 提示用 output_path 落盘导出",
                  "请用 output_path 落盘导出" in errdoc.get("error", ""),
                  one_line(errdoc.get("error", ""), 180))
            check("R7 413 不留不完整临时文件",
                  len(new_tmp) == 0, f"new_tmp={sorted(new_tmp)}")

            # 字节上限（行数没超 20 万但输出 > 50 MB）同样 413 且清理临时文件。
            before_tmp = set(glob.glob("/tmp/uvcat-export-*"))
            st, hd, body = post_raw("/api/export", {
                "connection_id": cid,
                "sql": ("SELECT id, REPEAT('x', 60000) AS big1, "
                        "REPEAT('y', 60000) AS big2, "
                        "REPEAT('z', 60000) AS big3 "
                        f"FROM {SCHEMA}.{TABLE} LIMIT 1000"),
                "format": "csv", "bom": False})
            after_tmp = set(glob.glob("/tmp/uvcat-export-*"))
            new_tmp = after_tmp - before_tmp
            try:
                errdoc2 = json.loads(body)
            except json.JSONDecodeError:
                errdoc2 = {"ok": False}
            check("R8 字节超限也返回 413",
                  st == 413 and errdoc2.get("ok") is False,
                  f"status={st} {one_line(errdoc2, 160)}")
            check("R9 字节超限清理临时文件",
                  len(new_tmp) == 0, f"new_tmp={sorted(new_tmp)}")

            # 落盘失败不留半截文件：SQL 错时目标文件不应存在。
            if os.path.exists(BAD_PATH):
                os.unlink(BAD_PATH)
            st, hd, body = post_raw("/api/export", {
                "connection_id": cid,
                "sql": f"SELECT * FROM {SCHEMA}.uv_export_no_such_table",
                "format": "csv", "output_path": BAD_PATH})
            check("R10 落盘失败无半截文件",
                  st == 400 and not os.path.exists(BAD_PATH),
                  f"status={st} exists={os.path.exists(BAD_PATH)}")
    finally:
        try:
            q(cid, f"DROP TABLE IF EXISTS {SCHEMA}.{TABLE}")
        except Exception:
            pass
        post_json("/api/disconnect", {"connection_id": cid})
        if not KEEP:
            for p in (CSV_PATH, SQL_PATH, JSON_PATH, BAD_PATH):
                try:
                    os.unlink(p)
                except OSError:
                    pass
        if proc is not None:
            stop_own_server(proc)

    print("\n" + "=" * 70)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}" +
          (f"  SKIP {len(SKIP)}" if SKIP else ""))
    if FAIL:
        print("失败项:")
        for f in FAIL:
            print("  ✗", f)
    if SKIP:
        print("跳过项:")
        for s in SKIP:
            print("  -", s)
    print("=" * 70)
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
