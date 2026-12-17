#!/usr/bin/env python3
"""uvcat 备份 API 验收（F 类）

本套件自带数据与清理：开跑先 DROP + CREATE 自己用的三张表，判据只针对
这三张表（白名单）。`uvcat_test` 里被别的套件写脏、多出陌生表时，备份
产物里会多出东西——这里只提示并跳过，绝不因此抛异常或把陌生表算进判据。
"""
from verify_creds import cred as _vc
import atexit, gzip, json, os, re, shutil, subprocess, sys
import urllib.error, urllib.request
from pathlib import Path

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
ROOT = Path(__file__).resolve().parent.parent
BASE = str(ROOT / "data" / "test-backup")
VERIFY = str(ROOT / "build" / "uvcat-verify")
LEGACY = str(ROOT / "tests" / "fixtures" / "compat" / "legacy_mysql.nb3")
SCHEMA = "uvcat_test"

# 本套件自己建、自己断言的表。别的套件留下的表一律不参与判据。
USERS, ORDERS, TMP = "uv_backup_users", "uv_backup_orders", "uv_backup_tmp"
OWN = {USERS, ORDERS, TMP}
DIRTY = "uv_dirty_probe"          # 脏表场景用的无关表
# 探针子进程用：避免「自己跑自己」无限递归。
SKIP_PROBE_ENV = "UVCAT_BACKUP_SKIP_DIRTY_PROBE"

CONN, PASS, FAIL = None, [], []


def post(path, payload):
    req = urllib.request.Request(
        API + path,
        # ensure_ascii=False：SQL 里的中文字面量要按 UTF-8 发出去。服务端
        # 的 JSON 解析只认字符串里的字面量，转成 \uXXXX 会被当成普通文本。
        data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json; charset=utf-8"},
        method="POST")
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return json.loads(r.read())
    except urllib.error.HTTPError as e:
        # 有些失败路径带 4xx 状态码（如读取不存在的备份），响应体仍是 JSON。
        body = e.read().decode("utf-8", "replace")
        try:
            return json.loads(body)
        except json.JSONDecodeError:
            return {"ok": False, "error": f"HTTP {e.code}: {body[:200]}"}
    except (urllib.error.URLError, OSError) as e:
        return {"ok": False, "error": str(e)}


def q(sql):
    return post("/api/query", {"connection_id": CONN, "sql": sql})


def check(name, cond, detail=""):
    cond = bool(cond)
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))
    return cond


def finish():
    print("\n" + "=" * 66)
    print(f"PASS {len(PASS)}  FAIL {len(FAIL)}")
    if FAIL:
        print("失败:")
        for f in FAIL:
            print("  ✗", f)
    print("=" * 66)
    sys.exit(1 if FAIL else 0)


def note_unknown(kind, unknown):
    """陌生表只提示一次，绝不参与断言、不抛异常。"""
    if unknown:
        print(f"  [INFO] {kind}里有 {len(unknown)} 张非本套件的表，已跳过："
              f"{', '.join(sorted(unknown))}")


def drop_own_tables():
    """清掉本套件在 uvcat_test 里留下的表（含脏表探针）。

    `uvcat_test` 是多个套件共用的库：本套件建的表跑完必须消失，否则会改
    变 `verify_search` 等套件的判据（比如按列名搜 email 会多命中几列）。
    """
    for t in (DIRTY, ORDERS, TMP, USERS):
        q(f"DROP TABLE IF EXISTS `{t}`")


# 正常退出、异常退出（含 finish() 的 sys.exit）都清一遍；DROP IF EXISTS 幂等。
atexit.register(drop_own_tables)


print("=" * 66)
print("uvcat 备份 API 验收")
print("=" * 66)

r = post("/api/connect", {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
                          "user": "dev", "password": _vc("UVCAT_MYSQL_PASSWORD"),
                          "database": SCHEMA})
CONN = r.get("connection_id")
if not check("连接", r.get("ok") is True and bool(CONN),
             f"{CONN} {r.get('error', '')}".strip()):
    finish()

