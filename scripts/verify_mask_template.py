#!/usr/bin/env python3
"""脱敏模板 / 隐私模式 / 本地角色权限 / 脱敏导出备份验收

判据：
  1. 一键扫描：识别表/列名/注释 + 全局关键词，按数据类型分类
     (number/string/date)，每个表都有对应模板条目与 record_columns(PK)。
  2. 扫描结果生成模板；用户可修改（禁用/改类别）后保存到本地 uvcat
     (mask_templates.json, 0600)，可查询/激活。
  3. 启用隐私模式：/api/query、/api/query/page、/api/query/build 实时返回脱敏值，
     时间列（未命中规则）保持不变；跨表同值映射一致。
  4. 导出（CSV/JSON/XLSX）与备份（dump_sql/uvb/backup_schema）可选
     masked + mask_template；官方 native 备份脱敏时明确拒绝。
  5. 角色权限：admin/real/masked；masked 强制脱敏只读（查询只读、禁止编辑、
     导出/备份强制脱敏、读取原始备份被拒）；real 看真实数据；授权 mask:manage
     的用户可操作模板；auth_enabled=true 后无令牌 401。
  6. 参数校验与本地安全文件权限；测试结束恢复 auth/privacy/模板/库清理。

只依赖标准库；服务需已启动（UVCAT_API 可覆盖端口）。
"""
from verify_creds import cred as _vc
import base64
import gzip
import io
import json
import os as _uvc_os
import re
import sys
import urllib.error
import urllib.request
import zipfile

API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
_LOCAL_TOKEN = None


def _local_token():
    """本机回环用 /api/auth/local-login 取得 local/admin 令牌（认证始终生效）。"""
    global _LOCAL_TOKEN
    if _LOCAL_TOKEN is not None:
        return _LOCAL_TOKEN
    req = urllib.request.Request(
        API + "/api/auth/local-login", data=b"{}",
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            _LOCAL_TOKEN = (json.loads(r.read().decode("utf-8", "replace")) or {}).get("token") or ""
    except Exception:
        _LOCAL_TOKEN = ""
    return _LOCAL_TOKEN
ROOT_PASS = _uvc_os.environ.get("UVDB_MYSQL_ROOT_PASS",
                                _vc("UVDB_MYSQL_ROOT_PASS"))
ROOT_MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
              "user": "root", "password": ROOT_PASS, "database": "mysql"}
DB_NAME = "uv_sec_db"
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306,
         "user": "root", "password": ROOT_PASS, "database": DB_NAME}

PASS, FAIL = [], []
SECRETS = [ROOT_PASS]


def mask_s(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask_s(detail)}" if detail else ""))
    return cond


def request(path, payload=None, token=None, method="POST", timeout=90,
            raw=False):
    data = None
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    if (token is None and
            path not in ("/api/auth/local-login", "/api/auth/login")):
        token = _local_token()
    req = urllib.request.Request(API + path, data=data,
                                 headers={"Content-Type": "application/json"},
                                 method=method)
    if token:
        req.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            body = r.read()
            status = r.status
    except urllib.error.HTTPError as e:
        body = e.read()
        status = e.code
    except Exception as e:
        return 0, str(e).encode(), {"ok": False, "error": str(e)}
    if raw:
        return status, body, None
    try:
        decoded = body.decode("utf-8", "replace")
        parsed = json.loads(decoded)
        return status, decoded.encode(), parsed
    except Exception:
        return status, body, {"ok": False, "error": "非 JSON 响应: " +
                             body[:200].decode("utf-8", "replace")}


def post(path, payload=None, token=None, timeout=90, raw=False):
    return request(path, payload, token=token, method="POST", timeout=timeout,
                   raw=raw)


def get(path, token=None, timeout=30):
    return request(path, None, token=token, method="GET", timeout=timeout)


def q(cid, sql, token=None):
    return post("/api/query", {"connection_id": cid, "sql": sql}, token=token)[2]


def rows(cid, sql, token=None):
    r = q(cid, sql, token=token)
    if not r.get("ok"):
        return []
    return [[None if v == "\\N" else v for v in row]
            for row in r.get("rows") or []]


USERS_DDL = """CREATE TABLE `users` (
  id INT PRIMARY KEY,
  user_name VARCHAR(64) COMMENT '用户姓名',
  idcard VARCHAR(32) COMMENT '身份证号',
  phone VARCHAR(32) COMMENT '手机号码',
  email VARCHAR(128) COMMENT '邮箱',
  salary DECIMAL(10,2) COMMENT '工资',
  birth_date DATE COMMENT '出生日期',
  created_at DATETIME COMMENT '创建时间',
  note VARCHAR(255) COMMENT '备注',
  dept_code VARCHAR(32) COMMENT '部门编码'
)"""
ORDERS_DDL = """CREATE TABLE `orders` (
  id INT PRIMARY KEY,
  user_name VARCHAR(64) COMMENT '用户姓名',
  phone VARCHAR(32) COMMENT '手机号码',
  note VARCHAR(255) COMMENT '备注'
)"""
DICT_DDL = """CREATE TABLE `dict` (
  id INT PRIMARY KEY,
  code VARCHAR(16),
  label VARCHAR(32)
)"""

NAME1, NAME2 = "张三", "李四"
ID1, ID2 = "332529197312027430", "332525198912230933"
PHONE1, PHONE2 = "13396639333", "13912345678"
EMAIL1 = "zhangsan@example.com"
NOTE_PHONE = "13800138000"

TEMPLATE = "uv_sec_tmpl"
TOK = {}


