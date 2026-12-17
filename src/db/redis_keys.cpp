/**
 * Redis 结构化 Key 浏览/编辑实现 —— 见 include/uvcat/db/redis_keys.h。
 */
#include "uvcat/db/redis_keys.h"

#include <cctype>
#include <chrono>
#include <string>

#include <uvcpp/uvcpp_config.h>
#if UVCPP_REDIS_ENABLE
#include <redis/uvcpp_redis.h>
#include <handle/uvcpp_loop.h>
#endif

namespace uvcat {

#if UVCPP_REDIS_ENABLE

namespace {

using RV = uvcpp::uvcpp_redis_value;
using RT = uvcpp::uvcpp_redis_type;

bool is_array_like(const RV& v) {
  return v.type() == RT::ARRAY || v.type() == RT::SET;
}

std::string rv_string(const RV& v) {
  if (v.is_null()) return "";
  if (v.type() == RT::INTEGER) return std::to_string(v.as_integer());
  if (v.type() == RT::DOUBLE) return std::to_string(v.as_double());
  if (v.type() == RT::BOOLEAN) return v.as_bool() ? "true" : "false";
  return v.as_string();
}

class RedisConn {
 public:
  RedisConn() : client_(&loop_) {}
  ~RedisConn() { close(); }

  bool open(const std::string& url, std::string* err) {
    client_.set_connect_timeout_ms(10000);
    const int rc = client_.connect_wait(url, 10000);
    if (rc != 0) {
      const std::string e = client_.last_error();
      *err = "Redis 连接失败: " +
             (e.empty() ? "connect_wait 返回 " + std::to_string(rc) : e);
      return false;
    }
    opened_ = true;
    return true;
  }
  void close() {
    if (opened_) { client_.close(); opened_ = false; }
  }
  bool command(const std::vector<std::string>& args, RV* out,
               std::string* err) {
    const int rc = client_.command_wait(args, *out, 30000);
    if (rc != 0) {
      const std::string e = client_.last_error();
      *err = "Redis 命令失败: " +
             (e.empty() ? std::to_string(rc) : e);
      return false;
    }
    if (out->is_error()) {
      *err = "Redis 执行失败: " + out->as_string();
      return false;
    }
    return true;
  }