# ---------- 自带数据：先清掉自己的表，再建 ----------
print("\n[F] 准备本套件的表")
setup = [
    (f"DROP TABLE IF EXISTS `{ORDERS}`", "清理旧表 uv_backup_orders"),
    (f"DROP TABLE IF EXISTS `{USERS}`", "清理旧表 uv_backup_users"),
    (f"DROP TABLE IF EXISTS `{TMP}`", "清理旧表 uv_backup_tmp"),
    (f"""CREATE TABLE `{USERS}` (
  `id` int unsigned NOT NULL AUTO_INCREMENT,
  `name` varchar(64) NOT NULL,
  `email` varchar(128) DEFAULT NULL,
  `age` tinyint unsigned DEFAULT NULL,
  `balance` decimal(12,2) NOT NULL DEFAULT '0.00',
  `bio` text,
  `avatar` blob,
  `is_active` tinyint(1) NOT NULL DEFAULT '1',
  `created_at` datetime NOT NULL DEFAULT CURRENT_TIMESTAMP,
  `updated_at` timestamp NULL DEFAULT NULL ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (`id`),
  UNIQUE KEY `uk_email` (`email`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4""", f"建表 {USERS}"),
    (f"""CREATE TABLE `{ORDERS}` (
  `id` bigint unsigned NOT NULL AUTO_INCREMENT,
  `user_id` int unsigned NOT NULL,
  `amount` decimal(12,2) NOT NULL,
  `status` enum('pending','paid','shipped','cancelled') NOT NULL DEFAULT 'pending',
  `note` varchar(255) DEFAULT NULL,
  `created_at` datetime NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (`id`),
  KEY `idx_user` (`user_id`),
  CONSTRAINT `fk_uv_backup_orders_user` FOREIGN KEY (`user_id`)
    REFERENCES `{USERS}` (`id`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4""", f"建表 {ORDERS}"),
    (f"""CREATE TABLE `{TMP}` (
  `id` int NOT NULL,
  `v` varchar(10) DEFAULT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4""", f"建表 {TMP}"),
    (f"""INSERT INTO `{USERS}`
  (`id`,`name`,`email`,`age`,`balance`,`bio`,`avatar`,`is_active`)
VALUES
  (1,'张三','zhang@example.com',45,1500.50,'第一个用户',NULL,1),
  (2,'李四',NULL,30,220.00,NULL,NULL,1),
  (3,'王五','wang@example.com',25,0.00,'无邮箱',NULL,0)""",
     "写入测试数据 users"),
    (f"""INSERT INTO `{ORDERS}`
  (`id`,`user_id`,`amount`,`status`,`note`)
VALUES
  (4,1,99.90,'paid','首单'),
  (5,1,250.00,'pending',NULL),
  (6,2,15.50,'shipped','加急')""", "写入测试数据 orders"),
]
setup_ok = True
for sql, label in setup:
    rr = q(sql)
    if not check(f"准备 {label}", rr.get("ok") is True, str(rr.get("error", ""))[:160]):
        setup_ok = False
if not setup_ok:
    finish()

print("\n[F] 备份")
shutil.rmtree(BASE, ignore_errors=True)

r = post("/api/backup/schema", {
    "connection_id": CONN, "schema": SCHEMA, "output_dir": BASE})
backup_ok = check("F1 备份 schema", r.get("ok") is True,
                  f"tables={r.get('tables')} rows={r.get('rows')} "
                  f"{r.get('error', '')}".strip())
check("F1 字节数有效", r.get("bytes", 0) > 0, f"{r.get('bytes')} 字节")
check("F1 无警告", r.get("warnings") == [], str(r.get("warnings")))

# 产物检查（只查本套件自己的表）
check("F1 manifest.json", os.path.exists(f"{BASE}/manifest.json"))
check("F1 结构文件", os.path.exists(f"{BASE}/schema/{USERS}.sql"))
check("F1 数据文件", os.path.exists(f"{BASE}/data/{USERS}.tsv.gz"))

if not backup_ok:
    note_unknown("备份", set())
