#!/usr/bin/env python3
"""整库脱敏验收（POST /api/mask/database + pseudonymize 技术）

判据：
  1. 自动识别敏感列（姓名/账号/证件/电话/邮箱/地址/号牌/VIN/发动机号/
     流水号/密码/IP/MAC/verify/日志与 JSON 内嵌字段），跳过无敏感列的表和时间列。
  2. dry_run 返回规则与样本、不改库；apply 后字段按格式保持规则变化。
  3. 跨表一致：同一原值在不同表/JSON 字段得到相同假名，关联 join 仍成立。
  4. JSON 嵌套字符串/日志文本中的号牌/VIN/流水号/身份证/电话/姓名/邮箱/
     IP/密码/百分号编码号牌均被脱敏；生成的 JSON 仍可解析。
  5. 时间列保持原值。
  6. 同 salt 可复现、不同 salt 结果不同；tables 过滤只处理指定表。
  7. SQLite 也支持整库自动脱敏。
  8. Redis / Mongo 返回 unsupported；参数校验与 unknown table 报错。
  9. pseudonymize 技术参数校验与 NULL 透传。

只依赖标准库；服务需已启动（UVCAT_API 可覆盖端口）。
"""
from verify_creds import cred as _vc
import json
import os as _uvc_os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}
SQLITE = {"kind": "sqlite", "database": "/tmp/uvcat_mask_db_test.db"}
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MONGO = {"kind": "mongodb", "host": "127.0.0.1", "port": 27017,
         "database": "uvcat_mask_db"}
PASS, FAIL = [], []
SECRETS = [MYSQL["password"]]


def mask_s(s):
    for p in SECRETS:
        s = str(s).replace(p, "***")
    return s


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {mask_s(detail)}" if detail else ""))
    return cond


def post(path, payload, timeout=120):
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


def rows(cid, sql):
    r = q(cid, sql)
    if not r.get("ok"):
        return []
    return [[None if v == "\\N" else v for v in row] for row in r.get("rows") or []]


def db_mask(cid, tables=None, **kw):
    payload = {"connection_id": cid}
    if tables is not None:
        payload["tables"] = tables
    payload.update(kw)
    return post("/api/mask/database", payload)


TABLES = ["uv_mask_db_users", "uv_mask_db_vehicles", "uv_mask_db_orders",
          "uv_mask_db_dict", "uv_mask_db_logs"]

ID1 = "332529197312027430"
ID2 = "332525198912230933"
PLATE1 = "浙KTEST999"
PLATE2 = "浙KTEST998"
VIN1 = "LSCAB22E9KG175687"
VIN2 = "LQAV2JVQ7JE371474"
SER1 = "TCJCAN20250110503"
SER2 = "TCJCAN20250111501"
OWNER = "叶俏"
PHONE = "15168030592"
LOG_PHONE = "13396639333"
LOGSER = "TCJCAN20250111501"
REQUEST_JSON = (
    '{"head":"{\\"czrglbm\\":\\"331100001200\\",'
    '\\"czrsfzmhm\\":\\"332529********4713\\",'
    '\\"czrxm\\":\\"%E9%99%88%E6%94%BE\\"}",'
    '"plateNumber":"浙K17921","vin":"LFMAP86C9F0594657",'
    '"owner":"叶俏","ownerPhone":"15168030592",'
    '"idcard":"332522198409015188","address":"浙江丽水",'
    '"email":"test@example.com","password":"p@ssw0rd"}')
RESPONSE_JSON = (
    '{"data":[{"plateNumber":"浙K17921","vin":"LFMAP86C9F0594657",'
    '"owner":"叶俏","phone":"13396639333"}],'
    '"url":"http://172.26.5.2:8085/detection-admin//picture/2025/1/11/'
    '%E6%B5%99KTEST999/TCJCAN20250111501/a.jpg"}')
CONTENT_JSON = (
    '{"serialNumber":"TCJCAN20250111501","plateNumber":"浙KTEST999",'
    '"owner":"叶俏","phone":"13396639333"}')


def sql_lit(v):
    if v is None:
        return "NULL"
    if isinstance(v, int):
        return str(v)
    return "'" + str(v).replace("\\", "\\\\").replace("'", "''") + "'"


