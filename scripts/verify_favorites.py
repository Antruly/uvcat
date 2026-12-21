#!/usr/bin/env python3
"""收藏夹验收（/api/favorites 增 / 查 / 删 + 重启持久化）。

覆盖：
  1. 加两条 → 列表 2 条，字段与 tags 原样返回；
  2. 落盘 <data-dir>/favorites.json，权限 0600，结构含 version / favorites，
     且**文件里没有任何口令字段**；
  3. 删除 1 条 → 列表 1 条，剩下的是没删的那条；
  4. 重启服务后仍在（1 条），id 不变；
  5. 参数校验：name 为空 / 未知 id 删除 → 4xx；
  6. 坏 JSON：服务仍能启动、原文件被改名备份、列表为空。

只用标准库；不依赖数据库容器。
"""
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
STORE = DATA_DIR / "favorites.json"
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=30):
    data = json.dumps(payload, ensure_ascii=False).encode() \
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


def delete(path):
    return _request(path, None, "DELETE")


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
    old = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = ":".join(libs + ([old] if old else []))
    env.setdefault("MARIADB_PLUGIN_DIR",
                   str(ROOT / "third_party/mysql-client/lib/libmariadb3/plugin"))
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


def start_server(wait=8):
    if managed_active():
        return bool(start_managed_server([], wait=wait)) and health_ok(wait)
    subprocess.run(["pkill", "-x", "uvcat"], check=False)
    time.sleep(0.8)
    subprocess.Popen(
        [str(BUILD / "uvcat"), "--data-dir", str(DATA_DIR)], cwd=str(BUILD),
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, env=_server_env())
    return health_ok(wait)


def tags_of(entry):
    return entry.get("tags") if entry else None


print("=" * 66)
print("收藏夹验收（/api/favorites）")
print("=" * 66)

if not health_ok(3):
    if not start_server(10):
        print("无法启动 uvcat，放弃")
        print("PASS 0  FAIL 1")
        sys.exit(1)

# 清空旧收藏（坏文件也一并清掉，保证从空开始）
DATA_DIR.mkdir(parents=True, exist_ok=True)
try:
    STORE.unlink()
except OSError:
    pass
if not start_server(10):
    print("清空收藏后重启失败")
    print("PASS 0  FAIL 1")
    sys.exit(1)

# ---------- F1 加两条 ----------
print("\n[F1] 新增两条")
status, raw, body = post("/api/favorites", {
    "name": "本地 MySQL", "kind": "mysql", "host": "127.0.0.1", "port": 3306,
    "user": "dev", "database": "uvcat_test", "tags": ["dev", "mysql"],
})
check("F1 第一条返回 ok", status == 200 and body.get("ok") is True, raw[:200])
id1 = body.get("id")

status, raw, body = post("/api/favorites", {
    "name": "PG 分析", "kind": "postgres", "host": "127.0.0.1", "port": 5432,
    "user": "dev", "database": "uvcat_pg", "tags": ["pg"],
})
check("F1 第二条返回 ok", status == 200 and body.get("ok") is True, raw[:200])
id2 = body.get("id")
check("F1 两条 id 不同", id1 and id2 and id1 != id2, f"{id1} vs {id2}")

# ---------- F2 列表 2 条 ----------
print("\n[F2] 列表")
status, raw, body = get("/api/favorites")
check("F2 列表返回 ok", body.get("ok") is True, raw[:200])
check("F2 列表 2 条", body.get("count") == 2 and
      len(body.get("favorites") or []) == 2, raw[:300])
by_id = {f.get("id"): f for f in (body.get("favorites") or [])}
f1 = by_id.get(id1)
check("F2 第一条字段完整",
      f1 and f1.get("name") == "本地 MySQL" and f1.get("kind") == "mysql"
      and f1.get("host") == "127.0.0.1" and f1.get("port") == 3306
      and f1.get("user") == "dev" and f1.get("database") == "uvcat_test",
      str(f1))
check("F2 tags 原样返回", tags_of(f1) == ["dev", "mysql"], str(tags_of(f1)))
check("F2 响应体不含口令字段",
      "password" not in raw and "passwd" not in raw, raw[:200])

# ---------- F3 落盘 ----------
print("\n[F3] 落盘")
check("F3 favorites.json 存在", STORE.exists(), str(STORE))
mode = oct(STORE.stat().st_mode & 0o777) if STORE.exists() else "n/a"
check("F3 文件权限 600", mode == "0o600", mode)
try:
    doc = json.loads(STORE.read_text())
except Exception as e:
    doc = {}
    print(f"  读取失败: {e}")
check("F3 version=1", doc.get("version") == 1, str(doc.get("version")))
saved = doc.get("favorites") or []
check("F3 文件里 2 条", len(saved) == 2, str(len(saved)))
flat = json.dumps(saved, ensure_ascii=False)
check("F3 文件里没有任何口令字段",
      "password" not in flat and "passwd" not in flat, flat[:200])

# ---------- F4 删除一条 ----------
print("\n[F4] 删除一条")
status, raw, body = delete(f"/api/favorites?id={id1}")
check("F4 删除返回 ok", status == 200 and body.get("ok") is True, raw[:200])
status, raw, body = get("/api/favorites")
check("F4 列表剩 1 条", body.get("count") == 1 and
      len(body.get("favorites") or []) == 1, raw[:300])
rest = (body.get("favorites") or [{}])[0]
check("F4 剩下的是没删的那条", rest.get("id") == id2, str(rest))

status, raw, body = delete("/api/favorites?id=no-such")
check("F4 删除未知 id 回 404", status == 404, f"status={status}")

# ---------- F5 校验 ----------
print("\n[F5] 参数校验")
status, raw, body = post("/api/favorites", {"kind": "mysql", "host": "h"})
check("F5 name 为空回 400", status == 400, f"status={status}")

# ---------- F6 重启后仍在 ----------
print("\n[F6] 重启后仍在")
check("F6 重启成功", start_server(10))
status, raw, body = get("/api/favorites")
check("F6 重启后仍是 1 条", body.get("count") == 1, raw[:300])
rest = (body.get("favorites") or [{}])[0]
check("F6 重启后 id 不变", rest.get("id") == id2, str(rest))
check("F6 重启后 tags 不变", tags_of(rest) == ["pg"], str(tags_of(rest)))

# ---------- F7 坏 JSON 容错 ----------
print("\n[F7] 坏 JSON 容错")
STORE.write_text("{oops")
bad_before = set(DATA_DIR.glob("favorites.json.bad-*"))
check("F7 服务带坏文件重启成功", start_server(10))
status, raw, body = get("/api/favorites")
check("F7 坏 JSON 后列表为空", body.get("ok") is True and
      body.get("favorites") == [], raw[:200])
new_backups = set(DATA_DIR.glob("favorites.json.bad-*")) - bad_before
check("F7 生成了 favorites.json.bad-<ts> 备份", len(new_backups) >= 1,
      str(sorted(p.name for p in new_backups)))
for p in new_backups:
    check(f"F7 备份内容与坏文件一致 ({p.name})",
          p.read_text().startswith("{oops"), p.read_text()[:20])

# 顺手清理：把坏文件备份删掉，避免污染后续套件
for p in new_backups:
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
