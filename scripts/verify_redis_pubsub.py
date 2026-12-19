#!/usr/bin/env python3
"""Redis Pub/Sub 验收（发布 / 订阅 / 频道列表）

对标 Navicat 的 Pub/Sub 面板：
  - POST /api/redis/publish {connection_id, channel, message}
  → PUBLISH，回 receivers 数量。
  - POST /api/redis/subscribe {connection_id, channels[]|patterns[],
    timeout_ms?, max_messages?}
  → 在一段有界时间窗口内订阅并收集推送消息（独立连接，不占用原会话）。
  - GET /api/redis/channels?connection_id=&pattern=*
  → PUBSUB CHANNELS 列表。

覆盖：
  1. 控制台订阅 + 另一会话发布，收到频道名与消息（含空格/引号/中文）。
  2. 无订阅者时 publish receivers=0；有订阅者时 >=1。
  3. PSUBSCRIBE 模式订阅收到真实频道名（from_pattern=true）。
  4. 时间窗口内无消息 → ok:true、messages=[]、timed_out=true。
  5. max_messages 收满即停（timed_out=false）。
  6. GET /api/redis/channels 列出、过滤活跃频道；退订后消失。
  7. 参数校验 / 非 Redis 连接 400 unsupported / 未知连接 400。

只依赖标准库；需要本地 redis:6379（不可用时套件级 SKIP）。
"""
from verify_creds import cred as _vc
import json
import sys
import threading
import time
import urllib.error
import urllib.request

import os as _uvc_os
API = _uvc_os.environ.get("UVCAT_API", "http://127.0.0.1:8730")
REDIS = {"kind": "redis", "host": "127.0.0.1", "port": 6379}
MYSQL = {"kind": "mysql", "host": "127.0.0.1", "port": 3306, "user": "dev",
         "password": _vc("UVCAT_MYSQL_PASSWORD"), "database": "uvcat_test"}

PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" +
          (f"  {detail}" if detail else ""))
    return cond


def _request(path, payload=None, method=None, timeout=30):
    if isinstance(payload, bytes):
        data = payload
    elif isinstance(payload, str):
        data = payload.encode("utf-8")
    else:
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


def post(path, payload, timeout=40):
    return _request(path, payload, "POST", timeout)


def get(path):
    return _request(path, None, "GET")


def q(cid, cmd):
    return post("/api/query", {"connection_id": cid, "sql": cmd})[2]


def subscribe(cid, **kw):
    payload = {"connection_id": cid}
    payload.update(kw)
    return post("/api/redis/subscribe", payload, timeout=40)


def publish(cid, channel, message):
    return post("/api/redis/publish", {"connection_id": cid,
                                       "channel": channel, "message": message})


def channels(cid, pattern=None):
    path = "/api/redis/channels?connection_id=" + cid
    if pattern is not None:
        import urllib.parse
        path += "&pattern=" + urllib.parse.quote(pattern)
    return get(path)


def wait_channel_subscribed(cid, channel, timeout=3.0):
    """等待频道在 PUBSUB CHANNELS 中出现（订阅是并发线程建立的）。"""
    end = time.time() + timeout
    while time.time() < end:
        _, _, b = channels(cid, channel)
        if channel in (b.get("channels") or []):
            return True
        time.sleep(0.05)
    return False


print("=" * 66)
print("Redis Pub/Sub 验收")
print("=" * 66)

rc = post("/api/connect", REDIS)[2]
if not rc.get("ok"):
    print("  [SKIP] 无法连接 Redis（服务未启动）")
    print("SKIP 无法连接 Redis（服务未启动）")
    print("PASS 0  FAIL 0  SKIP 1")
    sys.exit(0)
cid = rc["connection_id"]

# ---------- R1 发布/订阅 ----------
print("\n[R1] 频道订阅与发布")
CH_A = "uv_rps_test_a"
res_holder = {}


def do_sub():
    res_holder["r1"] = subscribe(cid, channels=[CH_A], timeout_ms=3000,
                                 max_messages=2)[2]