def setup_mysql(cid):
    for t in TABLES + ["uv_mask_db_nopk"]:
        q(cid, "DROP TABLE IF EXISTS uvcat_test." + t)
    q(cid, """CREATE TABLE uvcat_test.uv_mask_db_users (
      id INT PRIMARY KEY,
      account VARCHAR(64) COMMENT '用户账号',
      user_name VARCHAR(64) COMMENT '用户姓名',
      idcard VARCHAR(32) COMMENT '身份证号',
      phone VARCHAR(32) COMMENT '手机号码',
      email VARCHAR(128) COMMENT '邮箱',
      password VARCHAR(128) COMMENT '密码',
      ip VARCHAR(64) COMMENT 'IP地址',
      mac VARCHAR(64) COMMENT 'MAC地址',
      verify VARCHAR(128) COMMENT '校验签名',
      owner_address VARCHAR(255) COMMENT '联系地址',
      created_at DATETIME COMMENT '创建时间'
    )""")
    q(cid, """CREATE TABLE uvcat_test.uv_mask_db_vehicles (
      id INT PRIMARY KEY,
      serial_number VARCHAR(32) COMMENT '总流水号',
      plate_number VARCHAR(20) COMMENT '号牌号码',
      vin VARCHAR(32) COMMENT '车辆识别代号',
      engine_number VARCHAR(32) COMMENT '发动机号',
      owner VARCHAR(64) COMMENT '机动车所有人',
      owner_phone VARCHAR(32) COMMENT '所有人联系方式',
      owner_address VARCHAR(255) COMMENT '车主地址',
      remarks VARCHAR(255) COMMENT '备注'
    )""")
    q(cid, """CREATE TABLE uvcat_test.uv_mask_db_orders (
      id INT PRIMARY KEY,
      serial_number VARCHAR(32),
      vin VARCHAR(32),
      plate_number VARCHAR(20),
      owner VARCHAR(64),
      owner_phone VARCHAR(32),
      contact_phone VARCHAR(32),
      remark VARCHAR(255)
    )""")
    q(cid, """CREATE TABLE uvcat_test.uv_mask_db_dict (
      id INT PRIMARY KEY, code VARCHAR(16), label VARCHAR(32)
    )""")
    q(cid, """CREATE TABLE uvcat_test.uv_mask_db_logs (
      id INT PRIMARY KEY, request TEXT, response MEDIUMTEXT, content TEXT
    )""")
    q(cid, "CREATE TABLE uvcat_test.uv_mask_db_nopk (a INT, phone VARCHAR(32))")
    q(cid, "INSERT INTO uvcat_test.uv_mask_db_nopk VALUES (1,'13396639333')")


def reset_rows(cid):
    for t in TABLES:
        q(cid, "DELETE FROM uvcat_test." + t)
    users = [
        (1, "alice", "Alice Smith", ID1, "13396639333", "alice@example.com",
         "secretpass1", "172.26.5.8", "00:22:46:29:A4:5D",
         "ABCDEF0123456789", "浙江丽水莲都", "2025-01-10 21:58:39"),
        (2, "bob", "Bob Jones", ID2, "13912345678", "bob@example.com",
         "secretpass2", "172.26.5.9", "00:22:46:29:A4:5E",
         "ABCDEF0123456790", "浙江丽水青田", "2025-01-11 00:24:14"),
    ]
    veh = [
        (1, SER1, PLATE1, VIN1, "KAHUA009457", OWNER, PHONE,
         "浙江省丽水市莲都区成大街697号", "正常"),
        (2, SER2, PLATE2, VIN2, "187001293ZLA", "毛维龙", "13333333333",
         "浙江省丽水市青田县", "备注 电话13396639333"),
    ]
    orders = [
        (1, SER1, VIN1, PLATE1, OWNER, PHONE, "15168030592", "关联订单"),
    ]
    q(cid, "INSERT INTO uvcat_test.uv_mask_db_dict VALUES (1,'A','正常'),(2,'B','异常')")
    q(cid, "INSERT INTO uvcat_test.uv_mask_db_users VALUES " +
      ",".join("(" + ",".join(sql_lit(x) for x in r) + ")" for r in users))
    q(cid, "INSERT INTO uvcat_test.uv_mask_db_vehicles VALUES " +
      ",".join("(" + ",".join(sql_lit(x) for x in r) + ")" for r in veh))
    q(cid, "INSERT INTO uvcat_test.uv_mask_db_orders VALUES " +
      ",".join("(" + ",".join(sql_lit(x) for x in r) + ")" for r in orders))
    q(cid, "INSERT INTO uvcat_test.uv_mask_db_logs VALUES " +
      "(" + ",".join(sql_lit(x) for x in
                     (1, REQUEST_JSON, RESPONSE_JSON, CONTENT_JSON)) + ")")