 private:
  uvcpp::uvcpp_loop loop_;
  uvcpp::uvcpp_redis_client client_;
  bool opened_ = false;
};

}  // namespace

RedisScanResult redis_scan_keys(const std::string& url,
                                const std::string& pattern,
                                const std::string& cursor, int count,
                                const std::string& type_filter) {
  RedisScanResult res;
  auto fail = [&res](const std::string& code, const std::string& msg) {
    res.ok = false;
    res.code = code;
    res.error = msg;
    return res;
  };
  if (cursor.empty()) return fail("bad_request", "cursor 不能为空");
  for (char c : cursor)
    if (!std::isdigit(static_cast<unsigned char>(c)))
      return fail("bad_request", "cursor 必须是非负整数字符串");
  if (count < 1 || count > 500)
    return fail("bad_request", "count 必须在 1..500 之间");
  if (!type_filter.empty()) {
    static const char* kTypes[] = {"string", "list", "hash", "set", "zset",
                                   "stream", NULL};
    bool ok = false;
    for (size_t i = 0; kTypes[i]; ++i)
      if (type_filter == kTypes[i]) ok = true;
    if (!ok) return fail("bad_request", "type 过滤只支持 string/list/hash/set/zset/stream");
  }
  RedisConn conn;
  std::string err;
  if (!conn.open(url, &err)) return fail("failed", err);
  std::vector<std::string> args = {"SCAN", cursor, "MATCH",
                                   pattern.empty() ? "*" : pattern,
                                   "COUNT", std::to_string(count)};
  if (!type_filter.empty()) {
    args.push_back("TYPE");
    args.push_back(type_filter);
  }
  RV v;
  if (!conn.command(args, &v, &err)) return fail("failed", err);
  if (!is_array_like(v) || v.size() < 2)
    return fail("failed", "SCAN 返回格式异常");
  res.next_cursor = rv_string(v.at(0));
  if (res.next_cursor.empty()) res.next_cursor = "0";
  res.done = (res.next_cursor == "0");
  const RV& keys = v.at(1);
  if (!is_array_like(keys)) return fail("failed", "SCAN 返回的 keys 不是数组");
  for (size_t i = 0; i < keys.size(); ++i) {
    RedisKeyInfo ki;
    ki.key = rv_string(keys.at(i));
    RV tv;
    if (!conn.command({"TYPE", ki.key}, &tv, &err))
      return fail("failed", err);
    ki.type = rv_string(tv);
    if (!type_filter.empty() && ki.type != type_filter) continue;
    RV tt;
    if (!conn.command({"TTL", ki.key}, &tt, &err))
      return fail("failed", err);
    ki.ttl = (tt.type() == RT::INTEGER) ? tt.as_integer() : -1;
    res.keys.push_back(ki);
  }
  res.ok = true;
  return res;
}

RedisKeyValue redis_get_key(const std::string& url, const std::string& key,
                            int limit) {
  RedisKeyValue res;
  res.key = key;
  auto fail = [&res](const std::string& code, const std::string& msg) {
    res.ok = false;
    res.code = code;
    res.error = msg;
    return res;
  };
  if (key.empty()) return fail("bad_request", "key 不能为空");
  if (limit <= 0) limit = 1000;
  if (limit > 5000) limit = 5000;
  RedisConn conn;
  std::string err;
  if (!conn.open(url, &err)) return fail("failed", err);
  RV tv;
  if (!conn.command({"TYPE", key}, &tv, &err)) return fail("failed", err);
  res.type = rv_string(tv);
  if (res.type == "none" || res.type.empty()) {
    res.exists = false;
    res.ttl = -2;
    res.ok = true;
    return res;
  }
  res.exists = true;
  RV ttlv;
  if (!conn.command({"TTL", key}, &ttlv, &err)) return fail("failed", err);
  res.ttl = (ttlv.type() == RT::INTEGER) ? ttlv.as_integer() : -1;

  if (res.type == "string") {
    RV lenv, val;
    if (!conn.command({"STRLEN", key}, &lenv, &err)) return fail("failed", err);
    res.length = (lenv.type() == RT::INTEGER) ? lenv.as_integer() : 0;
    res.total = res.length;
    if (!conn.command({"GET", key}, &val, &err)) return fail("failed", err);
    res.value = rv_string(val);
  } else if (res.type == "hash") {
    RV lenv, all;
    if (!conn.command({"HLEN", key}, &lenv, &err)) return fail("failed", err);
    res.total = (lenv.type() == RT::INTEGER) ? lenv.as_integer() : 0;
    if (!conn.command({"HGETALL", key}, &all, &err)) return fail("failed", err);
    if (is_array_like(all)) {
      for (size_t i = 0; i + 1 < all.size(); i += 2) {
        if (static_cast<int>(res.pairs.size()) >= limit) {
          res.truncated = true;
          break;
        }
        res.pairs.push_back(
            std::make_pair(rv_string(all.at(i)), rv_string(all.at(i + 1))));
      }
    }
  } else if (res.type == "list") {
    RV lenv, vals;
    if (!conn.command({"LLEN", key}, &lenv, &err)) return fail("failed", err);
    res.total = (lenv.type() == RT::INTEGER) ? lenv.as_integer() : 0;
    if (!conn.command({"LRANGE", key, "0", std::to_string(limit - 1)}, &vals,
                      &err))
      return fail("failed", err);
    if (is_array_like(vals)) {
      for (size_t i = 0; i < vals.size(); ++i)
        res.items.push_back(rv_string(vals.at(i)));
    }
    res.truncated = res.total > static_cast<long long>(res.items.size());
  } else if (res.type == "set") {
    RV lenv, vals;
    if (!conn.command({"SCARD", key}, &lenv, &err)) return fail("failed", err);
    res.total = (lenv.type() == RT::INTEGER) ? lenv.as_integer() : 0;
    if (!conn.command({"SMEMBERS", key}, &vals, &err)) return fail("failed", err);
    if (is_array_like(vals)) {
      for (size_t i = 0; i < vals.size(); ++i) {
        if (static_cast<int>(res.items.size()) >= limit) {
          res.truncated = true;
          break;
        }
        res.items.push_back(rv_string(vals.at(i)));
      }
    }
    if (res.total > static_cast<long long>(res.items.size()))
      res.truncated = true;
  } else if (res.type == "zset") {
    RV lenv, vals;
    if (!conn.command({"ZCARD", key}, &lenv, &err)) return fail("failed", err);
    res.total = (lenv.type() == RT::INTEGER) ? lenv.as_integer() : 0;
    if (!conn.command({"ZRANGE", key, "0", std::to_string(limit - 1),
                       "WITHSCORES"},
                      &vals, &err))
      return fail("failed", err);
    if (is_array_like(vals)) {
      for (size_t i = 0; i + 1 < vals.size(); i += 2) {
        if (static_cast<int>(res.pairs.size()) >= limit) {
          res.truncated = true;
          break;
        }
        res.pairs.push_back(
            std::make_pair(rv_string(vals.at(i)), rv_string(vals.at(i + 1))));
      }
    }
    if (res.total > static_cast<long long>(res.pairs.size()))
      res.truncated = true;
  } else if (res.type == "stream") {
    RV lenv, vals;
    if (!conn.command({"XLEN", key}, &lenv, &err)) return fail("failed", err);
    res.total = (lenv.type() == RT::INTEGER) ? lenv.as_integer() : 0;
    if (!conn.command({"XRANGE", key, "-", "+", "COUNT",
                       std::to_string(limit)},
                      &vals, &err))
      return fail("failed", err);
    if (is_array_like(vals)) {
      for (size_t i = 0; i < vals.size(); ++i) {
        if (static_cast<int>(res.entries.size()) >= limit) {
          res.truncated = true;
          break;
        }
        const RV& ent = vals.at(i);
        if (!is_array_like(ent) || ent.size() < 2) continue;
        RedisStreamEntry se;
        se.id = rv_string(ent.at(0));
        const RV& fv = ent.at(1);
        if (is_array_like(fv)) {
          for (size_t j = 0; j + 1 < fv.size(); j += 2)
            se.fields.push_back(
                std::make_pair(rv_string(fv.at(j)), rv_string(fv.at(j + 1))));
        }
        res.entries.push_back(se);
      }
    }
    if (res.total > static_cast<long long>(res.entries.size()))
      res.truncated = true;
  } else {
    return fail("unsupported", "不支持的 Redis key 类型: " + res.type);
  }
  res.ok = true;
  return res;
}

RedisWriteResult redis_write_key(const std::string& url,
                                 const RedisWriteOptions& opt) {
  RedisWriteResult res;
  res.op = opt.op;
  res.key = opt.key;
  auto fail = [&res](const std::string& code, const std::string& msg) {
    res.ok = false;
    res.code = code;
    res.error = msg;
    return res;
  };
  if (opt.key.empty()) return fail("bad_request", "key 不能为空");
  if (opt.op.empty()) return fail("bad_request", "op 不能为空");
  std::vector<std::string> args;
  if (opt.op == "set") {
    if (!opt.has_value) return fail("bad_request", "set 需要 value");
    if (opt.ttl < 0) return fail("bad_request", "ttl 不能为负数");
    if (opt.nx && opt.xx) return fail("bad_request", "nx 与 xx 不能同时为 true");
    args = {"SET", opt.key, opt.value};
    if (opt.ttl > 0) {
      args.push_back("EX");
      args.push_back(std::to_string(opt.ttl));
    }
    if (opt.nx) args.push_back("NX");
    else if (opt.xx) args.push_back("XX");
  } else if (opt.op == "append") {
    if (!opt.has_value) return fail("bad_request", "append 需要 value");
    args = {"APPEND", opt.key, opt.value};
  } else if (opt.op == "hset") {
    if (opt.field.empty()) return fail("bad_request", "hset 需要 field");
    if (!opt.has_value) return fail("bad_request", "hset 需要 value");
    args = {"HSET", opt.key, opt.field, opt.value};
  } else if (opt.op == "hdel") {
    if (opt.field.empty()) return fail("bad_request", "hdel 需要 field");
    args = {"HDEL", opt.key, opt.field};
  } else if (opt.op == "lpush" || opt.op == "rpush") {
    if (!opt.has_value) return fail("bad_request", opt.op + " 需要 value");
    args = {opt.op == "lpush" ? "LPUSH" : "RPUSH", opt.key, opt.value};
  } else if (opt.op == "lpop" || opt.op == "rpop") {
    args = {opt.op == "lpop" ? "LPOP" : "RPOP", opt.key};
  } else if (opt.op == "lset") {
    if (!opt.has_value) return fail("bad_request", "lset 需要 value");
    args = {"LSET", opt.key, std::to_string(opt.index), opt.value};
  } else if (opt.op == "sadd" || opt.op == "srem") {
    if (opt.members.empty()) return fail("bad_request", opt.op + " 需要非空 members");
    args = {opt.op == "sadd" ? "SADD" : "SREM", opt.key};
    for (const auto& m : opt.members) args.push_back(m);
  } else if (opt.op == "zadd") {
    if (!opt.has_score) return fail("bad_request", "zadd 需要 score");
    if (opt.member.empty()) return fail("bad_request", "zadd 需要 member");
    args = {"ZADD", opt.key, opt.score, opt.member};
  } else if (opt.op == "zrem") {
    if (opt.member.empty()) return fail("bad_request", "zrem 需要 member");
    args = {"ZREM", opt.key, opt.member};
  } else if (opt.op == "expire") {
    if (opt.ttl < 1) return fail("bad_request", "expire 的 ttl 必须 >= 1");
    args = {"EXPIRE", opt.key, std::to_string(opt.ttl)};
  } else if (opt.op == "persist") {
    args = {"PERSIST", opt.key};
  } else if (opt.op == "rename") {
    if (opt.new_key.empty()) return fail("bad_request", "rename 需要 new_key");
    args = {opt.nx ? "RENAMENX" : "RENAME", opt.key, opt.new_key};
  } else if (opt.op == "del") {
    args = {"DEL", opt.key};
  } else if (opt.op == "incr") {
    args = {"INCR", opt.key};
  } else if (opt.op == "decr") {
    args = {"DECR", opt.key};
  } else if (opt.op == "xadd") {
    if (opt.fields.empty())
      return fail("bad_request", "xadd 需要非空 fields 对象");
    args = {"XADD", opt.key, opt.stream_id.empty() ? "*" : opt.stream_id};
    for (const auto& kv : opt.fields) {
      args.push_back(kv.first);
      args.push_back(kv.second);
    }
  } else if (opt.op == "xdel") {
    if (opt.stream_id.empty())
      return fail("bad_request", "xdel 需要 id");
    args = {"XDEL", opt.key, opt.stream_id};
  } else {
    return fail("bad_request", "未知 op: " + opt.op);
  }
  RedisConn conn;
  std::string err;
  if (!conn.open(url, &err)) return fail("failed", err);
  RV v;
  if (!conn.command(args, &v, &err)) return fail("failed", err);
  if (v.is_null()) {
    res.is_null = true;
  } else if (v.type() == RT::INTEGER) {
    res.has_int = true;
    res.integer = v.as_integer();
  } else {
    res.text = rv_string(v);
  }
  res.ok = true;
  return res;
}

#else

RedisScanResult redis_scan_keys(const std::string&, const std::string&,
                                const std::string&, int, const std::string&) {
  RedisScanResult r;
  r.code = "unsupported";
  r.error = "该构建未启用 Redis 后端（UVCPP_REDIS_ENABLE=0）";
  return r;
}
RedisKeyValue redis_get_key(const std::string&, const std::string&, int) {
  RedisKeyValue r;
  r.code = "unsupported";
  r.error = "该构建未启用 Redis 后端（UVCPP_REDIS_ENABLE=0）";
  return r;
}
RedisWriteResult redis_write_key(const std::string&,
                                 const RedisWriteOptions& o) {
  RedisWriteResult r;
  r.op = o.op;
  r.key = o.key;
  r.code = "unsupported";
  r.error = "该构建未启用 Redis 后端（UVCPP_REDIS_ENABLE=0）";
  return r;
}

#endif

}  // namespace uvcat