t = threading.Thread(target=do_sub)
t.start()
subscribed = wait_channel_subscribed(cid, CH_A, 2.5)
check("R1 订阅建立后频道出现在 /api/redis/channels", subscribed)
st, raw, r = channels(cid, "uv_rps_test_*")
check("R1 channels 通配过滤",
      r.get("ok") is True and CH_A in (r.get("channels") or []), raw[:200])

st1, raw1, p1 = publish(cid, CH_A, 'hello world "quoted" 中文')
check("R1 publish ok:true receivers>=1",
      st1 == 200 and p1.get("ok") is True and (p1.get("receivers") or 0) >= 1,
      raw1[:200])
st2, raw2, p2 = publish(cid, CH_A, "second msg")
check("R1 第二次 publish receivers>=1",
      p2.get("ok") is True and (p2.get("receivers") or 0) >= 1, raw2[:160])
t.join(timeout=6)
r1 = res_holder.get("r1") or {}
msgs = r1.get("messages") or []
check("R1 subscribe ok:true 收到 2 条",
      r1.get("ok") is True and len(msgs) == 2 and
      r1.get("timed_out") is False, str(r1)[:240])
check("R1 消息内容/频道/中文/引号完整",
      msgs and msgs[0].get("channel") == CH_A and
      msgs[0].get("message") == 'hello world "quoted" 中文' and
      msgs[1].get("message") == "second msg", str(msgs))
check("R1 普通频道订阅 from_pattern=false",
      all(m.get("from_pattern") is False for m in msgs), str(msgs))

# 退订后频道消失
time.sleep(0.3)
_, _, b = channels(cid, CH_A)
check("R1 订阅结束后频道不再列出",
      CH_A not in (b.get("channels") or []), str(b.get("channels")))

# 无订阅者时 publish receivers=0
st, raw, p0 = publish(cid, "uv_rps_no_sub", "nobody")
check("R1 无订阅者 publish receivers=0",
      p0.get("ok") is True and p0.get("receivers") == 0, raw[:160])

# ---------- R2 模式订阅 ----------
print("\n[R2] PSUBSCRIBE 模式订阅")
CH_P1, CH_P2 = "uv_rps_pat_one", "uv_rps_pat_two"
res_holder = {}


def do_psub():
    res_holder["r2"] = subscribe(cid, patterns=["uv_rps_pat_*"],
                                 timeout_ms=3000, max_messages=2)[2]


t = threading.Thread(target=do_psub)
t.start()
# 模式订阅不在 PUBSUB CHANNELS 里出现，用 NUMPAT 轮询
end = time.time() + 2.5
numpat = 0
while time.time() < end:
    r = q(cid, "PUBSUB NUMPAT")
    try:
        numpat = int((r.get("rows") or [["0"]])[0][0])
    except Exception:
        numpat = 0
    if numpat >= 1:
        break
    time.sleep(0.05)
check("R2 模式订阅已建立（PUBSUB NUMPAT >= 1）", numpat >= 1, str(numpat))
publish(cid, CH_P1, "pattern one")
publish(cid, CH_P2, "pattern two")
t.join(timeout=6)
r2 = res_holder.get("r2") or {}
msgs = r2.get("messages") or []
check("R2 psubscribe ok:true 收到 2 条",
      r2.get("ok") is True and len(msgs) == 2, str(r2)[:200])
check("R2 真实频道名 + from_pattern=true",
      {m.get("channel") for m in msgs} == {CH_P1, CH_P2} and
      all(m.get("from_pattern") is True for m in msgs) and
      {m.get("message") for m in msgs} == {"pattern one", "pattern two"},
      str(msgs))

# ---------- R3 超时与 max_messages ----------
print("\n[R3] 超时窗口与 max_messages")
st, raw, r = subscribe(cid, channels=["uv_rps_empty"], timeout_ms=300,
                       max_messages=5)
check("R3 无消息 → ok:true messages=[] timed_out=true",
      r.get("ok") is True and r.get("messages") == [] and
      r.get("timed_out") is True, raw[:200])
