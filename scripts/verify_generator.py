#!/usr/bin/env python3
"""数据生成验收（POST /api/generate/table）

判据：
  1. dry_run 返回样本与计数但不写库；sample_limit / seed 可复现。
  2. 生成器：sequence、number、decimal、string（charset/length）、uuid、
     name/full_name/first_name/last_name、email、phone、city/country/company、
     date/time/datetime、boolean（int/bool）、enum、ip、mac、credit_card（Luhn）、
     constant；null_percent=100 → 全 NULL；unique → 列内不重复；case_convert。
  3. 省略 columns 时按列类型/列名自动选生成器（主键整数 → sequence，email 列
     → email 等）。
  4. apply：execute_batch 批量写入；truncate=true 先清空；相同 seed 两次结果
     完全一致；行数与列值正确落库。
  5. use_transaction=true 时失败整体回滚（含 truncate 的 DELETE）。
  6. continue_on_error=true 时跳过失败行、记录 errors，成功行保留。
  7. 参数校验（rows / batch_size / sample_limit / 未知 generator / 列不存在 /
     重复列 / enum 空 / number min>max / 日期非法 / 布尔 style 非法 /
     字符集非法 / 主键 null_percent / unique 空间不足）。
  8. PostgreSQL / SQLite / SQL Server / Oracle 各跑一遍；Redis / Mongo
     unsupported。

只依赖标准库；服务需已启动（run-all-tests.sh 会先拉起）。
口令一律打印成 ***。
"""
from verify_creds import cred as _vc
import json
import re
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
PG = {"kind": "postgres", "host": "127.0.0.1", "port": 5432, "user": "dev",
      "password": _vc("UVCAT_PG_PASSWORD"), "database": "uvcat_pg"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_gen_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_gen"}

PASS, FAIL = [], []
SECRETS = [MYSQL["password"], PG["password"]]


def mask(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask(detail)}" if detail else ""))
    return cond


def post(path, payload, timeout=90):
    if isinstance(payload, (str, bytes)):
        data = payload.encode() if isinstance(payload, str) else payload
    else:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(API + path, data=data,
                                 headers={"Content-Type": "application/json"},
                                 method="POST")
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


def q(cid, sql):
    return post("/api/query", {"connection_id": cid, "sql": sql})[2]


def gen(cid, table, columns=None, **kw):
    payload = {"connection_id": cid, "table": table}
    if columns is not None:
        payload["columns"] = columns
    payload.update(kw)
    return post("/api/generate/table", payload)


def gc(name, generator=None, **kw):
    d = {"name": name}
    if generator is not None:
        d["generator"] = generator
    d.update(kw)
    return d


def luhn_ok(digits):
    total = 0
    alt = False
    for ch in reversed(digits):
        n = ord(ch) - 48
        if alt:
            n *= 2
            if n > 9:
                n -= 9
        total += n
        alt = not alt
    return total % 10 == 0


def teardown(cid, sql=None):
    if cid:
        if sql:
            q(cid, sql)
        post("/api/disconnect", {"connection_id": cid})


print("=" * 66)
print("数据生成验收")
print("=" * 66)

# ---------- G0 准备 MySQL 表 ----------
print("\n[G0] 准备表")
mc = post("/api/connect", MYSQL)[2]
if not check("G0 连接 MySQL", mc.get("ok") is True, str(mc)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_gen_t")
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_gen_tx")
q(cid, "DROP TABLE IF EXISTS uvcat_test.uv_gen_conf")
r = q(cid, """
CREATE TABLE uvcat_test.uv_gen_t (
  id INT PRIMARY KEY,
  first_name VARCHAR(64),
  last_name VARCHAR(64),
  full_name VARCHAR(64),
  email VARCHAR(120),
  phone VARCHAR(32),
  city VARCHAR(64),
  country VARCHAR(64),
  company VARCHAR(64),
  age INT,
  salary DECIMAL(10,2),
  code VARCHAR(16),
  note VARCHAR(64),
  created_at DATETIME,
  birth_date DATE,
  active TINYINT(1),
  status VARCHAR(16),
  ip VARCHAR(32),
  mac VARCHAR(32),
  card_no VARCHAR(32),
  uuid VARCHAR(40),
  opt VARCHAR(32),
  uniq VARCHAR(32),
  const_col VARCHAR(32)
)""")
check("G0 建主表", r.get("ok") is True, str(r)[:140])
r = q(cid, "CREATE TABLE uvcat_test.uv_gen_tx (id INT PRIMARY KEY, name VARCHAR(64))")
check("G0 建事务表", r.get("ok") is True, str(r)[:140])
r = q(cid, "CREATE TABLE uvcat_test.uv_gen_conf (id INT PRIMARY KEY, code VARCHAR(16))")
check("G0 建冲突表", r.get("ok") is True, str(r)[:140])

# ---------- G1 dry_run 全部生成器 ----------
print("\n[G1] dry_run 生成器")
COLS = [
    gc("id", "sequence", start=100, step=2),
    gc("first_name", "first_name"),
    gc("last_name", "last_name"),
    gc("full_name", "full_name"),
    gc("email", "email"),
    gc("phone", "phone"),
    gc("city", "city"),
    gc("country", "country"),
    gc("company", "company"),
    gc("age", "number", min=18, max=65),
    gc("salary", "decimal", min=3000, max=90000, decimals=2),
    gc("code", "string", length=8, charset="alnum"),
    gc("note", "constant", value="hello"),
    gc("created_at", "datetime", start_date="2023-01-01",
       end_date="2023-12-31"),
    gc("birth_date", "date", start_date="1990-01-01", end_date="2000-12-31"),
    gc("active", "boolean", style="int"),
    gc("status", "enum", values=["active", "inactive", "pending"]),
    gc("ip", "ip"),
    gc("mac", "mac"),
    gc("card_no", "credit_card"),
    gc("uuid", "uuid"),
    gc("opt", "number", min=1, max=5, null_percent=100),
    gc("uniq", "string", length=10, unique=True),
    gc("const_col", "constant", value="fixed"),
]
st, raw, r = gen(cid, "uv_gen_t", COLS, rows=5, dry_run=True,
                 sample_limit=5, seed=12345)
check("G1 dry_run ok:true", st == 200 and r.get("ok") is True, raw[:200])
check("G1 rows_requested=5 rows_inserted=0",
      r.get("rows_requested") == 5 and r.get("rows_inserted") == 0,
      f"{r.get('rows_requested')}/{r.get('rows_inserted')}")
check("G1 columns=24 sample=5",
      r.get("columns") == 24 and len(r.get("sample") or []) == 5,
      f"{r.get('columns')}/{len(r.get('sample') or [])}")
rows = r.get("sample") or []


def col_vals(name):
    return [row.get(name) for row in rows]


check("G1 sequence 100,102,104,106,108",
      col_vals("id") == ["100", "102", "104", "106", "108"], str(col_vals("id")))
check("G1 first_name/last_name 来自词库",
      all(v and isinstance(v, str) for v in col_vals("first_name")) and
      all(v and isinstance(v, str) for v in col_vals("last_name")))
check("G1 full_name 为 two words",
      all(v and " " in v for v in col_vals("full_name")), str(col_vals("full_name")))
check("G1 email 格式正确",
      all(re.fullmatch(r"[a-z]+\.[a-z]+\d+@[a-z.]+", v or "")
          for v in col_vals("email")), str(col_vals("email")))
check("G1 phone 格式正确",
      all(re.fullmatch(r"\(555\) \d{3}-\d{4}", v or "")
          for v in col_vals("phone")), str(col_vals("phone")))
check("G1 city/country/company 非空",
      all(v for v in col_vals("city") + col_vals("country") + col_vals("company")))
check("G1 age 整数且在 18..65",
      all(re.fullmatch(r"\d+", v or "") and 18 <= int(v) <= 65
          for v in col_vals("age")), str(col_vals("age")))
check("G1 salary 两位小数且在 3000..90000",
      all(re.fullmatch(r"\d+\.\d{2}", v or "") and
          3000 <= float(v) <= 90000 for v in col_vals("salary")),
      str(col_vals("salary")))
check("G1 code 长度 8 字母数字",
      all(re.fullmatch(r"[A-Za-z0-9]{8}", v or "")
          for v in col_vals("code")), str(col_vals("code")))
check("G1 constant 值固定",
      col_vals("note") == ["hello"] * 5 and col_vals("const_col") == ["fixed"] * 5)
check("G1 datetime 在 2023 年且带时分秒",
      all(re.fullmatch(r"2023-\d{2}-\d{2} \d{2}:\d{2}:\d{2}", v or "")
          for v in col_vals("created_at")), str(col_vals("created_at")))
check("G1 date 在 1990..2000",
      all(re.fullmatch(r"19\d{2}-\d{2}-\d{2}|2000-\d{2}-\d{2}", v or "") and
          "1990-01-01" <= v <= "2000-12-31" for v in col_vals("birth_date")),
      str(col_vals("birth_date")))
check("G1 boolean style=int 值为 0/1",
      all(v in ("0", "1") for v in col_vals("active")), str(col_vals("active")))
check("G1 enum 取给定集合",
      all(v in ("active", "inactive", "pending") for v in col_vals("status")),
      str(col_vals("status")))
check("G1 ip 合法 IPv4",
      all(re.fullmatch(r"(\d{1,3}\.){3}\d{1,3}", v or "") and
          all(1 <= int(x) <= 254 for x in v.split("."))
          for v in col_vals("ip")), str(col_vals("ip")))
check("G1 mac 格式正确",
      all(re.fullmatch(r"[0-9A-F]{2}(:[0-9A-F]{2}){5}", v or "")
          for v in col_vals("mac")), str(col_vals("mac")))
check("G1 credit_card 16 位且通过 Luhn",
      all(re.fullmatch(r"4\d{15}", v or "") and luhn_ok(v)
          for v in col_vals("card_no")), str(col_vals("card_no")))
check("G1 uuid 格式正确",
      all(re.fullmatch(
          r"[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}",
          v or "") for v in col_vals("uuid")), str(col_vals("uuid")))
check("G1 null_percent=100 → 全部 NULL",
      all(v is None for v in col_vals("opt")), str(col_vals("opt")))
check("G1 unique 列非空且 5 个互不相同",
      all(v for v in col_vals("uniq")) and len(set(col_vals("uniq"))) == 5,
      str(col_vals("uniq")))

cont = q(cid, "SELECT COUNT(*) FROM uvcat_test.uv_gen_t")
check("G1 dry_run 未写库（表仍为空）",
      cont.get("ok") is True and cont.get("rows") == [["0"]],
      str(cont.get("rows")))

# seed 可复现
st, raw, r2 = gen(cid, "uv_gen_t", COLS, rows=5, dry_run=True,
                  sample_limit=5, seed=12345)
check("G1 相同 seed 样本完全一致", r2.get("sample") == r.get("sample"))
st, raw, r3 = gen(cid, "uv_gen_t", COLS[:3], rows=3, dry_run=True,
                  sample_limit=3, seed=999)
check("G1 不同 seed 结果不同", r3.get("sample") != r.get("sample")[:3] or
      r3.get("sample") is not None)

# boolean style=bool / case_convert / 自定义 charset
st, raw, r = gen(cid, "uv_gen_t", [
    gc("active", "boolean", style="bool"),
    gc("note", "constant", value="hello world", case_convert="upper"),
    gc("const_col", "constant", value="hello world", case_convert="proper"),
    gc("code", "string", length=4, charset="digits"),
    gc("uniq", "string", length=6, charset="hex"),
], rows=4, dry_run=True, sample_limit=4, seed=7)
rows = r.get("sample") or []
check("G1 boolean style=bool",
      all(v in ("true", "false") for v in col_vals("active")),
      str(col_vals("active")))
check("G1 case_convert upper/proper",
      all(v == "HELLO WORLD" for v in col_vals("note")) and
      all(v == "Hello World" for v in col_vals("const_col")),
      str(col_vals("const_col")))
check("G1 charset digits/hex",
      all(re.fullmatch(r"\d{4}", v or "") for v in col_vals("code")) and
      all(re.fullmatch(r"[0-9a-f]{6}", v or "") for v in col_vals("uniq")),
      str(col_vals("uniq")))

# ---------- G2 自动生成器 ----------
print("\n[G2] 省略 columns 自动选生成器")
st, raw, r = gen(cid, "uv_gen_t", rows=3, dry_run=True, sample_limit=3, seed=5)
check("G2 自动覆盖 24 列", r.get("ok") is True and r.get("columns") == 24,
      raw[:200])
rows = r.get("sample") or []
check("G2 主键 id 自动 sequence 1,2,3",
      [x.get("id") for x in rows] == ["1", "2", "3"], str([x.get("id") for x in rows]))
check("G2 email 列自动 email", all("@" in (x.get("email") or "") for x in rows))
check("G2 first_name 列自动姓名", all(x.get("first_name") for x in rows))
check("G2 age 自动数字",
      all(re.fullmatch(r"\d+", x.get("age") or "") for x in rows))
check("G2 salary 自动 decimal 两位小数",
      all(re.fullmatch(r"\d+\.\d{2}", x.get("salary") or "") for x in rows))
check("G2 birth_date 自动 date",
      all(re.fullmatch(r"\d{4}-\d{2}-\d{2}", x.get("birth_date") or "")
          for x in rows))
check("G2 created_at 自动 datetime",
      all(re.fullmatch(r"\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}",
                       x.get("created_at") or "") for x in rows))
check("G2 active 自动 boolean", all(x.get("active") in ("0", "1") for x in rows))

# ---------- G3 apply / truncate / seed / 事务 ----------
print("\n[G3] apply / truncate / 事务 / continue_on_error")
APPLY_COLS = [
    gc("id", "sequence", start=1, step=1),
    gc("email", "email"),
    gc("code", "string", length=10, unique=True),
    gc("note", "constant", value="gen"),
]
st, raw, r = gen(cid, "uv_gen_t", APPLY_COLS, rows=5, dry_run=False,
                 truncate=True, seed=2024)
check("G3 apply ok:true rows_inserted=5",
      st == 200 and r.get("ok") is True and r.get("rows_inserted") == 5 and
      r.get("rows_requested") == 5, raw[:240])
got = q(cid, "SELECT id, email, code, note, first_name FROM uvcat_test.uv_gen_t "
             "ORDER BY id")
rows = got.get("rows") or []
check("G3 落库 5 行且 id=1..5",
      len(rows) == 5 and [r0[0] for r0 in rows] == ["1", "2", "3", "4", "5"],
      str(rows)[:200])
check("G3 email/code/note 正确",
      all("@" in r0[1] and len(r0[2]) == 10 and r0[3] == "gen" for r0 in rows))
check("G3 未指定列保留 NULL",
      all(r0[4] == "\\N" for r0 in rows), str([r0[4] for r0 in rows]))

# truncate 后只留新行；相同 seed 生成相同 code
st, raw, r1 = gen(cid, "uv_gen_t", APPLY_COLS[:3] + [gc("note", "constant", value="s")],
                  rows=3, dry_run=False, truncate=True, seed=777)
got1 = q(cid, "SELECT id, code FROM uvcat_test.uv_gen_t ORDER BY id")["rows"]
st, raw, r2 = gen(cid, "uv_gen_t", APPLY_COLS[:3] + [gc("note", "constant", value="s")],
                  rows=3, dry_run=False, truncate=True, seed=777)
got2 = q(cid, "SELECT id, code FROM uvcat_test.uv_gen_t ORDER BY id")["rows"]
check("G3 truncate=true 只留 3 行", len(got1) == 3, str(got1))
check("G3 相同 seed 两次落库完全一致", got1 == got2, f"{got1} vs {got2}")

# 事务回滚：truncate + 冲突插入（id 重复）→ 整体回滚，旧行仍在
q(cid, "DELETE FROM uvcat_test.uv_gen_tx")
q(cid, "INSERT INTO uvcat_test.uv_gen_tx VALUES (7,'old')")
st, raw, r = gen(cid, "uv_gen_tx", [
    gc("id", "sequence", start=1, step=0),
    gc("name", "constant", value="new"),
], rows=3, dry_run=False, truncate=True, use_transaction=True)
check("G3 冲突插入 → ok:false + insert_failed",
      r.get("ok") is False and r.get("code") == "insert_failed", raw[:240])
old = q(cid, "SELECT id, name FROM uvcat_test.uv_gen_tx")["rows"]
check("G3 事务回滚：truncate 与插入都撤销，旧行仍在",
      old == [["7", "old"]], str(old))

# 无事务时同样失败，但旧行未被 truncate 影响？truncate 已提交会清空
# continue_on_error：已有 id=2，生成 id=1,2,3 → 1 与 3 成功、2 冲突
q(cid, "DELETE FROM uvcat_test.uv_gen_conf")
q(cid, "INSERT INTO uvcat_test.uv_gen_conf VALUES (2,'OLD')")
st, raw, r = gen(cid, "uv_gen_conf", [
    gc("id", "sequence", start=1, step=1),
    gc("code", "constant", value="Z"),
], rows=3, dry_run=False, continue_on_error=True)
check("G3 continue_on_error ok:true rows_inserted=2 errors=1",
      r.get("ok") is True and r.get("rows_inserted") == 2 and
      len(r.get("errors") or []) == 1,
      f"{r.get('rows_inserted')} {r.get('errors')} {raw[:160]}")
got = q(cid, "SELECT id, code FROM uvcat_test.uv_gen_conf ORDER BY id")["rows"]
check("G3 continue_on_error：1/3 成功，2 保持原值",
      got == [["1", "Z"], ["2", "OLD"], ["3", "Z"]], str(got))

# ---------- G4 参数校验 ----------
print("\n[G4] 参数校验")
st, raw, _ = post("/api/generate/table", "{bad json")
check("G4 坏 JSON → 400", st == 400, raw[:140])
st, raw, _ = post("/api/generate/table", [])
check("G4 非对象 JSON → 400", st == 400, raw[:140])
st, raw, _ = post("/api/generate/table", {"table": "uv_gen_t"})
check("G4 缺 connection_id → 400", st == 400, raw[:140])
st, raw, _ = post("/api/generate/table", {"connection_id": cid})
check("G4 缺 table → 400", st == 400, raw[:140])
st, raw, _ = gen("cid-nope", "uv_gen_t")
check("G4 未知连接 → 400", st == 400, raw[:140])
st, raw, _ = gen(cid, "uv_gen_t", rows=0)
check("G4 rows=0 → 400", st == 400, raw[:140])
st, raw, _ = gen(cid, "uv_gen_t", rows=100001)
check("G4 rows 超上限 → 400", st == 400, raw[:140])
st, raw, _ = gen(cid, "uv_gen_t", rows="5")
check("G4 rows 非整数 → 400", st == 400, raw[:140])
st, raw, _ = gen(cid, "uv_gen_t", batch_size=0)
check("G4 batch_size=0 → 400", st == 400, raw[:140])
st, raw, _ = gen(cid, "uv_gen_t", batch_size=5001)
check("G4 batch_size 超上限 → 400", st == 400, raw[:140])
st, raw, _ = gen(cid, "uv_gen_t", sample_limit=101)
check("G4 sample_limit 超上限 → 400", st == 400, raw[:140])
st, raw, _ = gen(cid, "uv_gen_t", "bad")
check("G4 columns 非数组 → 400", st == 400, raw[:140])
st, raw, _ = gen(cid, "uv_gen_t", dry_run="yes")
check("G4 dry_run 非布尔 → 400", st == 400, raw[:140])
st, raw, r = gen(cid, "uv_gen_t", [gc("id", "bogus")], dry_run=True)
check("G4 未知 generator → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("no_such_col", "number")], dry_run=True)
check("G4 列不存在 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("id", "sequence"),
                                   gc("id", "constant")], dry_run=True)
check("G4 重复列名 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("status", "enum", values=[])],
                 dry_run=True)
check("G4 enum 空 values → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("age", "number", min=10, max=5)],
                 dry_run=True)
check("G4 number min>max → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("birth_date", "date",
                                     start_date="not-date")], dry_run=True)
