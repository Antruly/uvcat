#!/usr/bin/env python3
"""慢查询 Top-N 验收（`GET /api/admin/slow_queries`）。

覆盖：
  1. MySQL（performance_schema.events_statements_summary_by_digest）：
     - 先跑几条固定 SQL（带唯一标记的 `SLEEP` 与超长字面量），接口能查到
       对应 digest，`calls >= 1`，字段齐全且类型正确；
     - `total_ms` 按从大到小排序，`mean_ms ≈ total_ms / calls`；
     - `query_sample` 截断到 200 个字符（找那条超长 SQL 验证）；
     - `limit` 默认 10、上限 100，`limit=2` 最多回 2 条；
     - 参数校验：0 / 负数 / 非整数 / 超上限 / 未知连接 / 缺 connection_id
       一律 400，且响应里 `ok:false`。
  2. PostgreSQL（pg_stat_statements）：
     - 扩展未安装时断言 `ok:false` + `code:"unsupported"` + 错误串含
       `pg_stat_statements`，并给出开启方法（提示里必须出现 CREATE EXTENSION）；
     - 若环境里恰好装了扩展，则改断言正常返回并同样校验字段（明确打印
       「扩展已安装」而不是把未安装断言当通过）。
  3. 不支持的后端（SQLite，以及可达时的 MongoDB / Redis）：
     `ok:false` + `code:"unsupported"`，不拿空列表冒充成功。

MySQL 用 root 连接：performance_schema 的统计表默认不对普通用户开放
（本地 dev 用户实测 `SELECT command denied`），本套件断言的是「能读到统计」
这条主路径；用 dev 连接时接口会如实回 `ok:false + failed`，不会被当成空列表。

依赖与其它套件相同的容器：
  devdb-mysql     127.0.0.1:3306（root；普通用户读不到 performance_schema）
  devdb-postgres  127.0.0.1:5432（dev / uvcat_pg，未装 pg_stat_statements）
  uvcat-mongo     127.0.0.1:27017
  uvcat-redis     127.0.0.1:6379
只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
口令一律打印成 ***。
"""
from verify_creds import cred as _vc
import json
import os
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")

MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "root", "password": _vc("UVDB_MYSQL_ROOT_PASS"),
         "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432,
      "user": "dev", "password": _vc("UVCAT_PG_PASSWORD"),
      "database": "uvcat_pg"}
SQLITE_DB = "/tmp/uvcat_slow_test.db"
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_slow"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}

# 脚本生成的唯一标记：同一个容器的统计表是共享的，固定标记会累积 calls，
# 但仍然能断言 calls>=1；加时间戳只是让「这一轮」的条目更容易定位。
MARK_SLEEP = "uvslow_sleep"
MARK_LONG = "uvslow_long"

PASS, FAIL, SKIP = [], [], []
SECRETS = [MYSQL["password"], PG["password"]]


def mask(text):
    for s in SECRETS:
        text = str(text).replace(s, "***")
    return text


def _request(path, payload=None, method=None, timeout=120):
    data = (json.dumps(payload, ensure_ascii=False).encode("utf-8")
            if payload is not None else None)
    req = urllib.request.Request(
        API + path, data=data,
        headers={"Content-Type": "application/json; charset=utf-8"},
        method=method or ("POST" if data is not None else "GET"))
    status = 200
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read().decode("utf-8", "replace")
            status = r.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        status = e.code
    except Exception as e:
        return {"ok": False, "error": f"{type(e).__name__}: {e}"}, 0
    try:
        body = json.loads(raw)
    except json.JSONDecodeError:
        body = {"ok": False, "error": f"非 JSON 响应: {raw[:300]}", "_raw": raw}
    body["_status"] = status
    return body, raw


def get(path):
    return _request(path, None, "GET")[0]


def post(path, payload):
    return _request(path, payload, "POST")[0]


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def skip(name, reason):
    SKIP.append(name)
    print(f"  [SKIP] {name}  {reason}")


def preview(obj, n=800):
    return mask(json.dumps(obj, ensure_ascii=False)[:n])


def connect(spec):
    r = post("/api/connect", dict(spec))
    return r.get("connection_id") if r.get("ok") else None


