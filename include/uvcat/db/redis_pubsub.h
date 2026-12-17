#pragma once
/**
 * Redis Pub/Sub（发布 / 订阅 / 频道列表）。
 *
 * 对标 Navicat 的 Pub/Sub 面板：
 *   - 发布（POST /api/redis/publish）直接走现有 Redis 会话的 PUBLISH 命令；
 *   - 订阅（POST /api/redis/subscribe）需要独占一条连接——SUBSCRIBE 之后
 *     该连接不能再发普通命令，所以这里用调用方给的 URL 新建一条
 *     uvcpp_redis_client，在超时窗口内收集推送消息后关闭（不长期占用线程）；
 *   - 频道列表（GET /api/redis/channels）用 PUBSUB CHANNELS。
 *
 * 无 Redis 后端编译（UVCPP_REDIS_ENABLE=0）时如实返回 unsupported。
 */
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace uvcat {

struct RedisPubSubOptions {
  std::string url;  ///< redis://[user:pass@]host:port[/db]
  std::vector<std::string> channels;
  std::vector<std::string> patterns;  ///< PSUBSCRIBE 模式
  int timeout_ms = 1000;              ///< 1..60000
  size_t max_messages = 100;          ///< 1..1000
};

struct RedisPubSubMessage {
  std::string channel;   ///< 实际频道名
  std::string message;
  bool from_pattern = false;
};

struct RedisPubSubResult {
  bool ok = false;
  std::string code;   ///< bad_request / unsupported / failed
  std::string error;
  std::vector<RedisPubSubMessage> messages;
  bool timed_out = false;  ///< 到时间窗口结束仍未收满 max_messages
  uint64_t elapsed_ms = 0;
};

/// 在 timeout_ms 内订阅 channels / patterns 并收集最多 max_messages 条消息。
RedisPubSubResult redis_subscribe(const RedisPubSubOptions& opt);

}  // namespace uvcat