check("R3 等待时间接近 timeout_ms（>=150ms）",
      (r.get("elapsed_ms") or 0) >= 150, str(r.get("elapsed_ms")))

CH_M = "uv_rps_many"
res_holder = {}


def do_msub():
    res_holder["r3"] = subscribe(cid, channels=[CH_M], timeout_ms=3000,
                                 max_messages=2)[2]


t = threading.Thread(target=do_msub)
t.start()
wait_channel_subscribed(cid, CH_M, 2.0)
publish(cid, CH_M, "m1")
publish(cid, CH_M, "m2")
publish(cid, CH_M, "m3")
t.join(timeout=6)
r3 = res_holder.get("r3") or {}
msgs = r3.get("messages") or []
check("R3 max_messages=2 收满即停",
      r3.get("ok") is True and len(msgs) == 2 and
      r3.get("timed_out") is False, str(r3)[:200])
check("R3 收到前两条消息",
      [m.get("message") for m in msgs] == ["m1", "m2"], str(msgs))

# ---------- R4 参数校验 ----------
print("\n[R4] 参数校验")
st, raw, _ = post("/api/redis/subscribe", {"connection_id": cid})
check("R4 缺 channels/patterns → 400", st == 400, raw[:160])
st, raw, _ = subscribe(cid, channels="uv_x", timeout_ms=100)
check("R4 channels 非数组 → 400", st == 400, raw[:160])
st, raw, _ = subscribe(cid, channels=[123], timeout_ms=100)
check("R4 channels 元素非字符串 → 400", st == 400, raw[:160])
st, raw, _ = subscribe(cid, channels=["uv_x"], patterns=["uv_*"],
                       timeout_ms=100)
check("R4 channels 与 patterns 同时给 → 400", st == 400, raw[:160])
st, raw, _ = subscribe(cid, channels=["uv_x"], timeout_ms=0)
check("R4 timeout_ms=0 → 400", st == 400, raw[:160])
st, raw, _ = subscribe(cid, channels=["uv_x"], timeout_ms=60001)
check("R4 timeout_ms 超上限 → 400", st == 400, raw[:160])
st, raw, _ = subscribe(cid, channels=["uv_x"], max_messages=0)
check("R4 max_messages=0 → 400", st == 400, raw[:160])
st, raw, _ = subscribe(cid, channels=["uv_x"], max_messages=1001)
check("R4 max_messages 超上限 → 400", st == 400, raw[:160])
st, raw, _ = subscribe("c-no-such", channels=["uv_x"])
check("R4 未知连接 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/redis/subscribe", "{bad json")
check("R4 坏 JSON → 400", st == 400, raw[:140])
st, raw, _ = post("/api/redis/publish", {"connection_id": cid, "channel": "c"})
check("R4 publish 缺 message → 400", st == 400, raw[:160])
st, raw, _ = post("/api/redis/publish", {"connection_id": cid,
                                        "channel": 1, "message": "x"})
check("R4 publish channel 非字符串 → 400", st == 400, raw[:160])
st, raw, _ = post("/api/redis/publish", "{bad json")
check("R4 publish 坏 JSON → 400", st == 400, raw[:140])

# 非 Redis 连接
mys = post("/api/connect", MYSQL)[2]
if check("R4 连接 MySQL", mys.get("ok") is True, str(mys)[:120]):
    mcid = mys["connection_id"]
    st, raw, r = subscribe(mcid, channels=["uv_x"], timeout_ms=100)
    check("R4 非 Redis 连接 subscribe → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    st, raw, r = publish(mcid, "uv_x", "hi")
    check("R4 非 Redis 连接 publish → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    st, raw, r = channels(mcid)
    check("R4 非 Redis 连接 channels → 400 unsupported",
          st == 400 and r.get("code") == "unsupported", raw[:200])
    post("/api/disconnect", {"connection_id": mcid})

st, raw, r = channels("c-no-such")
check("R4 channels 未知连接 → 400", st == 400, raw[:160])
st, raw, r = get("/api/redis/channels")
check("R4 channels 缺 connection_id → 400", st == 400, raw[:160])

post("/api/disconnect", {"connection_id": cid})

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