def cleanup(cid, admin_cid=None):
    # 依次恢复：关闭认证/隐私 → 删模板 → 删用户 → 删库
    try:
        tok = TOK.get("admin1")
        # 如果认证已开，用管理员令牌；否则本地管理员无需令牌
        def call(path, payload, token=None):
            post(path, payload, token=token)
        call("/api/security/config",
             {"auth_enabled": False, "privacy_mode": False,
              "active_template": ""}, token=tok)
        # 先删其它对象，最后再删当前令牌对应的 admin1 —— 删掉 admin1 之后
        # 它自己的 token 立即失效，后续带该 token 的请求都会 401。
        for u in ("masked1", "real1", "tmpluser", "real_ro",
                  "analyst1", "pwuser", "ddl_ro", "ddl_create", "ddl_alter",
                  "ddl_drop", "ddl_maint", "masked_bad", "badrole_user"):
            call("/api/security/users/delete", {"username": u}, token=tok)
        call("/api/security/roles/delete", {"name": "analyst"}, token=tok)
        call("/api/mask/templates/delete", {"name": TEMPLATE}, token=tok)
        call("/api/security/users/delete", {"username": "admin1"}, token=tok)
        if cid:
            post("/api/disconnect", {"connection_id": cid})
        if admin_cid:
            post("/api/query", {"connection_id": admin_cid,
                                "sql": "DROP DATABASE IF EXISTS `" + DB_NAME + "`"})
            post("/api/disconnect", {"connection_id": admin_cid})
    except Exception as e:
        print("  [WARN] cleanup:", e)


print("=" * 66)
print("脱敏模板 / 隐私模式 / 角色权限 / 脱敏导出备份验收")
print("=" * 66)

