#!/usr/bin/env python3
"""SQL 片段库验收（/api/snippets 增 / 查 / 改 / 删 + 过滤 + 重启持久化）。

覆盖：
  1. 内置片段非空、字段完整、builtin=true；
  2. kind 过滤返回该类型 + all 通用片段；q 搜索 name/label/remarks/code；
     label 过滤；builtin 过滤；未知 id 404；
  3. 新建自定义片段（含中文 / 占位符）；同名同 kind 拒绝（duplicate），
     同名不同 kind 允许；查询单条 / 列表；
  4. 更新（局部字段保留其他字段）/ 改名冲突 / 未知 id / 内置只读(403)；
  5. 删除 / 重复删除 not_found / 内置只读；
  6. 参数类型与取值校验；
  7. 落盘 <data-dir>/snippets.json 0600、version=1、只存自定义、无 .tmp；
     重启后仍在；下一次 id 继续递增；UTF-8 原样保存；
  8. 坏 JSON：服务仍能启动、原文件备份为 .bad-<ts>、列表只剩内置。

只用标准库；不依赖数据库容器。
"""
import json
import os
import subprocess
import sys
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
STORE = DATA_DIR / "snippets.json"
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=30):
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8") \
        if payload is not None else None
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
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
    # 沿用当前服务进程的运行参数（ODBC / Oracle 客户端）
    try:
        pids = subprocess.run(["pgrep", "-x", "uvcat"], capture_output=True,
                              text=True).stdout.split()
        if pids:
            for item in open(f"/proc/{pids[0]}/environ", "rb").read().split(b"\0"):
                k, sep, v = item.partition(b"=")
                ks = k.decode(errors="replace")
                if sep and ks in ("ODBCSYSINI", "TNS_ADMIN",
                                  "MARIADB_PLUGIN_DIR"):
                    env[ks] = v.decode(errors="replace")
    except OSError:
        pass
    env.setdefault("MARIADB_PLUGIN_DIR",
                   str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin"))
    env.setdefault("ODBCSYSINI", "/home/zwy/.local/opt/odbc-client/etc-onlydrv")
    env.setdefault("TNS_ADMIN", "/home/zwy/.local/opt/oracle-client/etc-net")
    return env


def health_ok(timeout=5):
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


def start_server(wait=10):
    if managed_active():
        return bool(start_managed_server([], wait=wait)) and health_ok(wait)
    env = _server_env()
    subprocess.run(["pkill", "-x", "uvcat"], check=False)
    for _ in range(50):
        if not subprocess.run(["pgrep", "-x", "uvcat"],
                              capture_output=True).stdout.strip():
            break
        time.sleep(0.1)
    subprocess.run(["pkill", "-9", "-x", "uvcat"], check=False)
    time.sleep(0.2)
    subprocess.Popen(
        [str(BUILD / "uvcat"), "--data-dir", str(DATA_DIR)], cwd=str(BUILD),
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, env=env)
    return health_ok(wait)


def snippets_of(body):
    return body.get("snippets") or []


def find_snip(items, sid):
    for s in items:
        if s.get("id") == sid:
            return s
    return None


print("=" * 66)
print("SQL 片段库验收（/api/snippets）")
print("=" * 66)

DATA_DIR.mkdir(parents=True, exist_ok=True)
try:
    STORE.unlink()
except OSError:
    pass
if not start_server(12):
    print("无法启动 uvcat，放弃")
    print("PASS 0  FAIL 1")
    sys.exit(1)

# ---------- S1 内置片段 ----------
print("\n[S1] 内置片段与过滤")
st, raw, b = get("/api/snippets")
check("S1 列表 ok", st == 200 and b.get("ok") is True, raw[:160])
items = snippets_of(b)
check("S1 内置片段数量 >= 25", len(items) >= 25, str(len(items)))
check("S1 内置片段齐全且 builtin=true",
      all(s.get("builtin") is True and s.get("id", "").startswith("p-") and
          s.get("name") and s.get("code") and s.get("kind") and
          isinstance(s.get("placeholders"), list) for s in items))

st, raw, b = get("/api/snippets?builtin=false")
check("S1 初始无自定义片段", b.get("ok") is True and len(snippets_of(b)) == 0,
      raw[:160])
st, raw, b = get("/api/snippets?builtin=true")
check("S1 builtin=true 只回内置", len(snippets_of(b)) == len(items))

st, raw, b = get("/api/snippets?kind=mysql")
items_m = snippets_of(b)
check("S1 kind=mysql：全部为 mysql 或 all",
      b.get("ok") is True and items_m and
      all(s.get("kind") in ("mysql", "all") for s in items_m),
      str(sorted({s.get("kind") for s in items_m})))
ids_m = {s.get("id") for s in items_m}
check("S1 kind=mysql 含 mysql 片段不含 postgres",
      "p-mysql-select100" in ids_m and "p-mysql-upsert" in ids_m and
      "p-pg-select100" not in ids_m)

st, raw, b = get("/api/snippets?kind=postgres")
ids_p = {s.get("id") for s in snippets_of(b)}
check("S1 kind=postgres 只含 postgres/all",
      "p-pg-select100" in ids_p and "p-mysql-select100" not in ids_p and
      all(s.get("kind") in ("postgres", "all") for s in snippets_of(b)))

st, raw, b = get("/api/snippets?kind=postgresql")
check("S1 kind=postgresql 归一为 postgres",
      "p-pg-select100" in {s.get("id") for s in snippets_of(b)})

st, raw, b = get("/api/snippets?q=upsert")
items_q = snippets_of(b)
check("S1 q=upsert 命中片段且每个都包含关键字",
      len(items_q) >= 4 and
      all("upsert" in (s.get("name", "") + s.get("label", "") +
                       s.get("remarks", "") + s.get("code", "")).lower()
          for s in items_q), str(len(items_q)))

st, raw, b = get("/api/snippets?q=COUNT")
ids_c = {s.get("id") for s in snippets_of(b)}
check("S1 q 大小写不敏感命中 Count rows",
      "p-all-count" in ids_c, str(ids_c))

st, raw, b = get("/api/snippets?label=DDL")
items_l = snippets_of(b)
check("S1 label=DDL 全部匹配",
      items_l and all(s.get("label") == "DDL" for s in items_l),
      str(sorted({s.get("label") for s in items_l})))

st, raw, b = get("/api/snippets?q=zzz_no_such_xyz")
check("S1 q 无命中 → count=0", b.get("ok") is True and
      len(snippets_of(b)) == 0, raw[:160])

st, raw, b = get("/api/snippets?id=p-mysql-select100")
sn = b.get("snippet") or {}
check("S1 按 id 取内置片段",
      st == 200 and b.get("ok") is True and sn.get("builtin") is True and
      sn.get("name") == "Select first 100 rows" and
      "LIMIT 100" in sn.get("code", ""), raw[:200])
st, raw, b = get("/api/snippets?id=p-no-such")
check("S1 未知 id → 404", st == 404 and b.get("ok") is False, raw[:160])

# ---------- S2 新建 / 更新 / 校验 ----------
print("\n[S2] 新建与校验")
code1 = "SELECT * FROM t WHERE id = ?; -- 我的片段"
st, raw, b = post("/api/snippets", {
    "name": "My Query", "kind": "mysql", "label": "Team",
    "remarks": "我的备注", "code": code1, "placeholders": ["t", "id"],
})
check("S2 新建 s1 ok", st == 200 and b.get("ok") is True, raw[:200])
id1 = b.get("id")
s1 = b.get("snippet") or {}
check("S2 id 形如 sN 且字段完整",
      id1 and id1.startswith("s") and s1.get("name") == "My Query" and
      s1.get("kind") == "mysql" and s1.get("label") == "Team" and
      s1.get("remarks") == "我的备注" and s1.get("code") == code1 and
      s1.get("placeholders") == ["t", "id"] and s1.get("builtin") is False,
      raw[:240])

st, raw, b = post("/api/snippets", {
    "name": "My Query", "kind": "postgres", "code": "SELECT 1;"})
check("S2 同名不同 kind 允许", st == 200 and b.get("ok") is True, raw[:160])
id2 = b.get("id")

st, raw, b = post("/api/snippets", {
    "name": "My Query", "kind": "mysql", "code": "SELECT 2;"})
check("S2 同名同 kind → 400 duplicate",
      st == 400 and b.get("ok") is False and b.get("code") == "duplicate",
      raw[:200])

st, raw, b = get("/api/snippets?builtin=false")
check("S2 自定义列表 2 条", b.get("ok") is True and
      len(snippets_of(b)) == 2, raw[:200])
by_id = {s.get("id"): s for s in snippets_of(b)}
check("S2 默认 label=General",
      (by_id.get(id2) or {}).get("label") == "General",
      str((by_id.get(id2) or {}).get("label")))

st, raw, b = get("/api/snippets?q=" + urllib.parse.quote("我的"))
ids_zh = {s.get("id") for s in snippets_of(b)}
check("S2 中文检索 remarks/code 命中 s1", id1 in ids_zh and
      id2 not in ids_zh, str(ids_zh))
st, raw, b = get("/api/snippets?kind=mysql&builtin=false")
check("S2 kind 过滤排除 postgres 自定义",
      {s.get("id") for s in snippets_of(b)} == {id1}, raw[:200])
st, raw, b = get(f"/api/snippets?id={id1}")
check("S2 按 id 取自定义",
      st == 200 and (b.get("snippet") or {}).get("code") == code1, raw[:200])

# 局部更新（只改 remarks）
st, raw, b = post("/api/snippets", {"id": id1, "remarks": "新备注"})
check("S2 局部更新 remarks ok",
      st == 200 and b.get("ok") is True and
      (b.get("snippet") or {}).get("remarks") == "新备注", raw[:200])
st, raw, b = get(f"/api/snippets?id={id1}")
sn = b.get("snippet") or {}
check("S2 局部更新保留其他字段",
      sn.get("name") == "My Query" and sn.get("code") == code1 and
      sn.get("placeholders") == ["t", "id"] and sn.get("label") == "Team",
      str(sn)[:240])

# 更新 code + placeholders
st, raw, b = post("/api/snippets", {
    "id": id1, "code": "SELECT * FROM users WHERE id = ?;",
    "placeholders": ["users"]})
check("S2 更新 code 与 placeholders",
      st == 200 and (b.get("snippet") or {}).get("code") ==
      "SELECT * FROM users WHERE id = ?;" and
      (b.get("snippet") or {}).get("placeholders") == ["users"], raw[:200])

st, raw, b = post("/api/snippets", {"id": id1, "placeholders": ["missing"]})
check("S2 占位符不在 code 中 → 400",
      st == 400 and b.get("ok") is False, raw[:200])

st, raw, b = post("/api/snippets", {
    "name": "Other", "kind": "mysql", "code": "SELECT 1;"})
check("S2 新建 s3", st == 200 and b.get("ok") is True, raw[:160])
id3 = b.get("id")
st, raw, b = post("/api/snippets", {"id": id3, "name": "My Query"})
check("S2 改名冲突 → 400 duplicate",
      st == 400 and b.get("code") == "duplicate", raw[:160])
st, raw, b = get(f"/api/snippets?id={id3}")
check("S2 冲突后原片段不变",
      (b.get("snippet") or {}).get("name") == "Other", raw[:160])

st, raw, b = post("/api/snippets", {"id": "s99999", "name": "X", "code": "Y"})
check("S2 更新未知 id → 400 not_found",
      st == 400 and b.get("code") == "not_found", raw[:160])
st, raw, b = post("/api/snippets", {"id": "p-mysql-select100",
                                    "name": "Hack", "code": "DROP TABLE x;"})
check("S2 更新内置片段 → 400 readonly",
      st == 400 and b.get("code") == "readonly", raw[:160])

# 校验
st, raw, b = post("/api/snippets", "{bad json")
check("S2 坏 JSON → 400", st == 400, raw[:160])
st, raw, b = post("/api/snippets", [1, 2])
check("S2 非对象 JSON → 400", st == 400, raw[:160])
st, raw, b = post("/api/snippets", {"kind": "mysql", "code": "SELECT 1;"})
check("S2 缺 name → 400", st == 400 and b.get("ok") is False, raw[:160])
st, raw, b = post("/api/snippets", {"name": "   ", "kind": "mysql",
                                    "code": "SELECT 1;"})
check("S2 空白 name → 400", st == 400, raw[:160])
st, raw, b = post("/api/snippets", {"name": "K", "kind": "bogus",
                                    "code": "SELECT 1;"})
check("S2 未知 kind → 400", st == 400, raw[:160])
st, raw, b = post("/api/snippets", {"name": "K", "kind": "mysql",
                                    "code": ""})
check("S2 空 code → 400", st == 400, raw[:160])
st, raw, b = post("/api/snippets", {"name": "K", "kind": "mysql",
                                    "code": 123})
check("S2 code 非字符串 → 400", st == 400, raw[:160])
st, raw, b = post("/api/snippets", {"name": "K", "kind": "mysql",
                                    "code": "SELECT 1;", "placeholders": "x"})
check("S2 placeholders 非数组 → 400", st == 400, raw[:160])
st, raw, b = post("/api/snippets", {"name": "K", "kind": "mysql",
                                    "code": "SELECT 1;",
                                    "placeholders": [123]})
check("S2 placeholders 元素非字符串 → 400", st == 400, raw[:160])

# 删除
st, raw, b = post("/api/snippets/delete", {"id": "p-mysql-select100"})
check("S2 删除内置 → 400 readonly",
      st == 400 and b.get("code") == "readonly", raw[:160])
st, raw, b = post("/api/snippets/delete", {"id": id2})
check("S2 删除 s2 ok", st == 200 and b.get("ok") is True, raw[:160])
st, raw, b = get(f"/api/snippets?id={id2}")
check("S2 删除后按 id 取 → 404", st == 404, raw[:160])
st, raw, b = post("/api/snippets/delete", {"id": id2})
check("S2 重复删除 → 400 not_found",
      st == 400 and b.get("code") == "not_found", raw[:160])
st, raw, b = post("/api/snippets/delete", {})
check("S2 删除缺 id → 400", st == 400, raw[:160])

# ---------- S3 落盘 / 重启持久化 / 坏 JSON ----------
print("\n[S3] 落盘与重启持久化")
check("S3 snippets.json 存在", STORE.exists(), str(STORE))
if STORE.exists():
    mode = oct(STORE.stat().st_mode & 0o777)
    check("S3 文件权限 600", mode == "0o600", mode)
    check("S3 无 .tmp 残留", not Path(str(STORE) + ".tmp").exists())
    try:
        doc = json.loads(STORE.read_text(encoding="utf-8"))
    except Exception as e:
        doc = {}
        print(f"  读取失败: {e}")
    check("S3 version=1", doc.get("version") == 1, str(doc.get("version")))
    saved = doc.get("snippets") or []
    check("S3 文件里 2 条自定义",
          len(saved) == 2, str(len(saved)))
    check("S3 文件不包含内置片段",
          all(not s.get("builtin") for s in saved))
    check("S3 文件内容含中文原样（UTF-8）",
          any(s.get("remarks") == "新备注" for s in saved),
          str([s.get("remarks") for s in saved]))
    check("S3 文件含 id/name/kind/code/placeholders",
          all(all(k in s for k in ("id", "name", "kind", "label",
                                   "remarks", "code", "placeholders"))
              for s in saved))

if not start_server(12):
    check("S3 重启服务", False)
else:
    check("S3 重启服务", True)
    st, raw, b = get(f"/api/snippets?id={id1}")
    sn = b.get("snippet") or {}
    check("S3 重启后 s1 仍在且内容不变",
          st == 200 and sn.get("name") == "My Query" and
          sn.get("code") == "SELECT * FROM users WHERE id = ?;" and
          sn.get("placeholders") == ["users"], raw[:200])
    st, raw, b = get("/api/snippets?builtin=false")
    check("S3 重启后自定义 2 条", len(snippets_of(b)) == 2, raw[:160])
    st, raw, b = get("/api/snippets?kind=mysql&builtin=false")
    check("S3 重启后 kind 过滤仍正确",
          {s.get("id") for s in snippets_of(b)} == {id1, id3}, raw[:200])

    st, raw, b = post("/api/snippets", {
        "name": "UTF8 片段", "kind": "sqlite", "remarks": "中文说明",
        "code": "SELECT '你好' AS greeting;"})
    check("S3 重启后新建 id 继续递增且 UTF-8 正常",
          st == 200 and b.get("ok") is True and b.get("id") not in
          (id1, id3), raw[:200])
    id4 = b.get("id")
    st, raw, b = get(f"/api/snippets?id={id4}")
    check("S3 UTF-8 往返一致",
          (b.get("snippet") or {}).get("code") == "SELECT '你好' AS greeting;" and
          (b.get("snippet") or {}).get("remarks") == "中文说明", raw[:200])
    st, raw, b = post("/api/snippets/delete", {"id": id4})
    check("S3 清理 UTF8 片段", b.get("ok") is True, raw[:160])

    # 清理自定义片段，只留下一个干净的空文件状态
    for sid in (id1, id3):
        post("/api/snippets/delete", {"id": sid})

    # 坏 JSON：备份 + 按空列表启动
    backups_before = set(DATA_DIR.glob("snippets.json.bad-*"))
    STORE.write_text("{broken json", encoding="utf-8")
    if not start_server(12):
        check("S3 坏 JSON 后服务仍能启动", False)
    else:
        check("S3 坏 JSON 后服务仍能启动", True)
        st, raw, b = get("/api/snippets?builtin=false")
        check("S3 坏 JSON 后自定义列表为空",
              b.get("ok") is True and len(snippets_of(b)) == 0, raw[:160])
        st, raw, b = get("/api/snippets?builtin=true")
        check("S3 坏 JSON 后内置片段仍可用",
              b.get("ok") is True and len(snippets_of(b)) >= 25, raw[:120])
        backups_after = set(DATA_DIR.glob("snippets.json.bad-*"))
        check("S3 坏文件已备份为 .bad-<ts>",
              len(backups_after - backups_before) >= 1,
              str(sorted(p.name for p in backups_after - backups_before)))
        for p in backups_after - backups_before:
            try:
                p.unlink()
            except OSError:
                pass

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