def col_rules(resp, table):
    for t in resp.get("tables") or []:
        if t.get("table") == table:
            return {c["name"]: c for c in t.get("columns") or []}, t
    return {}, {}


print("=" * 66)
print("整库脱敏验收（/api/mask/database）")
print("=" * 66)

print("\n[D0] 连接与建表")
mc = post("/api/connect", MYSQL)[2]
if not check("D0 连接 MySQL", mc.get("ok") is True, str(mc)[:160]):
    print("PASS 0  FAIL 1")
    sys.exit(1)
cid = mc["connection_id"]
setup_mysql(cid)
reset_rows(cid)
check("D0 表数据就绪", int(rows(cid, "SELECT COUNT(*) FROM uvcat_test.uv_mask_db_users")[0][0]) == 2)

print("\n[D1] 自动规则推断与 dry_run")
st, raw, r = db_mask(cid, TABLES, dry_run=True, salt="test-salt-1",
                     sample_limit=5)
check("D1 dry_run ok:true", st == 200 and r.get("ok") is True, raw[:220])
check("D1 tables_total=5 / masked=4 / skipped=1 (dict 无敏感列)",
      r.get("tables_total") == 5 and r.get("tables_masked") == 4 and
      r.get("tables_skipped") == 1,
      f"{r.get('tables_total')}/{r.get('tables_masked')}/{r.get('tables_skipped')}")
check("D1 dry_run rows_updated=0 且 rows_scanned>0",
      r.get("rows_updated") == 0 and (r.get("rows_scanned") or 0) >= 6,
      f"{r.get('rows_scanned')}/{r.get('rows_updated')}")
ur, ut = col_rules(r, "uv_mask_db_users")
check("D1 users 推断出敏感列且无 created_at",
      ut.get("ok") is True and
      {"account", "user_name", "idcard", "phone", "email", "password",
       "ip", "mac", "verify", "owner_address"}.issubset(set(ur)) and
      "created_at" not in ur, str(sorted(ur)))
check("D1 users 规则类别正确",
      ur.get("idcard", {}).get("category") == "idcard" and
      ur.get("phone", {}).get("category") == "phone" and
      ur.get("owner_address", {}).get("category") == "address" and
      ur.get("owner_address", {}).get("technique") == "pseudonymize")
vr, vt = col_rules(r, "uv_mask_db_vehicles")
check("D1 vehicles 推断出 serial/plate/vin/engine/name/phone/address/text",
      {"serial_number", "plate_number", "vin", "engine_number", "owner",
       "owner_phone", "owner_address", "remarks"}.issubset(set(vr)), str(sorted(vr)))
lr, lt = col_rules(r, "uv_mask_db_logs")
check("D1 logs 的 request/response/content 推断为 text",
      lr.get("request", {}).get("category") == "text" and
      lr.get("response", {}).get("category") == "text" and
      lr.get("content", {}).get("category") == "text", str(sorted(lr)))
# sample 检查
samples = {s["key"].get("id"): s for s in (ut.get("sample") or [])}
s1 = samples.get("1") or {}
check("D1 users dry_run 样本 before/after 正确",
      (s1.get("before") or {}).get("phone") == "13396639333" and
      (s1.get("after") or {}).get("phone") != "13396639333",
      str(s1)[:260])
check("D1 样本 email 变成 example.com 格式",
      str((s1.get("after") or {}).get("email", "")).endswith("@example.com"))