def disconnect(cid):
    if cid:
        post("/api/disconnect", {"connection_id": cid})


def q(cid, sql, params=None):
    p = {"connection_id": cid, "sql": sql}
    if params is not None:
        p["params"] = params
    return post("/api/query", p)


def admin(cid, limit=None):
    path = f"/api/admin/slow_queries?connection_id={cid}"
    if limit is not None:
        path += f"&limit={limit}"
    return get(path)


def backends():
    r = get("/api/backends")
    return {b["kind"]: b["available"] for b in r.get("backends", [])}


def validate_items(prefix, body, limit):
    """公共字段断言；返回 statements 列表（失败时返回空）。"""
    items = body.get("statements")
    if not check(f"{prefix} statements 是数组", isinstance(items, list),
                 preview(body)):
        return []
    check(f"{prefix} 条数不超过 limit", len(items) <= limit,
          f"{len(items)} <= {limit}")
    check(f"{prefix} backend 字段正确",
          body.get("backend") in ("mysql", "mariadb", "postgres"),
          f"backend={body.get('backend')!r}")
    if not items:
        return items

    ok_fields = True
    ok_types = True
    for st in items:
        if not all(k in st for k in
                   ("digest", "total_ms", "calls", "mean_ms", "query_sample")):
            ok_fields = False
            break
        if (not isinstance(st.get("digest"), str) or
                not isinstance(st.get("query_sample"), str) or
                not isinstance(st.get("calls"), int) or
                isinstance(st.get("calls"), bool) or
                not isinstance(st.get("total_ms"), (int, float)) or
                isinstance(st.get("total_ms"), bool) or
                not isinstance(st.get("mean_ms"), (int, float)) or
                isinstance(st.get("mean_ms"), bool)):
            ok_types = False
            break
    check(f"{prefix} 每项字段齐全", ok_fields, preview(items[0]))
    check(f"{prefix} 字段类型正确", ok_types, preview(items[0]))

    totals = [st.get("total_ms") or 0 for st in items]
    check(f"{prefix} 按 total_ms 从大到小", totals == sorted(totals, reverse=True),
          str(totals[:6]))

    # mean_ms 与 total_ms / calls 对得上（浮点误差 1%，另加 0.01ms 余量）
    mismatch = []
    for st in items:
        calls = st.get("calls") or 0
        if calls <= 0:
            continue
        expect = st.get("total_ms", 0) / calls
        if abs(st.get("mean_ms", 0) - expect) > max(0.01, expect * 0.01):
            mismatch.append((st.get("mean_ms"), expect))
    check(f"{prefix} mean_ms ≈ total_ms / calls", not mismatch,
          str(mismatch[:3]))
    return items


def find_by_marker(items, marker):
    return next((st for st in items if marker in (st.get("query_sample") or "")),
                None)


# ======================================================================
# 1. MySQL
# ======================================================================
def mysql_connect(avail):
    if not avail.get("mysql"):
        skip("slow.mysql", "MySQL 后端未编译或不可用")
        return None
    candidates = []
    env_pw = os.environ.get("MYSQL_ROOT_PASSWORD")
    if env_pw:
        candidates.append(env_pw)
    candidates.append(MYSQL["password"])
    if "root" not in candidates:
        candidates.append("root")   # CI 的容器 root 口令
    for pw in candidates:
        cid = connect(dict(MYSQL, password=pw))
        if cid:
            # 确认真的能读 performance_schema；读不到就继续换口令 / 跳过。
            probe = q(cid, "SELECT COUNT(*) FROM "
                           "performance_schema.events_statements_summary_by_digest")
            if probe.get("ok") is True:
                return cid
            disconnect(cid)
    skip("slow.mysql", "MySQL root 不可用或读不到 performance_schema"
                       "（容器未起 / 口令不同）")
    return None


