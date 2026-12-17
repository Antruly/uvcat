/**
 * Redis Pub/Sub 实现 —— 见 include/uvcat/db/redis_pubsub.h。
 */
#include "uvcat/db/redis_pubsub.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include <uvcpp/uvcpp_config.h>
#if UVCPP_REDIS_ENABLE
#include <redis/uvcpp_redis.h>
#include <handle/uvcpp_loop.h>
#endif

namespace uvcat {

RedisPubSubResult redis_subscribe(const RedisPubSubOptions& opt) {
  RedisPubSubResult res;
  const auto t0 = std::chrono::steady_clock::now();
  auto finish = [&]() {
    const auto t1 = std::chrono::steady_clock::now();
    res.elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());
    return res;
  };
  auto fail = [&](const std::string& code, const std::string& msg) {
    res.ok = false;
    res.code = code;
    res.error = msg;
    return finish();
  };
  if (opt.channels.empty() && opt.patterns.empty()) {
    return fail("bad_request", "channels 与 patterns 不能同时为空");
  }
  if (opt.timeout_ms < 1 || opt.timeout_ms > 60000) {
    return fail("bad_request", "timeout_ms 必须在 1..60000 之间");
  }
  if (opt.max_messages < 1 || opt.max_messages > 1000) {
    return fail("bad_request", "max_messages 必须在 1..1000 之间");
  }
#if !UVCPP_REDIS_ENABLE
  return fail("unsupported", "该构建未启用 Redis 后端（UVCPP_REDIS_ENABLE=0）");
#else
  uvcpp::uvcpp_loop loop;
  uvcpp::uvcpp_redis_client client(&loop);
  client.set_connect_timeout_ms(10000);
  const int crc = client.connect_wait(opt.url, 10000);
  if (crc != 0) {
    std::string e = client.last_error();
    return fail("failed", "Redis 连接失败: " +
                             (e.empty() ? std::string("connect_wait 返回 ") +
                                              std::to_string(crc)
                                        : e));
  }
  std::mutex mu;
  std::vector<RedisPubSubMessage> msgs;
  std::atomic<int> sub_status{-1};
  const bool use_patterns = opt.channels.empty() && !opt.patterns.empty();
  auto on_msg = [&](const std::string& ch,
                    const uvcpp::uvcpp_redis_value& v) {
    std::lock_guard<std::mutex> lk(mu);
    if (msgs.size() >= opt.max_messages) return;
    RedisPubSubMessage m;
    m.channel = ch;
    m.message = v.is_null() ? std::string() : v.as_string();
    m.from_pattern = use_patterns;
    msgs.push_back(std::move(m));
  };
  auto on_sub = [&](int st) { sub_status.store(st); };
  int arc = 0;
  if (use_patterns) {
    arc = client.psubscribe(opt.patterns, on_msg, on_sub);
  } else {
    arc = client.subscribe(opt.channels, on_msg, on_sub);
  }
  if (arc != 0) {
    std::string e = client.last_error();
    client.close();
    return fail("failed", "订阅请求发送失败: " +
                             (e.empty() ? std::to_string(arc) : e));
  }
  const auto deadline =
      t0 + std::chrono::milliseconds(opt.timeout_ms);
  while (true) {
    loop.run(UV_RUN_NOWAIT);
    {
      std::lock_guard<std::mutex> lk(mu);
      if (msgs.size() >= opt.max_messages) break;
    }
    const int st = sub_status.load();
    if (st > 0) {
      std::string e = client.last_error();
      client.close();
      return fail("failed", "订阅被 Redis 拒绝: " +
                               (e.empty() ? std::to_string(st) : e));
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      res.timed_out = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  client.close();
  for (int i = 0; i < 20; ++i) loop.run(UV_RUN_NOWAIT);
  {
    std::lock_guard<std::mutex> lk(mu);
    res.messages = std::move(msgs);
  }
  if (res.timed_out && res.messages.empty()) {
    // 订阅本身可能根本没建起来：callback 若返回非 0 已经在上面的循环里返回
    // 了；这里 status 为 -1 说明连 SUBSCRIBE 的应答都没收到（连接断了）。
    const int st = sub_status.load();
    if (st == -1) {
      return fail("failed", "订阅超时：未收到 SUBSCRIBE 应答");
    }
  }
  res.ok = true;
  return finish();
#endif
}

}  // namespace uvcat