admin_cid = None
cid = None
try:
    print("\n[T0] 准备独立库与表")
    # 清理上次中断可能遗留的本套件固定测试对象，保证可重复运行
    post("/api/security/config",
         {"auth_enabled": False, "privacy_mode": False,
          "active_template": ""})
    for u in ("masked1", "real1", "tmpluser", "real_ro", "admin1",
              "analyst1", "pwuser", "ddl_ro", "ddl_create", "ddl_alter",
              "ddl_drop", "ddl_maint", "masked_bad", "badrole_user"):
        post("/api/security/users/delete", {"username": u})
    post("/api/security/roles/delete", {"name": "analyst"})
    post("/api/mask/templates/delete", {"name": TEMPLATE})
    c0 = post("/api/connect", ROOT_MYSQL)[2]
    if not check("T0 连接 MySQL(root)", c0.get("ok") is True, str(c0)[:160]):
        raise SystemExit(1)
    admin_cid = c0["connection_id"]
    q(admin_cid, "DROP DATABASE IF EXISTS `" + DB_NAME + "`")
    r = q(admin_cid, "CREATE DATABASE `" + DB_NAME + "` "
                     "CHARACTER SET utf8mb4 COLLATE utf8mb4_0900_ai_ci")
    check("T0 创建独立库", r.get("ok") is True, str(r)[:160])
    c1 = post("/api/connect", MYSQL)[2]
    check("T0 连接测试库", c1.get("ok") is True, str(c1)[:160])
    cid = c1["connection_id"]
    for ddl in (USERS_DDL, ORDERS_DDL, DICT_DDL):
        r = q(cid, ddl)
    check("T0 建表", rows(cid, "SHOW TABLES") is not None and
          len(rows(cid, "SHOW TABLES")) == 3, str(rows(cid, "SHOW TABLES")))
    r = q(cid, "INSERT INTO users VALUES "
           "(1,'%s','%s','%s','%s',12345.67,'1990-05-06',"
           "'2025-01-10 10:00:00','联系 李四 电话 %s','D001'),"
           "(2,'%s','%s','%s','lisi@example.com',99.50,'1985-12-31',"
           "'2025-01-11 00:24:14','普通备注','D002')" %
           (NAME1, ID1, PHONE1, EMAIL1, NOTE_PHONE, NAME2, ID2, PHONE2))
    check("T0 插入 users", r.get("ok") is True, str(r)[:120])
    r = q(cid, "INSERT INTO orders VALUES (1,'%s','%s','订单备注')" %
           (NAME1, PHONE1))
    check("T0 插入 orders", r.get("ok") is True, str(r)[:120])
    r = q(cid, "INSERT INTO dict VALUES (1,'A','正常'),(2,'B','异常')")
    check("T0 插入 dict", r.get("ok") is True, str(r)[:120])

    print("\n[T1] 一键扫描：列名/注释/数据类型分类 + 全局关键词")
    st, raw, r = post("/api/mask/templates/scan", {
        "connection_id": cid, "schema": DB_NAME,
        "tables": ["users", "orders", "dict"],
        "global_keywords": [{"keyword": "部门编码", "category": "code"},
                            {"keyword": "备注", "category": "text"}],
        "name": TEMPLATE, "save": False})
    check("T1 scan ok:true", st == 200 and r.get("ok") is True, raw[:240])
    check("T1 tables_scanned=3 tables_matched=2 columns_matched=11",
          r.get("tables_scanned") == 3 and r.get("tables_matched") == 2 and
          r.get("columns_matched") == 11,
          f"{r.get('tables_scanned')}/{r.get('tables_matched')}/{r.get('columns_matched')}")
    tmpl = r.get("template") or {}
    tb_by = {t.get("table"): t for t in tmpl.get("tables") or []}
    check("T1 每个表都有模板条目（3 个）且 dict 标记非敏感",
          set(tb_by.keys()) == {"users", "orders", "dict"} and
          tb_by.get("dict", {}).get("sensitive") is False,
          str(sorted(tb_by.keys())))
    check("T1 表模板带 record_columns 主键标识",
          tb_by.get("users", {}).get("record_columns") == ["id"] and
          tb_by.get("orders", {}).get("record_columns") == ["id"])
    rules = {(x["table"], x["column"]): x for x in tmpl.get("rules") or []}
    check("T1 字符串类敏感列识别",
          rules.get(("users", "user_name"), {}).get("category") == "name" and
          rules.get(("users", "idcard"), {}).get("category") == "idcard" and
          rules.get(("users", "phone"), {}).get("category") == "phone" and
          rules.get(("users", "email"), {}).get("category") == "email",
          str({k: v.get("category") for k, v in rules.items()}))
    check("T1 数字类型列 → data_class=number / category=number",
          rules.get(("users", "salary"), {}).get("data_class") == "number" and
          rules.get(("users", "salary"), {}).get("category") == "number",
          str(rules.get(("users", "salary"))))
    check("T1 日期类型列 → data_class=date / category=date",
          rules.get(("users", "birth_date"), {}).get("data_class") == "date" and
          rules.get(("users", "birth_date"), {}).get("category") == "date",
          str(rules.get(("users", "birth_date"))))
    check("T1 全局关键词驱动匹配",
          rules.get(("users", "dept_code"), {}).get("category") == "code" and
          "keyword:部门编码" in rules.get(("users", "dept_code"), {}).get("source", "") and
          rules.get(("users", "note"), {}).get("category") == "text" and
          rules.get(("orders", "note"), {}).get("category") == "text")
    check("T1 非敏感时间列不生成规则",
          ("users", "created_at") not in rules)
    check("T1 表模板列出全部列（含备注与敏感标记）",
          len(tb_by.get("users", {}).get("columns") or []) == 10 and
          any(c.get("name") == "created_at" and c.get("sensitive") is False
              for c in tb_by.get("users", {}).get("columns") or []))
    _, _, tl = get("/api/mask/templates")
    check("T1 save=false 尚未落盘", tl.get("count") == 0, str(tl)[:160])
    check("T1 扫描不改库",
          rows(cid, "SELECT phone FROM users WHERE id=1") == [[PHONE1]])

    print("\n[T2] 修改模板并保存到本地 uvcat")
    tmpl["name"] = TEMPLATE
    tmpl["description"] = "测试脱敏模板"
    for rr in tmpl.get("rules") or []:
        if rr.get("table") == "users" and rr.get("column") == "email":
            rr["enabled"] = False
    for tt in tmpl.get("tables") or []:
        for cc in tt.get("columns") or []:
            if tt.get("table") == "users" and cc.get("name") == "email":
                cc["enabled"] = False
    st, raw, r = post("/api/mask/templates",
                      {"name": TEMPLATE, "spec": tmpl})
    check("T2 保存模板 ok:true", st == 200 and r.get("ok") is True, raw[:240])
    saved = r.get("template") or {}
    srules = {(x["table"], x["column"]): x for x in saved.get("rules") or []}
    check("T2 修改后的 email 规则保持 disabled",
          srules.get(("users", "email"), {}).get("enabled") is False and
          srules.get(("users", "phone"), {}).get("enabled") is True)
    st, raw, r = get("/api/mask/templates?name=" + TEMPLATE)
    check("T2 GET 模板成功", st == 200 and r.get("ok") is True and
          r.get("name") == TEMPLATE, raw[:200])
    st, raw, r = get("/api/mask/templates")
    storage = r.get("storage", "")
    check("T2 模板列表 count=1 且给出本地存储路径",
          r.get("ok") is True and r.get("count") == 1 and
          storage.endswith("mask_templates.json"), str(r)[:200])
    if storage and _uvc_os.path.exists(storage):
        mode = oct(_uvc_os.stat(storage).st_mode & 0o777)
        check("T2 本地 mask_templates.json 权限 0600", mode == "0o600", mode)
        try:
            disk = json.load(open(storage, encoding="utf-8"))
            check("T2 模板已落盘可读",
                  any(t.get("name") == TEMPLATE for t in disk.get("templates", [])))
        except Exception as e:
            check("T2 模板已落盘可读", False, str(e))
    else:
        check("T2 本地 mask_templates.json 存在", False, storage)

    print("\n[T3] 启用模板 + 隐私模式：查询实时脱敏")
    st, raw, r = post("/api/mask/templates/activate", {"name": TEMPLATE})
    check("T3 激活模板", st == 200 and r.get("ok") is True and
          r.get("active_template") == TEMPLATE, raw[:160])
    st, raw, r = post("/api/privacy", {"enabled": True})
    check("T3 启用隐私模式", st == 200 and r.get("ok") is True and
          r.get("enabled") is True, raw[:160])
    r = post("/api/query", {"connection_id": cid,
                            "sql": "SELECT * FROM users WHERE id=1"})[2]
    check("T3 privacy query ok", r.get("ok") is True and
          len(r.get("rows") or []) == 1, str(r)[:180])
    row = (r.get("rows") or [[None] * 10])[0]
    m_name, m_id, m_phone, m_email, m_salary, m_birth = row[1], row[2], row[3], row[4], row[5], row[6]
    m_created, m_note, m_dept = row[7], row[8], row[9]
    check("T3 姓名/身份证/手机已脱敏",
          m_name != NAME1 and m_name and
          m_id != ID1 and re.fullmatch(r"\d{17}[0-9X]", m_id or "") is not None and
          m_phone != PHONE1 and re.fullmatch(r"1[3-9]\d{9}", m_phone or "") is not None,
          f"{m_name} {m_id} {m_phone}")
    check("T3 数字类型 salary 脱敏且保持数值格式",
          m_salary != "12345.67" and
          re.fullmatch(r"\d{5}\.\d{2}", m_salary or "") is not None, m_salary)
    check("T3 日期类型 birth_date 脱敏且保持日期格式",
          m_birth != "1990-05-06" and
          re.fullmatch(r"\d{4}-\d{2}-\d{2}", m_birth or "") is not None, m_birth)
    check("T3 非敏感时间列 created_at 保持原值",
          m_created == "2025-01-10 10:00:00", m_created)
    check("T3 备注文本里的手机号被脱敏",
          m_note != "联系 李四 电话 13800138000" and NOTE_PHONE not in (m_note or ""),
          m_note)
    check("T3 被禁用的 email 规则不脱敏（模板修改生效）", m_email == EMAIL1, m_email)
    check("T3 自定义关键词 dept_code 按 code 脱敏",
          m_dept != "D001" and re.fullmatch(r"[A-Z]\d{3}", m_dept or "") is not None,
          m_dept)
    r = post("/api/query", {"connection_id": cid,
                            "sql": "SELECT user_name,phone,note FROM orders WHERE id=1"})[2]
    orow = (r.get("rows") or [[None] * 3])[0]
    check("T3 跨表同值脱敏一致（users vs orders）",
          orow[0] == m_name and orow[1] == m_phone, str(orow))
    r = post("/api/query/page", {"connection_id": cid,
                                 "sql": "SELECT user_name,phone,salary FROM users WHERE id=1",
                                 "limit": 10, "offset": 0})[2]
    prow = (r.get("rows") or [[None] * 3])[0]
    check("T3 /api/query/page 隐私模式脱敏一致",
          r.get("ok") is True and prow == [m_name, m_phone, m_salary], str(prow))
    r = post("/api/query/build", {
        "connection_id": cid, "schema": DB_NAME,
        "tables": [{"table": "users"}],
        "columns": [{"table": "users", "column": "phone", "alias": "phone"},
                    {"table": "users", "column": "salary", "alias": "salary"}],
        "where": [{"column": "id", "op": "=", "value": 1}],
        "execute": True})[2]
    brow = (r.get("rows") or [[None] * 2])[0]
    check("T3 /api/query/build execute 隐私模式脱敏",
          r.get("ok") is True and brow == [m_phone, m_salary], str(r)[:200])
    st, raw, r = post("/api/privacy", {"enabled": False})
    check("T3 关闭隐私模式", st == 200 and r.get("ok") is True and
          r.get("enabled") is False)
    r = q(cid, "SELECT * FROM users WHERE id=1")
    real_row = (r.get("rows") or [[None] * 10])[0]
    check("T3 关闭隐私模式后看到真实数据",
          real_row[1] == NAME1 and real_row[2] == ID1 and
          real_row[3] == PHONE1 and real_row[5] == "12345.67" and
          real_row[6] == "1990-05-06" and real_row[9] == "D001")

    print("\n[T4] 脱敏导出（CSV/JSON/XLSX）")
    base_export = {"connection_id": cid,
                   "sql": "SELECT user_name,phone,salary,birth_date,created_at,email FROM users WHERE id=1"}
    st, raw, _ = post("/api/export", dict(base_export, format="csv",
                                          masked=True, mask_template=TEMPLATE))
    csv_text = raw.decode("utf-8", "replace") if isinstance(raw, bytes) else str(raw)
    check("T4 CSV 脱敏导出成功",
          st == 200 and m_phone in csv_text and m_name in csv_text and
          m_salary in csv_text and PHONE1 not in csv_text and
          NAME1 not in csv_text and "2025-01-10 10:00:00" in csv_text,
          csv_text[:180])
    _, raw2, _ = post("/api/export", dict(base_export, format="csv"))
    csv_real = raw2.decode("utf-8", "replace")
    check("T4 CSV 不传 masked 导出真实值", PHONE1 in csv_real and NAME1 in csv_real)
    st, raw, _ = post("/api/export", dict(base_export, format="json",
                                          masked=True, mask_template=TEMPLATE))
    jexp = json.loads(raw.decode("utf-8"))
    check("T4 JSON 脱敏导出", jexp and jexp[0].get("phone") == m_phone and
          jexp[0].get("user_name") == m_name and
          jexp[0].get("created_at") == "2025-01-10 10:00:00", str(jexp)[:200])
    st, raw_x, _ = post("/api/export/xlsx", dict(base_export, masked=True,
                                                 mask_template=TEMPLATE), raw=True)
    x_ok = False
    if st == 200 and isinstance(raw_x, bytes) and raw_x[:2] == b"PK":
        try:
            zf = zipfile.ZipFile(io.BytesIO(raw_x))
            sheet = zf.read("xl/worksheets/sheet1.xml").decode("utf-8", "replace")
            x_ok = (m_phone in sheet and PHONE1 not in sheet and
                    NAME1 not in sheet)
        except Exception:
            x_ok = False
    check("T4 XLSX 脱敏导出（sheet 内为脱敏值）", x_ok)

    print("\n[T5] 脱敏备份（dump_sql / uvb / backup_schema）")
    masked_sql = "/tmp/uv_sec_masked.sql"
    real_sql = "/tmp/uv_sec_real.sql"
    for p in (masked_sql, real_sql):
        try: _uvc_os.remove(p)
        except OSError: pass
    st, raw, r = post("/api/backup/dump_sql", {
        "connection_id": cid, "schema": DB_NAME, "output_file": masked_sql,
        "masked": True, "mask_template": TEMPLATE})
    check("T5 dump_sql 脱敏 ok", r.get("ok") is True and
          _uvc_os.path.exists(masked_sql), raw[:180])
    if _uvc_os.path.exists(masked_sql):
        txt = open(masked_sql, encoding="utf-8").read()
        check("T5 dump_sql 脱敏文件不含原值且含脱敏值",
              PHONE1 not in txt and ID1 not in txt and NAME1 not in txt and
              m_phone in txt and m_name in txt and m_salary in txt and
              "2025-01-10 10:00:00" in txt, txt[:160])
    st, raw, r = post("/api/backup/dump_sql", {
        "connection_id": cid, "schema": DB_NAME, "output_file": real_sql})
    check("T5 dump_sql 非脱敏仍含真实值",
          r.get("ok") is True and _uvc_os.path.exists(real_sql) and
          PHONE1 in open(real_sql, encoding="utf-8").read())
    uvb_path = "/tmp/uv_sec_masked.uvb"
    try: _uvc_os.remove(uvb_path)
    except OSError: pass
    st, raw, r = post("/api/backup/uvb/write", {
        "connection_id": cid, "schema": DB_NAME, "output_path": uvb_path,
        "masked": True, "mask_template": TEMPLATE})
    check("T5 uvb/write 脱敏 ok", r.get("ok") is True and
          _uvc_os.path.exists(uvb_path), raw[:180])
    if _uvc_os.path.exists(uvb_path):
        rv = post("/api/backup/uvb/verify", {"path": uvb_path})[2]
        check("T5 脱敏 uvb 校验通过", rv.get("ok") is True, str(rv)[:160])
        rd = post("/api/backup/uvb/data", {"path": uvb_path, "name": "users"})[2]
        blob = "\n".join(str(x) for x in rd.get("rows") or [])
        check("T5 uvb 数据行已脱敏",
              rd.get("ok") is True and PHONE1 not in blob and ID1 not in blob and
              NAME1 not in blob and m_phone in blob, blob[:180])
    bdir = "/tmp/uv_sec_backup_masked"
    try:
        import shutil
        shutil.rmtree(bdir, ignore_errors=True)
    except Exception:
        pass
    st, raw, r = post("/api/backup/schema", {
        "connection_id": cid, "schema": DB_NAME, "output_dir": bdir,
        "masked": True, "mask_template": TEMPLATE})
    tsv = bdir + "/data/users.tsv.gz"
    tsv_ok = False
    if r.get("ok") is True and _uvc_os.path.exists(tsv):
        data = gzip.open(tsv, "rb").read().decode("utf-8", "replace")
        tsv_ok = (PHONE1 not in data and ID1 not in data and NAME1 not in data and
                  m_phone in data and m_name in data)
    check("T5 backup/schema 脱敏 tsv 数据", r.get("ok") is True and tsv_ok,
          raw[:180])
    st, raw, r = post("/api/backup/native", {
        "connection_id": cid, "schema": DB_NAME, "format": "mysql_dump",
        "output": "/tmp/uv_sec_native.sql", "masked": True})
    check("T5 native 备份请求脱敏 → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:180])

    print("\n[T6] 本地角色/权限管理与认证")
    st, raw, r = get("/api/security/status")
    check("T6 初始 security status", r.get("ok") is True and
          r.get("auth_enabled") is False and r.get("privacy_mode") is False and
          r.get("active_template") == TEMPLATE, raw[:200])
    st, raw, r = get("/api/security/roles")
    role_map = {x["role"]: x for x in r.get("roles") or []}
    check("T6 roles 列表含 admin/real/masked",
          set(role_map.keys()) == {"admin", "real", "masked"} and
          "security:manage" in role_map.get("admin", {}).get("permissions", []) and
          role_map.get("masked", {}).get("permissions") == [], raw[:240])
    st, raw, r = post("/api/security/users", {"username": "admin1", "role": "admin"})
    admin_tok = r.get("token")
    check("T6 创建 admin 用户", r.get("ok") is True and r.get("created") is True and
          admin_tok and len(admin_tok) >= 32 and
          (r.get("user") or {}).get("created_at_ms", 0) > 0, raw[:200])
    st, raw, r = post("/api/security/users", {"username": "real1", "role": "real"})
    real_tok = r.get("token")
    check("T6 创建 real 用户",
          r.get("ok") is True and (r.get("user") or {}).get("role") == "real" and
          "data:edit" in (r.get("user") or {}).get("permissions", []), raw[:160])
    st, raw, r = post("/api/security/users", {
        "username": "tmpluser", "role": "real",
        "permissions": ["data:real", "mask:manage"]})
    tmpl_tok = r.get("token")
    check("T6 创建获授权 mask:manage 的 real 用户",
          r.get("ok") is True and "mask:manage" in
          (r.get("user") or {}).get("permissions", []), raw[:160])
    st, raw, r = post("/api/security/users", {"username": "real_ro", "role": "real",
                                              "permissions": ["data:real"]})
    ro_tok = r.get("token")
    check("T6 创建无 data:edit 的只读真实用户", r.get("ok") is True, raw[:160])
    st, raw, r = post("/api/security/users", {"username": "masked1", "role": "masked"})
    masked_tok = r.get("token")
    check("T6 创建 masked 用户",
          r.get("ok") is True and (r.get("user") or {}).get("role") == "masked" and
          (r.get("user") or {}).get("permissions") == [] and masked_tok, raw[:160])
    st, raw, r = post("/api/security/users", {
        "username": "masked_bad", "role": "masked",
        "permissions": ["data:edit"]})
    check("T6 masked 角色不可授予 data:edit → 400",
          st == 400 and r.get("ok") is False, raw[:160])
    TOK["admin1"] = admin_tok
    st, raw, r = post("/api/security/config", {"auth_enabled": True})
    check("T6 启用认证 auth_enabled=true", st == 200 and r.get("ok") is True and
          (r.get("config") or {}).get("auth_enabled") is True, raw[:180])

    # ---- 认证开启后的访问控制 ----
    st, raw, r = post("/api/query", {"connection_id": cid, "sql": "SELECT 1"},
                      token="")
    check("T6 无令牌访问 API → 401", st == 401 and r.get("code") == "unauthorized",
          raw[:160])
    st, raw, r = get("/api/security/status", token="")
    check("T6 无令牌可读 status 但 authenticated=false",
          st == 200 and r.get("auth_enabled") is True and
          r.get("authenticated") is False, raw[:160])
    st, raw, r = post("/api/query", {"connection_id": cid, "sql": "SELECT 1"},
                      token="deadbeef")
    check("T6 无效令牌 → 401", st == 401, raw[:160])
    r = post("/api/query", {"connection_id": cid,
                            "sql": "SELECT user_name,phone,salary FROM users WHERE id=1"},
             token=real_tok)[2]
    check("T6 real 用户看到真实数据",
          r.get("ok") is True and
          (r.get("rows") or [[None] * 3])[0] == [NAME1, PHONE1, "12345.67"], str(r)[:180])
    r = post("/api/query", {"connection_id": cid,
                            "sql": "SELECT user_name,phone,salary FROM users WHERE id=1"},
             token=masked_tok)[2]
    check("T6 masked 用户强制脱敏",
          r.get("ok") is True and
          (r.get("rows") or [[None] * 3])[0] == [m_name, m_phone, m_salary], str(r)[:180])
    st, raw, r = post("/api/query", {
        "connection_id": cid, "sql": "UPDATE users SET note='x' WHERE id=1"},
        token=masked_tok)
    check("T6 masked 用户执行 UPDATE SQL → 403 read_only",
          st == 403 and r.get("code") == "read_only", raw[:160])
    st, raw, r = post("/api/edit/update_cell", {
        "connection_id": cid, "schema": DB_NAME, "table": "users",
        "column": "note", "locator": {"id": 1}, "value": "x"}, token=masked_tok)
    check("T6 masked 用户调用编辑接口 → 403 read_only",
          st == 403 and r.get("code") == "read_only", raw[:160])
    st, raw, r = post("/api/edit/delete_row", {
        "connection_id": cid, "schema": DB_NAME, "table": "users",
        "locator": {"id": 1}}, token=masked_tok)
    check("T6 masked 用户删除行接口 → 403", st == 403, raw[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid, "sql": "UPDATE users SET note='x' WHERE id=1"},
        token=ro_tok)
    check("T6 无 data:edit 的 real 用户 UPDATE → 403 read_only",
          st == 403 and r.get("code") == "read_only", raw[:160])
    r = post("/api/query", {"connection_id": cid,
                            "sql": "SELECT phone FROM users WHERE id=1"},
             token=ro_tok)[2]
    check("T6 无 data:edit 的 real 用户 SELECT 正常",
          r.get("ok") is True and (r.get("rows") or [[None]])[0][0] == PHONE1)
    r = post("/api/query", {
        "connection_id": cid, "sql": "UPDATE users SET note=note WHERE id=1"},
        token=real_tok)[2]
    check("T6 real 用户可执行 UPDATE", r.get("ok") is True, str(r)[:160])
    st, raw, r = post("/api/export", dict(base_export, format="csv"),
                      token=masked_tok)
    csv_masked_force = raw.decode("utf-8", "replace") if isinstance(raw, bytes) else str(raw)
    check("T6 masked 用户导出强制脱敏",
          st == 200 and m_phone in csv_masked_force and PHONE1 not in csv_masked_force and
          NAME1 not in csv_masked_force, csv_masked_force[:180])
    masked_sql2 = "/tmp/uv_sec_masked2.sql"
    try: _uvc_os.remove(masked_sql2)
    except OSError: pass
    st, raw, r = post("/api/backup/dump_sql", {
        "connection_id": cid, "schema": DB_NAME, "output_file": masked_sql2},
        token=masked_tok)
    ok_forced = False
    if r.get("ok") is True and _uvc_os.path.exists(masked_sql2):
        txt = open(masked_sql2, encoding="utf-8").read()
        ok_forced = (PHONE1 not in txt and ID1 not in txt and NAME1 not in txt and
                     m_phone in txt)
    check("T6 masked 用户备份强制脱敏", r.get("ok") is True and ok_forced, raw[:160])
    st, raw, r = post("/api/backup/uvb/data", {"path": uvb_path, "name": "users"},
                      token=masked_tok)
    check("T6 masked 用户读取原始 uvb 数据 → 403",
          st == 403 and r.get("code") == "read_only", raw[:160])
    st, raw, r = post("/api/mask/templates/scan", {
        "connection_id": cid, "schema": DB_NAME, "tables": ["users"]},
        token=masked_tok)
    check("T6 masked 用户扫描模板 → 403", st == 403, raw[:160])
    st, raw, r = post("/api/mask/templates/scan", {
        "connection_id": cid, "schema": DB_NAME, "tables": ["users"]},
        token=real_tok)
    check("T6 未授权 mask:manage 的 real 用户扫描模板 → 403",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/mask/templates/scan", {
        "connection_id": cid, "schema": DB_NAME, "tables": ["users"]},
        token=tmpl_tok)
    check("T6 获授权 mask:manage 的 real 用户可扫描模板",
          st == 200 and r.get("ok") is True, raw[:180])
    st, raw, r = post("/api/mask/templates/scan", {
        "connection_id": cid, "schema": DB_NAME, "tables": ["users"]},
        token=ro_tok)
    check("T6 未授权 mask:manage 的 real 用户（无 edit）扫描 → 403",
          st == 403, raw[:160])
    st, raw, r = get("/api/security/users", token=admin_tok)
    check("T6 admin 可列用户",
          st == 200 and r.get("ok") is True and r.get("count", 0) >= 5 and
          all("token" not in u for u in r.get("users") or []), raw[:200])
    st, raw, r = get("/api/security/users", token=real_tok)
    check("T6 real 列用户 → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/security/config", {"privacy_mode": True},
                      token=real_tok)
    check("T6 real 改安全配置 → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/security/users/delete", {"username": "admin1"},
                      token=admin_tok)
    # 强制登录后 local 登录默认开启：为防锁死，local 登录可用时允许删除最后一个
    # 管理员；删除后原 admin token 失效，用仍有效的 local token 重新建管理员继续后续用例。
    check("T6 local 登录开启时允许删除最后一个管理员",
          st == 200 and r.get("ok") is True and r.get("removed") is True, raw[:160])
    st, raw, r = post("/api/security/users", {"username": "admin1", "role": "admin"},
                      token=_local_token())
    admin_tok = r.get("token") or admin_tok
    TOK["admin1"] = admin_tok
    check("T6 重新创建管理员 admin1",
          st == 200 and r.get("ok") is True and bool(admin_tok), raw[:160])

    print("\n[T7] 授权用户操作隐私模式 + 全局隐私开关")
    st, raw, r = post("/api/privacy", {"enabled": True}, token=tmpl_tok)
    check("T7 授权 mask:manage 的用户可开启隐私模式",
          st == 200 and r.get("ok") is True and r.get("enabled") is True, raw[:160])
    r = post("/api/query", {"connection_id": cid,
                            "sql": "SELECT phone FROM users WHERE id=1"},
             token=real_tok)[2]
    check("T7 全局隐私模式下 real 用户查询也脱敏",
          r.get("ok") is True and (r.get("rows") or [[None]])[0][0] == m_phone,
          str(r)[:160])
    st, raw, r = post("/api/privacy", {"enabled": False}, token=real_tok)
    check("T7 未授权用户关闭隐私模式 → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/privacy", {"enabled": False}, token=admin_tok)
    check("T7 admin 关闭隐私模式", st == 200 and r.get("enabled") is False)
    r = post("/api/query", {"connection_id": cid,
                            "sql": "SELECT phone FROM users WHERE id=1"},
             token=real_tok)[2]
    check("T7 关闭后 real 用户恢复真实数据",
          r.get("ok") is True and (r.get("rows") or [[None]])[0][0] == PHONE1)
    r = post("/api/query", {"connection_id": cid,
                            "sql": "SELECT phone FROM users WHERE id=1"},
             token=masked_tok)[2]
    check("T7 masked 用户始终脱敏",
          r.get("ok") is True and (r.get("rows") or [[None]])[0][0] == m_phone)

    print("\n[T8] 模板/隐私参数校验")
    st, raw, r = post("/api/mask/templates/scan", {
        "connection_id": cid, "schema": DB_NAME, "tables": ["no_such"]},
        token=admin_tok)
    check("T8 扫描未知表 → bad_request",
          st in (200, 400) and r.get("ok") is False and
          r.get("code") == "bad_request", raw[:160])
    st, raw, r = post("/api/mask/templates", {
        "name": "bad_t", "spec": {
            "rules": [{"table": "users", "column": "phone",
                       "category": "bogus"}]}}, token=admin_tok)
    check("T8 保存非法 category 模板 → 400",
          st == 400 and r.get("ok") is False, raw[:160])
    st, raw, r = post("/api/mask/templates/activate", {"name": "no_such"},
                      token=admin_tok)
    check("T8 激活不存在模板 → 404",
          st == 404 and r.get("code") == "template_not_found", raw[:160])
    st, raw, r = post("/api/privacy", {"enabled": True, "template": "no_such"},
                      token=admin_tok)
    check("T8 隐私模式引用不存在模板 → 400 template_not_found",
          st == 400 and r.get("code") == "template_not_found", raw[:160])
    st, raw, r = post("/api/export", dict(base_export, format="csv",
                                          masked=True, mask_template="no_such"),
                      token=admin_tok)
    check("T8 导出引用不存在模板 → 400 template_not_found",
          st == 400 and r.get("code") == "template_not_found", raw[:160])


    print("\n[T9] 完整角色权限管理：自定义角色 / 登录密码 / DDL 权限")
    st, raw, r = get("/api/security/roles", token=admin_tok)
    role_map = {x["role"]: x for x in r.get("roles") or []}
    check("T9 roles 含 ddl 权限与全部权限清单",
          {"ddl:create", "ddl:alter", "ddl:drop", "ddl:maintenance"}.issubset(
              set(r.get("all_permissions") or [])) and
          "ddl:drop" in role_map.get("real", {}).get("permissions", []),
          raw[:240])
    st, raw, r = post("/api/security/roles", {
        "name": "analyst", "description": "只读分析师",
        "permissions": ["data:real"]}, token=admin_tok)
    check("T9 创建自定义角色 analyst",
          st == 200 and r.get("ok") is True and r.get("created") is True and
          (r.get("role") or {}).get("permissions") == ["data:real"], raw[:180])
    st, raw, r = post("/api/security/users", {
        "username": "analyst1", "role": "analyst"}, token=admin_tok)
    analyst_tok = r.get("token")
    check("T9 用户按角色动态获得权限",
          r.get("ok") is True and
          (r.get("user") or {}).get("permissions") == ["data:real"], raw[:180])
    st, raw, r = post("/api/security/roles", {
        "name": "analyst", "description": "可写分析师",
        "permissions": ["data:real", "data:edit"]}, token=admin_tok)
    check("T9 修改角色权限", r.get("ok") is True, raw[:160])
    r = post("/api/query", {
        "connection_id": cid,
        "sql": "UPDATE users SET note=note WHERE id=1"}, token=analyst_tok)[2]
    check("T9 角色权限更新后用户立即生效（可 UPDATE）",
          r.get("ok") is True, str(r)[:160])
    st, raw, r = post("/api/security/users", {
        "username": "badrole_user", "role": "no_such_role"}, token=admin_tok)
    check("T9 不存在的角色创建用户 → 400", st == 400, raw[:160])
    st, raw, r = post("/api/security/roles/delete", {"name": "analyst"},
                      token=admin_tok)
    check("T9 删除仍被使用的角色 → 400", st == 400, raw[:160])
    st, raw, r = post("/api/security/roles/delete", {"name": "admin"},
                      token=admin_tok)
    check("T9 删除内置角色 → 400", st == 400, raw[:180])
    st, raw, r = post("/api/security/roles", {
        "name": "masked", "permissions": ["data:edit"]}, token=admin_tok)
    check("T9 masked 内置角色不可授予 data:edit → 400", st == 400, raw[:180])

    # 密码登录 / 改密 / 登出轮换 token
    st, raw, r = post("/api/security/users", {
        "username": "pwuser", "role": "real", "password": "pass1234"},
        token=admin_tok)
    pw_tok = r.get("token")
    check("T9 创建带密码用户（接口不回明文密码）",
          r.get("ok") is True and (r.get("user") or {}).get("has_password") is True and
          "pass1234" not in raw.decode("utf-8", "replace"), raw[:180])
    st, raw, r = post("/api/auth/login", {"username": "pwuser",
                                          "password": "pass1234"})
    check("T9 账号密码登录成功换取 token",
          st == 200 and r.get("ok") is True and r.get("token") == pw_tok, raw[:160])
    st, raw, r = post("/api/auth/login", {"username": "pwuser",
                                          "password": "wrong"})
    check("T9 错误密码登录 → 401 invalid_credentials",
          st == 401 and r.get("code") == "invalid_credentials", raw[:160])
    st, raw, r = post("/api/security/password", {
        "old_password": "wrong", "new_password": "newpass1"}, token=pw_tok)
    check("T9 修改密码旧密码错误 → 403", st == 403, raw[:160])
    st, raw, r = post("/api/security/password", {
        "old_password": "pass1234", "new_password": "newpass1"}, token=pw_tok)
    check("T9 修改密码成功", st == 200 and r.get("ok") is True, raw[:160])
    st, raw, r = post("/api/auth/login", {"username": "pwuser",
                                          "password": "pass1234"})
    check("T9 旧密码不能登录", st == 401, raw[:160])
    st, raw, r = post("/api/auth/login", {"username": "pwuser",
                                          "password": "newpass1"})
    check("T9 新密码可登录", st == 200 and r.get("ok") is True, raw[:160])
    st, raw, r = post("/api/auth/logout", {}, token=pw_tok)
    check("T9 登出轮换 token",
          st == 200 and r.get("ok") is True and r.get("token_rotated") is True, raw[:160])
    st, raw, r = post("/api/query", {"connection_id": cid, "sql": "SELECT 1"},
                      token=pw_tok)
    check("T9 登出后旧 token → 401", st == 401, raw[:160])

    # DDL 权限细分配置
    st, raw, r = post("/api/security/users", {
        "username": "ddl_ro", "role": "real",
        "permissions": ["data:real"]}, token=admin_tok)
    ddl_ro_tok = r.get("token")
    st, raw, r = post("/api/query", {
        "connection_id": cid,
        "sql": "CREATE TABLE uv_sec_ddl1 (id INT PRIMARY KEY)"}, token=ddl_ro_tok)
    check("T9 无 ddl:create 执行 CREATE → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/create/table", {
        "connection_id": cid, "schema": DB_NAME,
        "table": "uv_sec_ddl1"}, token=ddl_ro_tok)
    check("T9 无 ddl:create 调用 /api/create → 403", st == 403, raw[:160])
    st, raw, r = post("/api/alter/table", {
        "connection_id": cid, "schema": DB_NAME, "table": "users"},
        token=ddl_ro_tok)
    check("T9 无 ddl:alter 调用 /api/alter → 403", st == 403, raw[:160])
    st, raw, r = post("/api/object/op", {
        "connection_id": cid, "op": "drop", "kind": "table",
        "schema": DB_NAME, "name": "users"}, token=ddl_ro_tok)
    check("T9 无 ddl:drop 调用 /api/object/op → 403", st == 403, raw[:160])
    st, raw, r = post("/api/maintenance", {
        "connection_id": cid, "schema": DB_NAME, "table": "users",
        "action": "analyze"}, token=ddl_ro_tok)
    check("T9 无 ddl:maintenance 调用 /api/maintenance → 403", st == 403, raw[:160])
    st, raw, r = post("/api/security/users", {
        "username": "ddl_create", "role": "real",
        "permissions": ["data:real", "ddl:create"]}, token=admin_tok)
    ddl_create_tok = r.get("token")
    r = post("/api/query", {
        "connection_id": cid,
        "sql": "CREATE TABLE uv_sec_ddl1 (id INT PRIMARY KEY, v VARCHAR(10))"},
        token=ddl_create_tok)[2]
    check("T9 仅 ddl:create 可 CREATE TABLE", r.get("ok") is True, str(r)[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid,
        "sql": "ALTER TABLE uv_sec_ddl1 ADD COLUMN x INT"}, token=ddl_create_tok)
    check("T9 仅 ddl:create 不可 ALTER → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid,
        "sql": "DROP TABLE uv_sec_ddl1"}, token=ddl_create_tok)
    check("T9 仅 ddl:create 不可 DROP → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/security/users", {
        "username": "ddl_alter", "role": "real",
        "permissions": ["data:real", "ddl:alter"]}, token=admin_tok)
    ddl_alter_tok = r.get("token")
    r = post("/api/query", {
        "connection_id": cid,
        "sql": "ALTER TABLE uv_sec_ddl1 ADD COLUMN x INT"},
        token=ddl_alter_tok)[2]
    check("T9 仅 ddl:alter 可 ALTER TABLE", r.get("ok") is True, str(r)[:160])
    st, raw, r = post("/api/object/op", {
        "connection_id": cid, "op": "drop", "kind": "table",
        "schema": DB_NAME, "name": "uv_sec_ddl1"}, token=ddl_alter_tok)
    check("T9 仅 ddl:alter 不可 DROP 表 → 403", st == 403, raw[:160])
    st, raw, r = post("/api/security/users", {
        "username": "ddl_drop", "role": "real",
        "permissions": ["data:real", "ddl:drop"]}, token=admin_tok)
    ddl_drop_tok = r.get("token")
    st, raw, r = post("/api/object/op", {
        "connection_id": cid, "op": "drop", "kind": "table",
        "schema": DB_NAME, "name": "uv_sec_ddl1"}, token=ddl_drop_tok)
    check("T9 仅 ddl:drop 可 DROP 表（/api/object/op）",
          st == 200 and r.get("ok") is True, raw[:160])
    st, raw, r = post("/api/query", {
        "connection_id": cid,
        "sql": "CREATE TABLE uv_sec_ddl2 (id INT PRIMARY KEY)"},
        token=ddl_drop_tok)
    check("T9 仅 ddl:drop 不可 CREATE → 403 forbidden",
          st == 403 and r.get("code") == "forbidden", raw[:160])
    st, raw, r = post("/api/security/users", {
        "username": "ddl_maint", "role": "real",
        "permissions": ["data:real", "ddl:maintenance"]}, token=admin_tok)
    ddl_maint_tok = r.get("token")
    st, raw, r = post("/api/maintenance", {
        "connection_id": cid, "schema": DB_NAME, "table": "users",
        "action": "analyze"}, token=ddl_maint_tok)
    check("T9 仅 ddl:maintenance 可 ANAYLZE 表",
          st == 200 and r.get("ok") is True, raw[:180])
    st, raw, r = post("/api/security/users", {
        "username": "ddl_create", "role": "real",
        "permissions": ["data:real", "ddl:create"],
        "password": "ddlpass"}, token=admin_tok)
    check("T9 更新已有用户保留角色/权限/密码",
          r.get("ok") is True and (r.get("user") or {}).get("has_password") is True,
          raw[:160])

finally:
    cleanup(cid, admin_cid)

print(f"\nPASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败用例:", FAIL)
    sys.exit(1)