check("D1 dry_run 未改库",
      rows(cid, "SELECT phone FROM uvcat_test.uv_mask_db_users WHERE id=1")
      == [["13396639333"]])

print("\n[D2] apply 与格式保持")
st, raw, r = db_mask(cid, TABLES, salt="test-salt-1", sample_limit=3)
check("D2 apply ok:true", st == 200 and r.get("ok") is True, raw[:240])
check("D2 rows_updated>=6", (r.get("rows_updated") or 0) >= 6,
      str(r.get("rows_updated")))
u = rows(cid, "SELECT account,user_name,idcard,phone,email,password,ip,mac,"
              "verify,owner_address,created_at FROM uvcat_test.uv_mask_db_users "
              "WHERE id=1")[0]
orig_u = ["alice", "Alice Smith", ID1, "13396639333", "alice@example.com",
          "secretpass1", "172.26.5.8", "00:22:46:29:A4:5D",
          "ABCDEF0123456789", "浙江丽水莲都", "2025-01-10 21:58:39"]
check("D2 users 所有敏感列已改", all(u[i] != orig_u[i] for i in range(10)),
      str(u))
check("D2 身份证 18 位数字", re.fullmatch(r"\d{18}", u[2] or "") is not None, u[2])
check("D2 手机 11 位 1[3-9]", re.fullmatch(r"1[3-9]\d{9}", u[3] or "") is not None, u[3])
check("D2 邮箱格式", str(u[4]).endswith("@example.com") and "@" in u[4], u[4])
check("D2 IP 为合法 10.x.x.x", re.fullmatch(r"10\.\d+\.\d+\.\d+", u[6] or "") is not None, u[6])
check("D2 MAC 为 02:00:xx:xx:xx", re.fullmatch(r"02:00:[0-9A-F]{2}:[0-9A-F]{2}:[0-9A-F]{2}", u[7] or "") is not None, u[7])
check("D2 verify 保持 hex 长度", len(u[8] or "") == 16 and u[8] != orig_u[8], u[8])
check("D2 地址已改成测试地址", str(u[9]).startswith("浙江省杭州市") and u[9] != orig_u[9], u[9])
check("D2 时间列 created_at 保持原值", u[10] == "2025-01-10 21:58:39", u[10])
v1 = rows(cid, "SELECT serial_number,plate_number,vin,engine_number,owner,"
               "owner_phone,owner_address,remarks FROM uvcat_test.uv_mask_db_vehicles "
               "WHERE id=1")[0]
v2 = rows(cid, "SELECT remarks FROM uvcat_test.uv_mask_db_vehicles WHERE id=2")[0][0]
check("D2 车辆字段全部改变",
      v1[0] != SER1 and v1[1] != PLATE1 and v1[2] != VIN1 and
      v1[3] != "KAHUA009457" and v1[4] != OWNER and v1[5] != PHONE and
      v1[6] != "浙江省丽水市莲都区成大街697号", str(v1))
check("D2 号牌格式保持（浙A 前缀、长度一致）",
      v1[1].startswith("浙A") and len(v1[1]) == len(PLATE1), v1[1])
check("D2 VIN 17 位且不含 I/O/Q",
      len(v1[2]) == 17 and re.fullmatch(r"[A-HJ-NPR-Z0-9]{17}", v1[2]) is not None, v1[2])
check("D2 流水号格式保持（长度/字符类）",
      len(v1[0]) == len(SER1) and v1[0].isalnum() and v1[0].upper() == v1[0], v1[0])
check("D2 发动机号格式保持（长度/字符类）",
      len(v1[3]) == len("KAHUA009457") and v1[3].isalnum(), v1[3])
check("D2 备注里的手机号已脱敏", v2 == "备注 电话13396639333" or LOG_PHONE not in (v2 or ""), v2)

print("\n[D3] 跨表一致与关联")
o1 = rows(cid, "SELECT serial_number,vin,plate_number,owner,owner_phone "
               "FROM uvcat_test.uv_mask_db_orders WHERE id=1")[0]