else:
    mf = {}
    try:
        mf = json.load(open(f"{BASE}/manifest.json", encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as e:
        check("F1 读取 manifest", False, str(e))
    check("F1 manifest 格式", mf.get("format") == "uvcat-backup"
          and mf.get("version") == 1)
    names = {t.get("name") for t in mf.get("tables", []) if isinstance(t, dict)}
    note_unknown("备份产物", names - OWN)
    check("F1 表清单（白名单）", OWN <= names, str(sorted(names & OWN)))

# 数据内容校验
lines = []
try:
    with gzip.open(f"{BASE}/data/{USERS}.tsv.gz", "rt", encoding="utf-8") as f:
        lines = f.read().splitlines()
except (OSError, EOFError, UnicodeDecodeError) as e:
    check("F1 读取数据文件", False, str(e))
if lines:
    check("F1 数据行数", len(lines) == 4, f"{len(lines)-1} 行数据")
    check("F1 表头正确", lines[0].split("\t")[1] == "name")
    check("F1 中文完整", "张三" in lines[1], lines[1][:40])
    check("F1 NULL 标记", "\\N" in lines[2], lines[2][:40])

# 结构内容
try:
    ddl = open(f"{BASE}/schema/{USERS}.sql", encoding="utf-8").read()
except OSError as e:
    ddl = ""
    check("F1 读取结构文件", False, str(e))
check("F2 结构完整", "CREATE TABLE" in ddl and "AUTO_INCREMENT" in ddl)

print("\n[F] SQL 导出")
sql_out = str(ROOT / "data" / "test-dump.sql")
r = post("/api/backup/dump_sql", {
    "connection_id": CONN, "schema": SCHEMA, "output_file": sql_out})
check("F3 SQL 导出", r.get("ok") is True and r.get("tables", 0) >= len(OWN),
      f"tables={r.get('tables')} rows={r.get('rows')}")
try:
    txt = open(sql_out, encoding="utf-8").read()
except OSError as e:
    txt = ""
    check("F3 读取导出文件", False, str(e))
found = set(re.findall(r"CREATE TABLE `([^`]+)`", txt))
note_unknown("SQL 导出", found - OWN)
check("F3 含 CREATE TABLE（本套件三张表）", OWN <= found,
      str(sorted(found & OWN)))
check("F3 含 INSERT", sum(txt.count(f"INSERT INTO `{t}`") for t in OWN) >= 6)
check("F3 中文正确", "张三" in txt)

print("\n[F] uvb 兼容读取")
r = post("/api/backup/uvb/read", {"path": "/tmp/nonexistent.nb3"})
check("F4 uvb 明确标记读取失败", r.get("ok") is False and "error" in r,
      "不存在的文件不会假装成功")

if not os.path.exists(VERIFY):
    print(f"\n[F] 命令行校验：缺少 {VERIFY}，先 cmake --build build")
    check("F5 uvcat-verify 可执行", False, VERIFY)
else:
    print("\n[F] 命令行校验 uvcat-verify")

    def run_verify(args, timeout=60):
        p = subprocess.run([VERIFY] + args, capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=timeout)
        return p.returncode, p.stdout, p.stderr

    OUT_UVB = str(ROOT / "data" / "test-cli.uvb")
    if os.path.exists(OUT_UVB):
        os.remove(OUT_UVB)
    r = post("/api/backup/uvb/write", {
        "connection_id": CONN, "schema": SCHEMA, "output_path": OUT_UVB})
    check("F5 生成待校验 uvb", r.get("ok") is True, f"objects={r.get('objects')}")

    rc, out, err = run_verify([OUT_UVB, "--json"])
    cli = json.loads(out) if out.strip() else {}
    check("F5 退出码 0", rc == 0, f"rc={rc} stderr={err.strip()[:120]}")
    check("F5 JSON ok", cli.get("ok") is True, str(cli)[:160])
    check("F5 格式 uvb", cli.get("format") == "uvb", str(cli.get("format")))
    check("F5 objects 与服务端一致",
          cli.get("objects") == r.get("objects"),
          f"cli={cli.get('objects')} server={r.get('objects')}")
    check("F5 bytes 与文件大小一致",
          cli.get("bytes") == os.path.getsize(OUT_UVB),
          f"cli={cli.get('bytes')} file={os.path.getsize(OUT_UVB)}")
    check("F5 条目全部 ok",
          cli.get("entries") and all(e["ok"] for e in cli["entries"]),
          f"{len(cli.get('entries', []))} 条目")
    check("F5 默认模式不报 compat", "compat" not in cli, str(cli.get("compat")))

    # 对象清单只针对本套件自己的数据表；索引/视图/例程以及别的套件留下的
    # 表都在白名单外，提示后跳过，不参与判据。`Table` 类型里还可能夹着别的
    # 套件的表，所以这里按类型+名字取交集。
    rd = post("/api/backup/uvb/read", {"path": OUT_UVB})
    uvb_tables = {o.get("name") for o in rd.get("objects", [])
                  if o.get("type") == "Table"}
    note_unknown("uvb 产物", uvb_tables - OWN)
    check("F5 uvb 含本套件三张表", rd.get("ok") is True and OWN <= uvb_tables,
          str(sorted(uvb_tables & OWN)))
    # 读回自己表的行数：users=3、orders=3（脏表不该混进来）
    r = post("/api/backup/uvb/data", {"path": OUT_UVB, "name": USERS})
    check("F5 uvb 读回 users 数据",
          r.get("ok") is True and len(r.get("rows", [])) == 3,
          f"{len(r.get('rows', []))} 行 {r.get('error', '')}".strip())
    check("F5 uvb 读回中文",
          r.get("ok") is True and any("张三" in row for row in r.get("rows", [])))

    # --deep：逐对象、逐数据分片
    rc, out, err = run_verify([OUT_UVB, "--json", "--deep"])
    deep = json.loads(out) if out.strip() else {}
    check("F5 --deep 退出码 0", rc == 0, f"rc={rc} stderr={err.strip()[:120]}")
    data_entries = [e for e in deep.get("entries", []) if e.get("kind") == "data"]
    check("F5 --deep 覆盖到数据分片", len(data_entries) >= 1, f"{len(data_entries)} 段")
    check("F5 --deep 数据分片全 ok", all(e["ok"] for e in data_entries))

    # 不存在的文件 / 用法错误：退出码 2
    rc, out, err = run_verify([str(ROOT / "data" / "no-such-file.uvb"), "--json"])
    check("F5 文件打不开退出码 2", rc == 2, f"rc={rc}")
    rc, out, err = run_verify([])
    check("F5 缺参数退出码 2", rc == 2, f"rc={rc}")
    rc, out, err = run_verify([OUT_UVB, "--no-such-flag"])
    check("F5 未知选项退出码 2", rc == 2, f"rc={rc}")

    # 改坏末尾一个字节：退出码 1，结果里能指出损坏位置
    BAD = str(ROOT / "data" / "test-cli-bad.uvb")
    shutil.copyfile(OUT_UVB, BAD)
    size = os.path.getsize(BAD)
    with open(BAD, "r+b") as f:
        f.seek(size - 1)
        old = f.read(1)
        f.seek(size - 1)
        f.write(bytes([old[0] ^ 0xFF]))
    rc, out, err = run_verify([BAD, "--json"])
    bad = json.loads(out) if out.strip() else {}
    check("F5 改坏末尾退出码 1", rc == 1, f"rc={rc}")
    check("F5 改坏末尾 JSON ok=false", bad.get("ok") is False, str(bad)[:160])
    check("F5 指出损坏条目",
          any(not e["ok"] for e in bad.get("entries", [])),
          str([e.get("error") for e in bad.get("entries", []) if not e["ok"]])[:200])

    # 改坏一段数据：--json 能指出第几个对象、哪一段。
    # 优先挑本套件自己的分片，这样断言不受库里其它表影响；只有一张自己的
    # 数据表都没找到时才退回第一段。
    import tarfile
    data_path, data_owner = None, None
    with tarfile.open(OUT_UVB) as t:
        members = {m.name: m for m in t.getmembers()}
        tmeta = json.loads(t.extractfile("meta.json").read())
        for want_own in (True, False):
            for o in tmeta["Objects"]:
                if want_own and o["Name"] not in OWN:
                    continue
                mfname = o["Metadata"]["Filename"]
                if mfname not in members:
                    continue
                om = json.loads(gzip.decompress(t.extractfile(mfname).read()))
                for d in om.get("Data", []):
                    if d["Filename"] in members:
                        data_path, data_owner = members[d["Filename"]], o["Name"]
                        break
                if data_path is not None:
                    break
            if data_path is not None:
                break
    if data_path is not None:
        BADD = str(ROOT / "data" / "test-cli-bad-data.uvb")
        shutil.copyfile(OUT_UVB, BADD)
        with open(BADD, "r+b") as f:
            off = data_path.offset_data + data_path.size // 2
            f.seek(off)
            b = f.read(1)
            f.seek(off)
            f.write(bytes([b[0] ^ 0xFF]))
        rc, out, err = run_verify([BADD, "--json"])
        bad2 = json.loads(out) if out.strip() else {}
        offenders = [e for e in bad2.get("entries", []) if not e["ok"]]
        check("F5 改坏数据退出码 1", rc == 1, f"rc={rc}")
        # 优先选本套件自己的分片，断言不受库里其它表影响；只有一张自己的
        # 数据表都没找到时才退回第一段，并且仍然只要求能定位到改坏的位置。
        check("F5 指出具体对象与分段",
              bool(offenders) and offenders[0].get("object") == data_owner
              and offenders[0].get("segment") == data_path.name,
              str(offenders[:1])[:240])
        check("F5 错误串含对象序号",
              bool(offenders) and "第 " in offenders[0].get("error", "")
              and data_path.name in offenders[0].get("error", ""),
              str(offenders[:1])[:240])
    else:
        check("F5 找到数据分片", False, "备份里没有 .data.*.sql.gz")

    # 现成的 .nb3 样本：退出码 0，format=uvb、compat=nb3
    rc, out, err = run_verify([LEGACY, "--json"])
    nb3 = json.loads(out) if out.strip() else {}
    check("F6 兼容 .nb3 退出码 0", rc == 0, f"rc={rc} stderr={err.strip()[:120]}")
    check("F6 format=uvb", nb3.get("format") == "uvb", str(nb3.get("format")))
    check("F6 compat=nb3", nb3.get("compat") == "nb3", str(nb3.get("compat")))
    check("F6 对象数", nb3.get("objects") == 4, str(nb3.get("objects")))
    rc, out, err = run_verify([LEGACY, "--json", "--deep"])
    check("F6 .nb3 深度校验退出码 0", rc == 0, f"rc={rc}")


def dirty_probe():
    """脏表回归：塞一张无关表，再完整跑一遍本套件，必须仍然全绿。"""
    print("\n[F] 脏表不干扰（uv_dirty_probe）")
    ok = True
    try:
        rr = q(f"DROP TABLE IF EXISTS `{DIRTY}`")
        rr = q(f"CREATE TABLE `{DIRTY}` (`id` INT PRIMARY KEY, "
               f"`v` VARCHAR(64))")
        ok = check("D1 脏表已建", rr.get("ok") is True, str(rr.get("error", ""))[:160])
        rr = q(f"INSERT INTO `{DIRTY}` VALUES (1,'别的套件留下的')")
        ok = check("D2 脏表有数据", rr.get("ok") is True,
                   str(rr.get("error", ""))[:160]) and ok
        if not ok:
            return

        env = dict(os.environ)
        env[SKIP_PROBE_ENV] = "1"
        p = subprocess.run(
            [sys.executable, str(Path(__file__).resolve())],
            capture_output=True, text=True, encoding="utf-8", errors="replace",
            env=env, timeout=300)
        pairs = re.findall(r"^PASS (\d+)\s+FAIL (\d+)", p.stdout, re.M)
        child_pass, child_fail = (map(int, pairs[-1]) if pairs else (0, 0))
        summary = f"rc={p.returncode} PASS {child_pass} FAIL {child_fail}"
        if p.returncode != 0:
            # 子进程把失败项压到末尾，单独带出来便于定位。
            bad = [ln.strip() for ln in p.stdout.splitlines()
                   if "[FAIL]" in ln or ln.strip().startswith("✗")]
            summary += "；" + " / ".join(bad[:3])
        check("D3 脏表存在时仍然全绿",
              p.returncode == 0 and child_fail == 0
              and "[FAIL]" not in p.stdout and child_pass > 0, summary)
    finally:
        q(f"DROP TABLE IF EXISTS `{DIRTY}`")
        leftover = q(f"SELECT COUNT(*) FROM information_schema.TABLES "
                     f"WHERE TABLE_SCHEMA='{SCHEMA}' AND TABLE_NAME='{DIRTY}'")
        rows = leftover.get("rows") or []
        check("D4 脏表已清理", leftover.get("ok") is True and rows and rows[0][0] == "0",
              str(leftover.get("error", ""))[:160])


if os.environ.get(SKIP_PROBE_ENV) != "1":
    dirty_probe()

finish()