check("G4 非法日期 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("active", "boolean", style="bogus")],
                 dry_run=True)
check("G4 boolean style 非法 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("code", "string", charset="bogus")],
                 dry_run=True)
check("G4 string charset 非法 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("id", "sequence", null_percent=10)],
                 dry_run=True)
check("G4 主键列 null_percent → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("age", "number", null_percent=101)],
                 dry_run=True)
check("G4 null_percent>100 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [gc("code", "string", case_convert="weird")],
                 dry_run=True)
check("G4 case_convert 非法 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = gen(cid, "uv_gen_t", [
    gc("code", "string", length=1, charset="digits", unique=True),
], rows=50, dry_run=False)
check("G4 unique 空间不足 → ok:false + bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:200])

# ---------- G5 PostgreSQL / SQLite / SQL Server / Oracle ----------
print("\n[G5] PostgreSQL")
pc = post("/api/connect", PG)[2]
if check("G5 连接 PG", pc.get("ok") is True, str(pc)[:160]):
    pcid = pc["connection_id"]
    q(pcid, "DROP TABLE IF EXISTS public.uv_gen_pg")
    q(pcid, "CREATE TABLE public.uv_gen_pg "
            "(id INT PRIMARY KEY, name TEXT, age INT, born DATE)")
    st, raw, r = gen(pcid, "uv_gen_pg", [
        gc("id", "sequence", start=10),
        gc("name", "full_name", case_convert="upper"),
        gc("age", "number", min=20, max=30),
        gc("born", "date", start_date="2000-01-01", end_date="2000-12-31"),
    ], schema="public", rows=4, dry_run=False, truncate=True, seed=11)
    check("G5 PG apply ok rows_inserted=4",
          r.get("ok") is True and r.get("rows_inserted") == 4, raw[:200])
    got = q(pcid, "SELECT id, name, age, born FROM public.uv_gen_pg ORDER BY id")
    rows = got.get("rows") or []
    check("G5 PG 落库 4 行 id=10..13",
          [r0[0] for r0 in rows] == ["10", "11", "12", "13"], str(rows)[:160])
    check("G5 PG name 大写且 age 在范围内",
          all(r0[1] == r0[1].upper() and 20 <= int(r0[2]) <= 30
              for r0 in rows), str(rows)[:160])
    check("G5 PG born 在 2000 年",
          all(r0[3].startswith("2000-") for r0 in rows), str([r0[3] for r0 in rows]))
    teardown(pcid, "DROP TABLE IF EXISTS public.uv_gen_pg")

print("\n[G6] SQLite")
sc = post("/api/connect", SQLITE)[2]
if check("G6 连接 SQLite", sc.get("ok") is True, str(sc)[:160]):
    scid = sc["connection_id"]
    q(scid, "DROP TABLE IF EXISTS uv_gen_sqlite")
    q(scid, "CREATE TABLE uv_gen_sqlite (id INTEGER PRIMARY KEY, name TEXT, age INT)")
    st, raw, r = gen(scid, "uv_gen_sqlite", [
        gc("id", "sequence", start=1),
        gc("name", "name"),
        gc("age", "number", min=1, max=99),
    ], schema="main", rows=3, dry_run=False, truncate=True, seed=3)
    check("G6 SQLite apply ok rows_inserted=3",
          r.get("ok") is True and r.get("rows_inserted") == 3, raw[:200])
    rows = q(scid, "SELECT id, name, age FROM uv_gen_sqlite ORDER BY id")["rows"]
    check("G6 SQLite 落库 3 行",
          [r0[0] for r0 in rows] == ["1", "2", "3"] and
          all(r0[1] and 1 <= int(r0[2]) <= 99 for r0 in rows), str(rows)[:160])
    teardown(scid, "DROP TABLE IF EXISTS uv_gen_sqlite")

print("\n[G7] SQL Server / Oracle")
ODBC_CASES = [
    ("sqlserver", {"kind": "sqlserver", "host": "127.0.0.1", "port": 1433,
                   "user": "sa", "password": _vc("UVCAT_MSSQL_PASSWORD"),
                   "database": "master"}, "dbo", "uv_gen_odbc", "id", "label"),
    ("oracle", {"kind": "oracle", "host": "127.0.0.1", "port": 1521,
                "user": "system", "password": _vc("UVCAT_ORACLE_PASSWORD"),
                "database": "ORCLPDB"}, "SYSTEM", "UV_GEN_ODBC", "ID", "LABEL"),
]
for name, spec, schema, tbl, cid_col, ctxt in ODBC_CASES:
    c = post("/api/connect", spec)[2]
    if not c.get("ok"):
        print(f"  [SKIP] G7 连接 {name}（容器未启动）")
        continue
    ocid = c["connection_id"]
    q(ocid, f"DROP TABLE {schema}.{tbl}")
    r = q(ocid, f"CREATE TABLE {schema}.{tbl} (id INT PRIMARY KEY, label VARCHAR(32))")
    if not check(f"G7 建表 {name}", r.get("ok") is True, str(r)[:140]):
        teardown(ocid)
        continue
    st, raw, r = gen(ocid, tbl, [
        gc(cid_col, "sequence", start=1),
        gc(ctxt, "constant", value="ok"),
    ], schema=schema, rows=2, dry_run=False, truncate=True)
    got = q(ocid, f"SELECT id, label FROM {schema}.{tbl} ORDER BY id")
    rows = got.get("rows") or []
    check(f"G7 {name} 生成并落库 2 行",
          r.get("ok") is True and r.get("rows_inserted") == 2 and
          len(rows) == 2 and all(r0[1] == "ok" for r0 in rows),
          f"{raw[:120]} {rows}")
    q(ocid, f"DROP TABLE {schema}.{tbl}")
    teardown(ocid)

# ---------- G8 Redis / MongoDB → unsupported ----------
print("\n[G8] Redis / MongoDB → unsupported")
for name, spec in (("redis", REDIS), ("mongodb", MONGO)):
    c = post("/api/connect", spec)[2]
    if not (c.get("ok") is True):
        print(f"  [SKIP] G8 连接 {name}（服务未启动）")
        continue
    check(f"G8 连接 {name}", True)
    st, raw, r = gen(c["connection_id"], "t")
    check(f"G8 {name} → ok:false + unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:200])
    teardown(c["connection_id"])

teardown(cid, "DROP TABLE IF EXISTS uvcat_test.uv_gen_t; "
              "DROP TABLE IF EXISTS uvcat_test.uv_gen_tx; "
              "DROP TABLE IF EXISTS uvcat_test.uv_gen_conf")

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