def test_mysql(avail):
    print("\n[MySQL / MariaDB] performance_schema")
    cid = mysql_connect(avail)
    if cid is None:
        return
    try:
        # 固定 SQL：带标记的 SLEEP，保证能排进 Top-N（容器里可能已有大量
        # 统计条目，太快的语句会被挤出去）。
        r = q(cid, f"SELECT SLEEP(0.3) AS {MARK_SLEEP}")
        if not check("mysql 固定 SQL 执行成功", r.get("ok") is True,
                     preview(r)):
            return
        # 超长字面量 + 一点延时：样本原文超过 200 字符，且总耗时不至于
        # 在 Top-N 里排到看不见。
        long_literal = MARK_LONG + "_" + ("x" * 260)
        long_sql = (f"SELECT '{long_literal}' AS uvslow_long_col, SLEEP(0.35)")
        check("mysql 超长 SQL 确实超过 200 字符", len(long_sql) > 200,
              f"len={len(long_sql)}")
        r = q(cid, long_sql)
        check("mysql 超长 SQL 执行成功", r.get("ok") is True, preview(r))

        body = admin(cid)
        if not check("mysql slow_queries.ok", body.get("ok") is True,
                     preview(body)):
            return
        check("mysql 默认 limit=10", body.get("limit") == 10,
              f"limit={body.get('limit')}")

        items = validate_items("mysql", body, 10)
        check("mysql 有记录（statements 非空）", len(items) >= 1,
              f"{len(items)} 条")

        # limit=100 时再找本轮标记，确保不是恰好被 Top-10 挤掉。
        wide = admin(cid, 100)
        wide_items = validate_items("mysql(limit=100)", wide, 100)
        sleep_item = find_by_marker(wide_items, MARK_SLEEP)
        check("mysql 查到 SLEEP 标记", sleep_item is not None,
              f"共 {len(wide_items)} 条")
        if sleep_item:
            check("mysql SLEEP 标记 calls>=1", sleep_item.get("calls", 0) >= 1,
                  f"calls={sleep_item.get('calls')}")
            check("mysql SLEEP 标记 digest 非空",
                  bool(sleep_item.get("digest")), preview(sleep_item))

        long_item = find_by_marker(wide_items, MARK_LONG)
        if long_item is None:
            # Top-100 里没有：此时不能断言截断，明确记为失败并给出定位线索。
            check("mysql 查到超长 SQL 标记", False,
                  "Top-100 中未出现；container 统计表可能被其他套件刷满")
        else:
            check("mysql 查到超长 SQL 标记", True, "")
            sample = long_item.get("query_sample") or ""
            check("mysql query_sample 截断到 <=200 字符", len(sample) <= 200,
                  f"len={len(sample)}")
            check("mysql query_sample 保留了标记前缀",
                  sample.startswith(f"SELECT '{MARK_LONG}"), sample[:40])

        # limit=2：最多两条，且仍是全局 Top-2
        small = admin(cid, 2)
        small_items = validate_items("mysql(limit=2)", small, 2)
        check("mysql limit=2 生效", len(small_items) <= 2,
              f"{len(small_items)} 条")
        if small_items and items:
            check("mysql limit=2 与默认结果的前缀一致",
                  [s.get("total_ms") for s in small_items] ==
                  [s.get("total_ms") for s in items[:len(small_items)]],
                  str([s.get("total_ms") for s in small_items]))

        # 参数校验：一律 400 + ok:false
        for label, qs in (
            ("limit=0", "&limit=0"),
            ("limit=101", "&limit=101"),
            ("limit=abc", "&limit=abc"),
            ("limit=-1", "&limit=-1"),
            ("limit=1.5", "&limit=1.5"),
        ):
            b = get(f"/api/admin/slow_queries?connection_id={cid}{qs}")
            check(f"mysql 参数校验 {label} -> 400",
                  b.get("_status") == 400 and b.get("ok") is False,
                  preview(b))
        b = get(f"/api/admin/slow_queries?connection_id=no-such-conn")
        check("mysql 未知连接 -> 400",
              b.get("_status") == 400 and b.get("ok") is False, preview(b))
        b = get("/api/admin/slow_queries")
        check("mysql 缺 connection_id -> 400",
              b.get("_status") == 400 and b.get("ok") is False, preview(b))

        # 普通用户读不到 performance_schema 时必须如实失败，不能回空列表
        dev = connect(dict(MYSQL, user="dev", password=_vc("UVCAT_MYSQL_PASSWORD")))
        if dev:
            try:
                b = admin(dev, 5)
                # 不同服务器权限模型不同：要么能读（ok:true），要么明确 failed。
                good = (b.get("ok") is True or
                        (b.get("ok") is False and b.get("code") == "failed"))
                check("mysql 受限用户：成功或明确 failed（不静默为空）", good,
                      preview(b))
                if b.get("ok") is True:
                    validate_items("mysql(dev)", b, 5)
            finally:
                disconnect(dev)
        else:
            skip("slow.mysql 受限用户", "dev 用户不可用")
    finally:
        disconnect(cid)