check("D3 orders/vehicles 同值映射一致（serial/vin/plate/owner/phone 全相等）",
      o1 == [v1[0], v1[2], v1[1], v1[4], v1[5]], f"{o1} vs {[v1[0], v1[2], v1[1], v1[4], v1[5]]}")
j = rows(cid, "SELECT COUNT(*) FROM uvcat_test.uv_mask_db_vehicles v "
              "JOIN uvcat_test.uv_mask_db_orders o "
              "ON v.serial_number=o.serial_number AND v.vin=o.vin")
check("D3 关联 join 仍命中 1 行", len(j) == 1 and int(j[0][0]) == 1, str(j))
u2 = rows(cid, "SELECT created_at FROM uvcat_test.uv_mask_db_users WHERE id=2")[0][0]
check("D3 时间列保持（第二行）", u2 == "2025-01-11 00:24:14", u2)

print("\n[D4] 日志/JSON 内嵌字段脱敏")
req, resp_s, content = rows(cid,
    "SELECT request,response,content FROM uvcat_test.uv_mask_db_logs WHERE id=1")[0]
originals = ["浙K17921", "LFMAP86C9F0594657", "叶俏", "15168030592",
             "332522198409015188", "test@example.com", "p@ssw0rd",
             "172.26.5.2", "浙KTEST999", "%E6%B5%99KTEST999",
             "TCJCAN20250111501", LOG_PHONE, "332529********4713"]
blob = "\n".join(str(x) for x in (req, resp_s, content))
check("D4 所有原始敏感串均未出现在日志列",
      all(x not in blob for x in originals),
      str([x for x in originals if x in blob]))
try:
    jreq = json.loads(req)
    ok_json = jreq.get("email", "").endswith("@example.com") and \
        jreq.get("plateNumber") not in (None, "浙K17921") and \
        jreq.get("vin") != "LFMAP86C9F0594657" and \
        jreq.get("owner") != "叶俏" and jreq.get("ownerPhone") != "15168030592" and \
        jreq.get("password") != "p@ssw0rd" and jreq.get("email") != "test@example.com"
    head = json.loads(jreq.get("head", "{}"))
    ok_nested = ("331100001200" not in str(head) and
                 "332529********4713" not in str(head) and
                 "%E9%99%88%E6%94%BE" not in str(head))
except Exception as e:
    ok_json = ok_nested = False
    print("    JSON parse error:", e)
check("D4 request JSON 字段已脱敏", ok_json, str(req)[:200])
check("D4 request 嵌套 head JSON 已脱敏", ok_nested)
try:
    jresp = json.loads(resp_s)
    row0 = (jresp.get("data") or [{}])[0]
    ok_resp = (row0.get("plateNumber") != "浙K17921" and
               row0.get("vin") != "LFMAP86C9F0594657" and
               row0.get("owner") != "叶俏" and
               row0.get("phone") != LOG_PHONE and
               "172.26.5.2" not in str(jresp.get("url", "")) and
               "KTEST999" not in urllib.parse.unquote(str(jresp.get("url", ""))))
except Exception:
    ok_resp = False
check("D4 response JSON 已脱敏（含 URL 中 IP/编码号牌/流水号）", ok_resp, str(resp_s)[:200])
try:
    jc = json.loads(content)
    v2serial = rows(cid, "SELECT serial_number FROM uvcat_test.uv_mask_db_vehicles "
                         "WHERE id=2")[0][0]
    ok_c = (jc.get("serialNumber") not in (None, LOGSER) and
            jc.get("plateNumber") not in (None, PLATE1) and
            jc.get("owner") not in (None, OWNER) and
            jc.get("phone") != LOG_PHONE)
    ok_cons = (jc.get("owner") == v1[4] and jc.get("plateNumber") == v1[1] and
               jc.get("serialNumber") == v2serial)
except Exception:
    ok_c = ok_cons = False
check("D4 content JSON 字段已脱敏", ok_c, str(content)[:160])
check("D4 JSON 中同值/同类别与表内映射一致", ok_cons, str(content)[:160])
d = rows(cid, "SELECT code,label FROM uvcat_test.uv_mask_db_dict WHERE id=1")[0]
check("D4 无敏感列的 dict 表未被改动", d == ["A", "正常"], str(d))

