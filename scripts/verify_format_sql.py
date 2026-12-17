#!/usr/bin/env python3
"""SQL 美化 HTTP 验收（POST /api/format/sql）

纯文本接口，不连库。判据：
  1. 基本排版：关键词大写、子句换行、逗号续行缩进。
  2. **安全**：字符串 / 注释 / 引号标识符里的内容与大小写一字不改；
     `SELECT 'select * from t'` 里的关键词不被大写。
  3. 方言：MySQL 的 `#` 注释、PG 的美元引用、SQL Server 方括号。
  4. 选项：indent / uppercase_keywords / break_after_comma /
     break_boolean_operators。
  5. 错误：缺 sql → 400；未闭合引号 → 400 + code:"unparsable"；
     非法 dialect / indent → 400。
  6. 响应带 in_bytes / out_bytes，且 out_bytes 与 sql 长度一致。
"""
import json
import sys
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def post(path, payload, timeout=30):
    data = json.dumps(payload).encode()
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


def fmt(sql, **kw):
    payload = {"sql": sql}
    payload.update(kw)
    return post("/api/format/sql", payload)


print("=" * 66)
print("SQL 美化 HTTP 验收")
print("=" * 66)

# ---------- F1 基本排版 ----------
print("\n[F1] 基本排版")
status, raw, b = fmt("select a,b from t where x=1 and y=2 order by a desc")
out = b.get("sql") or ""
check("F1 ok:true", status == 200 and b.get("ok") is True, raw[:160])
check("F1 SELECT 起行", out.startswith("SELECT "), out[:80])
check("F1 FROM 独占一行", "\nFROM t" in out, out)
check("F1 WHERE 独占一行", "\nWHERE x = 1" in out, out)
check("F1 ORDER BY 不拆开", "\nORDER BY a DESC" in out, out)
check("F1 AND 换行", "\nAND y = 2" in out, out)
check("F1 逗号续行缩进 2 空格", "SELECT a,\n  b" in out, out)
check("F1 末尾只有一个换行",
      out.endswith("\n") and not out.endswith("\n\n"), repr(out[-4:]))
check("F1 in_bytes 正确", b.get("in_bytes") == len(
    "select a,b from t where x=1 and y=2 order by a desc"), str(b.get("in_bytes")))
check("F1 out_bytes 与 sql 长度一致", b.get("out_bytes") == len(out),
      f"{b.get('out_bytes')} vs {len(out)}")

# ---------- F2 安全：不该改的一字不改 ----------
print("\n[F2] 安全（字符串 / 注释 / 标识符原文保留）")
_, raw, b = fmt(
    "select 'select * from t' as s, \"Mixed Case\" from t -- and or\nwhere a=1")
out = b.get("sql") or ""
check("F2 字符串内容不被大写", "'select * from t'" in out, out)
check("F2 双引号标识符大小写不变", '"Mixed Case"' in out, out)
check("F2 行注释原文保留", "-- and or" in out, out)
check("F2 注释后的 WHERE 仍换行", "\nWHERE a = 1" in out, out)

_, raw, b = fmt("select /* a,b and or */ x from t")
check("F2 块注释原文保留", "/* a,b and or */" in (b.get("sql") or ""),
      str(b.get("sql")))
check("F2 块注释里的逗号不触发行",
      "/* a,b and or */ x" in (b.get("sql") or ""), str(b.get("sql")))

_, raw, b = fmt("select /* drop table */ 1")
check("F2 注释里的 DROP 不被当成子句",
      (b.get("sql") or "").count("\n") <= 2, str(b.get("sql")))

# ---------- F3 方言 ----------
print("\n[F3] 方言")
_, raw, b = fmt("select 1 from t # note\nwhere a=1", dialect="mysql")
check("F3 MySQL # 注释保留", "# note" in (b.get("sql") or ""),
      str(b.get("sql")))
_, raw, b = fmt("select $tag$select from t$tag$ as s from t",
                dialect="postgres")
check("F3 PG 美元引用原文保留",
      "$tag$select from t$tag$" in (b.get("sql") or ""), str(b.get("sql")))
_, raw, b = fmt("select [Order Date] from t", dialect="sqlserver")
check("F3 SQL Server 方括号不变",
      "[Order Date]" in (b.get("sql") or ""), str(b.get("sql")))
_, raw, b = fmt("select `weird col` from t", dialect="mariadb")
check("F3 MariaDB 走 MySQL 规则（反引号）",
      "`weird col`" in (b.get("sql") or ""), str(b.get("sql")))

# ---------- F4 选项 ----------
print("\n[F4] 选项")
_, raw, b = fmt("select a,b from t", indent=4)
check("F4 indent=4", "SELECT a,\n    b" in (b.get("sql") or ""),
      str(b.get("sql")))
_, raw, b = fmt("select a from t", uppercase_keywords=False)
check("F4 uppercase_keywords=false",
      (b.get("sql") or "").startswith("select "), str(b.get("sql")))
_, raw, b = fmt("select a,b,c from t", break_after_comma=False)
check("F4 break_after_comma=false", "SELECT a, b, c" in (b.get("sql") or ""),
      str(b.get("sql")))
_, raw, b = fmt("select * from t where a=1 and b=2",
                break_boolean_operators=False)
check("F4 break_boolean_operators=false",
      "WHERE a = 1 AND b = 2" in (b.get("sql") or ""), str(b.get("sql")))

# ---------- F5 错误 ----------
print("\n[F5] 错误")
status, raw, b = post("/api/format/sql", {})
check("F5 缺 sql → 400", status == 400, raw[:120])
status, raw, b = fmt("select 'abc")
check("F5 未闭合字符串 → 400 + unparsable",
      status == 400 and b.get("code") == "unparsable", raw[:160])
status, raw, b = fmt("select 1", dialect="oracle2")
check("F5 非法 dialect → 400", status == 400, raw[:160])
status, raw, b = fmt("select 1", indent=99)
check("F5 indent 超范围 → 400", status == 400, raw[:160])
status, raw, b = fmt("select 1", indent=-1)
check("F5 indent 负数 → 400", status == 400, raw[:160])

# ---------- F6 语义保持 ----------
print("\n[F6] 语义保持")
_, raw, b = fmt("select 'a;b' from t")
out = b.get("sql") or ""
# 分号在字符串里必须**原样保留**（不是被删掉），而且不能被当成语句分隔符
# 而插入空行 —— 那样美化后切分会得到 2 条语句。
check("F6 字符串里的分号原样保留", "'a;b'" in out, out)
check("F6 字符串里的分号不触发语句分隔（无空行）",
      "\n\n" not in out, repr(out))
_, raw, b = fmt("select 'x' from t; select 'y' from t")
out2 = b.get("sql") or ""
check("F6 真正的语句分隔符会空一行", "\n\n" in out2, repr(out2))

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
