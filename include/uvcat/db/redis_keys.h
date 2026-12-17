#pragma once
/**
 * Redis 结构化 Key 浏览 / 编辑（对标 Navicat Redis Data Editor）。
 *
 * 路由层：
 *   GET  /api/redis/keys?connection_id=&pattern=*&cursor=0&count=100&type=
 *   GET  /api/redis/key?connection_id=&key=&limit=1000
 *   POST /api/redis/key/write {connection_id, op, key, ...}
 *
 * 本模块用一个临时 `uvcpp_redis_client` 连接（与 Pub/Sub 一致：由调用方传
 * redis:// URL，已包含 SSH 隧道本地端口与认证/DB），按类型读取/写入：
 *   string: GET/STRLEN | SET [EX] [NX|XX], APPEND
 *   hash:   HGETALL/HLEN | HSET, HDEL
 *   list:   LRANGE/LLEN | LPUSH/RPUSH/LPOP/RPOP/LSET
 *   set:    SMEMBERS/SCARD | SADD/SREM
 *   zset:   ZRANGE WITHSCORES/ZCARD | ZADD/ZREM
 *   stream: XRANGE/XLEN（只读）
 *   通用: SCAN、TYPE、TTL、EXPIRE、PERSIST、RENAME/RENAMENX、DEL
 *
 * 连接、命令错误统一回 ok:false + code(error: bad_request / failed /
 * unsupported)。无 Redis 后端编译时返回 unsupported。
 */
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace uvcat {

struct RedisKeyInfo {
  std::string key;
  std::string type;
  long long ttl = -1;
};

struct RedisScanResult {
  bool ok = false;
  std::string code;   ///< bad_request / failed / unsupported
  std::string error;
  std::string next_cursor = "0";
  bool done = true;
  std::vector<RedisKeyInfo> keys;
};

struct RedisStreamEntry {
  std::string id;
  std::vector<std::pair<std::string, std::string>> fields;
};

struct RedisKeyValue {
  bool ok = false;
  std::string code;
  std::string error;
  std::string key;
  bool exists = false;
  std::string type;        ///< string / hash / list / set / zset / stream / none
  long long ttl = -2;
  long long total = 0;     ///< 元素总数（string=STRLEN, hash=HLEN, ...）
  bool truncated = false;
  // string
  std::string value;
  long long length = 0;
  // hash / zset
  std::vector<std::pair<std::string, std::string>> pairs;
  // list / set
  std::vector<std::string> items;
  // stream
  std::vector<RedisStreamEntry> entries;
};

/// SCAN 浏览 key，并为每个 key 补 TYPE/TTL。
RedisScanResult redis_scan_keys(const std::string& url,
                                const std::string& pattern,
                                const std::string& cursor, int count,
                                const std::string& type_filter);

/// 按类型读取一个 key 的值。
RedisKeyValue redis_get_key(const std::string& url, const std::string& key,
                            int limit);

struct RedisWriteOptions {
  std::string op;
  std::string key;
  std::string new_key;
  std::string field;
  std::string value;
  bool has_value = false;
  std::string member;
  std::vector<std::string> members;
  std::string type_name;  ///< 保留
  long long ttl = 0;      ///< SET 的 EX 秒数 / EXPIRE 秒数
  long long index = 0;    ///< LSET 下标
  std::string score;      ///< ZADD 分值（字符串原样）
  bool has_score = false;
  bool nx = false;
  bool xx = false;
  std::string stream_id;   ///< XADD 的 id（空 = "*"）/ XDEL 的 id
  std::vector<std::pair<std::string, std::string>> fields;  ///< XADD 字段
};

struct RedisWriteResult {
  bool ok = false;
  std::string code;
  std::string error;
  std::string op;
  std::string key;
  /// result: null / integer / text 三选一
  bool is_null = false;
  bool has_int = false;
  long long integer = 0;
  std::string text;
};

RedisWriteResult redis_write_key(const std::string& url,
                                 const RedisWriteOptions& opt);

}  // namespace uvcat