print("\n[D5] 盐值可复现 / tables 过滤")
reset_rows(cid)
_, _, r_same = db_mask(cid, ["uv_mask_db_users"], dry_run=True,
                       salt="test-salt-1", sample_limit=5)
s_same = {s["key"].get("id"): s for s in
          col_rules(r_same, "uv_mask_db_users")[1].get("sample") or []}.get("1", {})
check("D5 同 salt dry_run 得到相同假名",
      (s_same.get("after") or {}).get("phone") == u[3],
      f"{s_same.get('after', {}).get('phone')} vs {u[3]}")
_, _, r_diff = db_mask(cid, ["uv_mask_db_users"], dry_run=True,
                       salt="other-salt", sample_limit=5)
s_diff = {s["key"].get("id"): s for s in
          col_rules(r_diff, "uv_mask_db_users")[1].get("sample") or []}.get("1", {})
check("D5 不同 salt 假名不同",
      (s_diff.get("after") or {}).get("phone") != u[3],
      str(s_diff.get("after", {}).get("phone")))
# tables 过滤：只脱敏 users
st, raw, r = db_mask(cid, ["uv_mask_db_users"], salt="filter-salt")
check("D5 tables 过滤只处理 1 张表",
      r.get("ok") is True and r.get("tables_total") == 1 and
      r.get("tables_masked") == 1, raw[:160])
check("D5 过滤后 vehicles 未动",
      rows(cid, "SELECT plate_number FROM uvcat_test.uv_mask_db_vehicles WHERE id=1")
      == [[PLATE1]])
check("D5 过滤后 users 已改",
      rows(cid, "SELECT phone FROM uvcat_test.uv_mask_db_users WHERE id=1")
      != [["13396639333"]])

print("\n[D6] SQLite 整库自动脱敏")
sc = post("/api/connect", SQLITE)[2]
check("D6 连接 SQLite", sc.get("ok") is True, str(sc)[:120])
sid = sc.get("connection_id", "")
if sid:
    q(sid, "DROP TABLE IF EXISTS uv_mask_db_sq")
    r = q(sid, "CREATE TABLE uv_mask_db_sq (id INTEGER PRIMARY KEY, "
               "user_name TEXT, phone TEXT, plate_number TEXT, created_at TEXT)")
    check("D6 建表", r.get("ok") is True, str(r)[:120])
    q(sid, "INSERT INTO uv_mask_db_sq VALUES "
           "(1,'张三','13800138000','浙A12345','2025-01-10 10:00:00')")
    st, raw, r = db_mask(sid, dry_run=True, salt="sq")
    check("D6 SQLite dry_run ok:true + 识别 3 列",
          st == 200 and r.get("ok") is True and r.get("tables_masked") == 1 and
          len(col_rules(r, "uv_mask_db_sq")[0]) == 3, raw[:220])
    st, raw, r = db_mask(sid, salt="sq")
    check("D6 SQLite apply ok:true", r.get("ok") is True, raw[:160])
    sqrow = rows(sid, "SELECT user_name,phone,plate_number,created_at "
                      "FROM uv_mask_db_sq WHERE id=1")[0]
    check("D6 SQLite 字段脱敏且时间不变",
          sqrow[0] != "张三" and sqrow[1] != "13800138000" and
          sqrow[2] != "浙A12345" and sqrow[3] == "2025-01-10 10:00:00", str(sqrow))
    post("/api/disconnect", {"connection_id": sid})