# ======================================================================
# 2. PostgreSQL
# ======================================================================
def test_pg(avail):
    print("\n[PostgreSQL] pg_stat_statements")
    if not avail.get("postgres"):
        skip("slow.postgres", "PostgreSQL 后端未编译或不可用")
        return
    cid = connect(PG)
    if cid is None:
        skip("slow.postgres", "PostgreSQL 容器不可用")
        return
    try:
        has_ext = False
        r = q(cid, "SELECT COUNT(*) FROM pg_extension "
                   "WHERE extname = 'pg_stat_statements'")
        if r.get("ok") and r.get("rows"):
            has_ext = r["rows"][0][0] not in ("0", "", None)

        body = admin(cid, 10)
        if not has_ext:
            if check("pg 未装扩展 -> ok:false", body.get("ok") is False,
                     preview(body)):
                check("pg 未装扩展 -> code=unsupported",
                      body.get("code") == "unsupported", preview(body))
                err = body.get("error") or ""
                check("pg 错误串含 pg_stat_statements",
                      "pg_stat_statements" in err, err[:200])
                check("pg 错误串给出开启方法",
                      "CREATE EXTENSION" in err and
                      "shared_preload_libraries" in err, err[:200])
        else:
            print("  [INFO] 该 PostgreSQL 已安装 pg_stat_statements，"
                  "改为校验正常返回")
            q(cid, "SELECT 1 AS uvslow_pg_probe")
            if check("pg 已装扩展 -> ok:true", body.get("ok") is True,
                     preview(body)):
                validate_items("pg", body, 10)

        # 参数校验在 PG 上同样生效（在进入后端分支之前就拒绝）
        b = get(f"/api/admin/slow_queries?connection_id={cid}&limit=0")
        check("pg 参数校验 limit=0 -> 400",
              b.get("_status") == 400 and b.get("ok") is False, preview(b))
    finally:
        disconnect(cid)


# ======================================================================
# 3. 不支持的后端
# ======================================================================
def test_unsupported(avail):
    print("\n[不支持的后端] 显式 unsupported")
    probes = [("sqlite", {"kind": "sqlite", "database": SQLITE_DB})]
    if avail.get("mongodb"):
        probes.append(("mongodb", MONGO))
    if avail.get("redis"):
        probes.append(("redis", REDIS))
    for label, spec in probes:
        cid = connect(spec)
        if cid is None:
            skip(f"slow.{label}", "后端容器/库不可用")
            continue
        try:
            b = admin(cid, 5)
            check(f"slow.{label} ok:false", b.get("ok") is False, preview(b))
            check(f"slow.{label} code=unsupported",
                  b.get("code") == "unsupported", preview(b))
            check(f"slow.{label} 错误非空",
                  bool(b.get("error")), preview(b))
            check(f"slow.{label} 不返回 statements",
                  "statements" not in b, preview(b))
        finally:
            disconnect(cid)


def main():
    print("=" * 70)
    print("慢查询 Top-N 验收（/api/admin/slow_queries）")
    print("=" * 70)

    avail = backends()
    test_mysql(avail)
    test_pg(avail)
    test_unsupported(avail)

    print("\n" + "=" * 70)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}  SKIP {len(SKIP)}")
    if FAIL:
        print("\n失败项:")
        for f in FAIL:
            print("  ✗", f)
    if SKIP:
        print("\n跳过项:")
        for s in SKIP:
            print("  -", s)
    print("=" * 70)
    sys.exit(1 if FAIL else 0)


if __name__ == "__main__":
    main()
