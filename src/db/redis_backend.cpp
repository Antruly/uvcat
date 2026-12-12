/**
 * Redis 后端。
 *
 * 与 SQL 后端不同：
 *   - 没有 SQL；"query" 接收的是 Redis 命令文本（如 "GET key"）
 *   - 自带 loop（libuvcpp 的 redis client 需要一条 loop 跑事件）
 *   - 结果以单列表格呈现（key / value）
 */
#include "uvcat/db/session.h"
#include "uvcat/compat.h"

#include <uvcpp/uvcpp_config.h>
#if UVCPP_REDIS_ENABLE
#include <redis/uvcpp_redis.h>
#include <handle/uvcpp_loop.h>
#endif

#include <cctype>
#include <chrono>
#include <sstream>

namespace uvcat {

#if UVCPP_REDIS_ENABLE

namespace {

/// 把命令行拆成 token（支持单双引号）
std::vector<std::string> split_command(const std::string& line) {
  std::vector<std::string> out;
  std::string cur;
  char quote = 0;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (quote) {
      if (c == quote) quote = 0;
      else if (c == '\\' && i + 1 < line.size()) cur.push_back(line[++i]);
      else cur.push_back(c);
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (std::isspace((unsigned char)c)) {
      if (!cur.empty()) { out.push_back(std::move(cur)); cur.clear(); }
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) out.push_back(std::move(cur));
  return out;
}

/// 把 redis 值转成一行文本
std::string render_value(const uvcpp::uvcpp_redis_value& v) {
  using T = uvcpp::uvcpp_redis_type;
  if (v.is_null()) return "\\N";
  switch (v.type()) {
    case T::STATUS: case T::ERROR_REPLY: case T::BULK:
      return v.as_string();
    case T::INTEGER: return std::to_string(v.as_integer());
    case T::DOUBLE:  return std::to_string(v.as_double());
    case T::BOOLEAN: return v.as_bool() ? "true" : "false";
    case T::ARRAY: case T::SET: {
      std::string o = "[";
      for (size_t i = 0; i < v.size(); ++i) {
        if (i) o += ", ";
        o += render_value(v.at(i));
      }
      return o + "]";
    }
    default: return v.as_string();
  }
}

class RedisSession final : public DbSession {
 public:
  RedisSession() : loop_(), client_(&loop_) {}
  ~RedisSession() override { close(); }

  bool open(const ConnectionSpec& spec) override {
    db_name_ = spec.database;
    if (spec.kind != DbKind::Redis) { error_ = "not redis"; return false; }
    std::ostringstream url;
    url << "redis://";
    if (!spec.user.empty() || !spec.password.empty()) {
      if (!spec.user.empty()) url << spec.user;
      if (!spec.password.empty()) url << ':' << spec.password;
      url << '@';
    }
    url << (spec.host.empty() ? "127.0.0.1" : spec.host) << ':' << spec.effective_port();
    if (!spec.database.empty()) url << '/' << spec.database;

    int rc = client_.connect_wait(url.str(), spec.connect_timeout_sec * 1000);
    if (rc != 0) { error_ = "redis connect failed: " + std::to_string(rc); return false; }
    open_ = true;
    return true;
  }

  void close() override {
    if (open_) { client_.close(); open_ = false; }
  }
  bool is_open() const override { return open_; }
  bool ping() override {
    if (!open_) return false;
    uvcpp::uvcpp_redis_value v;
    return client_.command_wait({"PING"}, v, 5000) == 0;
  }

  ResultSet query(const std::string& sql) override {
    ResultSet rs;
    if (!open_) { rs.error = "not connected"; return rs; }
    auto t0 = std::chrono::steady_clock::now();
    auto args = split_command(sql);
    if (args.empty()) { rs.error = "empty command"; return rs; }

    uvcpp::uvcpp_redis_value v;
    int rc = client_.command_wait(args, v, 30000);
    if (rc != 0) {
      rs.error = "redis command failed: " + std::to_string(rc);
    } else if (v.is_error()) {
      rs.error = v.as_string();
    } else {
      rs.ok = true;
      ColumnMeta c; c.name = args[0]; rs.columns.push_back(c);
      if (v.type() == uvcpp::uvcpp_redis_type::ARRAY && v.size() > 0 &&
          args[0] != "HGETALL") {
        // 多值结果展开成多行
        for (size_t i = 0; i < v.size(); ++i)
          rs.rows.push_back({render_value(v.at(i))});
      } else {
        rs.rows.push_back({render_value(v)});
      }
      rs.affected_rows = rs.rows.size();
    }
    rs.elapsed_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    return rs;
  }

  ResultSet query(const std::string& sql, const std::vector<std::string>& params) override {
    // Redis 命令本身不需要参数绑定；把 params 追加到命令尾部
    (void)params;
    return query(sql);
  }

  const std::string& last_error() const override { return error_; }
  std::string database_name() const override { return db_name_; }
  std::string backend() const override { return "redis"; }
  DbCapability capabilities() const override {
    return DbCapability::KeyValue;
  }

  // Redis 的 MULTI/EXEC 是命令队列而不是会话事务，且本后端按单条命令执行，
  // 无法在两次请求之间保持 MULTI 状态。如实返回不支持。
  TxStatus begin(std::string* err) override { return unsupported(err); }
  TxStatus commit(std::string* err) override { return unsupported(err); }
  TxStatus rollback(std::string* err) override { return unsupported(err); }
  TxStatus set_autocommit(bool enabled, std::string* err) override {
    (void)enabled;
    return unsupported(err);
  }
  TxState tx_state() const override { return TxState{}; }

 private:
  static TxStatus unsupported(std::string* err) {
    if (err) *err = "redis 后端不支持会话级事务";
    return TxStatus::Unsupported;
  }

  uvcpp::uvcpp_loop loop_;
  uvcpp::uvcpp_redis_client client_;
  bool open_ = false;
  std::string db_name_;
  std::string error_;
};

}  // namespace

std::unique_ptr<DbSession> make_redis_session_impl() {
  return uvcat::make_unique<RedisSession>();
}

#else
namespace {
std::unique_ptr<DbSession> make_redis_session_impl() { return nullptr; }
}
#endif

std::unique_ptr<DbSession> make_redis_session() {
  return make_redis_session_impl();
}

}  // namespace uvcat