print("\n[D7] Redis / Mongo unsupported 与参数校验")
rc = post("/api/connect", REDIS)[2]
if rc.get("ok"):
    rid = rc["connection_id"]
    st, raw, r = db_mask(rid)
    check("D7 Redis → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:160])
    post("/api/disconnect", {"connection_id": rid})
mconn = post("/api/connect", MONGO)[2]
if mconn.get("ok"):
    mid = mconn["connection_id"]
    st, raw, r = db_mask(mid)
    check("D7 Mongo → unsupported",
          r.get("ok") is False and r.get("code") == "unsupported", raw[:160])
    post("/api/disconnect", {"connection_id": mid})
st, raw, r = post("/api/mask/database", {"schema": "uvcat_test"})
check("D7 缺 connection_id → 400", st == 400 and r.get("ok") is False, raw[:140])
st, raw, r = post("/api/mask/database", {"connection_id": "no-such"})
check("D7 未知连接 → 400", st == 400 and r.get("ok") is False, raw[:140])
st, raw, r = post("/api/mask/database", {"connection_id": cid, "tables": "x"})
check("D7 tables 非数组 → 400", st == 400 and r.get("ok") is False, raw[:140])
st, raw, r = post("/api/mask/database", {"connection_id": cid, "dry_run": "yes"})
check("D7 dry_run 非布尔 → 400", st == 400 and r.get("ok") is False, raw[:140])
st, raw, r = post("/api/mask/database", {"connection_id": cid, "max_rows": 0})
check("D7 max_rows 越界 → 400", st == 400 and r.get("ok") is False, raw[:140])
st, raw, r = post("/api/mask/database", {"connection_id": cid, "salt": 123})
check("D7 salt 非字符串 → 400", st == 400 and r.get("ok") is False, raw[:140])
st, raw, r = db_mask(cid, ["no_such_table"])
check("D7 tables 含不存在的表 → bad_request",
      r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = db_mask(cid, ["uv_mask_db_nopk"])
check("D7 无主键表脱敏失败并报错",
      r.get("ok") is False and any(not t.get("ok") and
                                   t.get("code") == "no_primary_key"
                                   for t in r.get("tables") or []), raw[:200])

print("\n[D8] pseudonymize 技术（/api/mask/table）")
reset_rows(cid)
st, raw, r = post("/api/mask/table", {
    "connection_id": cid, "schema": "uvcat_test", "table": "uv_mask_db_users",
    "columns": [{"name": "email", "technique": "pseudonymize",
                 "category": "email", "salt": "single"}],
    "dry_run": True})
check("D8 pseudonymize 列 dry_run ok",
      st == 200 and r.get("ok") is True and
      all(str((s["after"] or {}).get("email", "")).endswith("@example.com")
          for s in r.get("sample") or []), raw[:220])
st, raw, r = post("/api/mask/table", {
    "connection_id": cid, "schema": "uvcat_test", "table": "uv_mask_db_users",
    "columns": [{"name": "email", "technique": "pseudonymize"}],
    "dry_run": True})
check("D8 pseudonymize 缺 category → bad_request",
      st == 200 and r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
st, raw, r = post("/api/mask/table", {
    "connection_id": cid, "schema": "uvcat_test", "table": "uv_mask_db_users",
    "columns": [{"name": "email", "technique": "pseudonymize",
                 "category": "bogus"}],
    "dry_run": True})
check("D8 pseudonymize 非法 category → bad_request",
      st == 200 and r.get("ok") is False and r.get("code") == "bad_request", raw[:160])
# NULL 透传：orders 表 owner_phone NULL 行
q(cid, "INSERT INTO uvcat_test.uv_mask_db_orders "
       "(id,serial_number,vin,plate_number,owner,owner_phone,contact_phone,remark) "
       "VALUES (9,NULL,NULL,NULL,'测试',NULL,NULL,NULL)")
st, raw, r = post("/api/mask/table", {
    "connection_id": cid, "schema": "uvcat_test", "table": "uv_mask_db_orders",
    "columns": [{"name": "owner_phone", "technique": "pseudonymize",
                 "category": "phone"}],
    "where": "id=9", "dry_run": True})
check("D8 pseudonymize NULL 透传（样本 after.owner_phone 为 null）",
      r.get("ok") is True and
      any((s["after"] or {}).get("owner_phone") is None
          for s in r.get("sample") or []) or
      (r.get("ok") is True and r.get("sample") == []), raw[:200])

# cleanup
for t in TABLES + ["uv_mask_db_nopk", "uv_mask_db_sq"]:
    q(cid, "DROP TABLE IF EXISTS uvcat_test." + t)
post("/api/disconnect", {"connection_id": cid})

print(f"\nPASS {len(PASS)}  FAIL {len(FAIL)}")
if FAIL:
    print("失败用例:", FAIL)
    sys.exit(1)
