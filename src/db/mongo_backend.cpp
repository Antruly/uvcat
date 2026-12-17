/**
 * MongoDB 后端 —— 使用 libuvcpp 的 uvcpp_mongo_client（JSON 进、JSON 出）。
 *
 * 与 SQL 后端不同：
 *   - 没有 SQL；"query" 接收的是"命令 [集合] [过滤JSON]"
 *     例如: `find users {"age":{"$gte":18}}`
 *   - 支持的动词：find / count / insert / delete / command
 *   - 元数据：listDatabases / listCollections
 */
#include "uvcat/db/session.h"
#include "uvcat/compat.h"

#include <uvcpp/uvcpp_config.h>
#if UVCPP_DB_MONGODB_ENABLE
#include <db/uvcpp_mongo.h>
#include <db/uvcpp_db_status.h>
#endif

#include <chrono>
#include <sstream>

namespace uvcat {

#if UVCPP_DB_MONGODB_ENABLE

namespace {

bool ok(const uvcpp::uvcpp_db_status& s) { return s == uvcpp::uvcpp_db_status::OK; }

/// 从 JSON 数组字符串里拆出元素（仅用于简单场景）
std::vector<std::string> split_json_array(const std::string& s) {
  std::vector<std::string> out;
  size_t i = s.find('[');
  if (i == std::string::npos) return out;
  ++i;
  int depth = 0;
  bool in_str = false;
  std::string cur;
  for (; i < s.size(); ++i) {
    char c = s[i];
    if (in_str) {
      if (c == '\\') { cur.push_back(c); if (i+1 < s.size()) cur.push_back(s[++i]); continue; }
      if (c == '"') in_str = false;
      cur.push_back(c);
      continue;
    }
    if (c == '"') { in_str = true; cur.push_back(c); continue; }
    if (c == '{' || c == '[') { ++depth; cur.push_back(c); continue; }
    if (c == '}' || c == ']') {
      if (c == ']' && depth == 0) { if (!cur.empty()) { out.push_back(cur); cur.clear(); } break; }
      --depth; cur.push_back(c); continue;
    }
    if (c == ',' && depth == 0) { if (!cur.empty()) { out.push_back(cur); cur.clear(); } continue; }
    cur.push_back(c);
  }
  return out;
}

class MongoSession final : public DbSession {
 public:
  bool open(const ConnectionSpec& spec) override {
    db_name_ = spec.database;
    if (spec.kind != DbKind::MongoDB) { error_ = "not mongodb"; return false; }
    std::ostringstream uri;
    uri << "mongodb://";
    if (!spec.user.empty()) {
      uri << spec.user;
      if (!spec.password.empty()) uri << ':' << spec.password;
      uri << '@';
    }
    uri << (spec.host.empty() ? "127.0.0.1" : spec.host) << ':' << spec.effective_port();
    if (!spec.database.empty()) uri << '/' << spec.database;
    auto st = client_.open(uri.str());
    if (!ok(st)) { error_ = client_.last_error(); return false; }
    open_ = true;
    default_db_ = spec.database;
    return true;
  }

  void close() override { if (open_) { client_.close(); open_ = false; } }
  bool is_open() const override { return open_; }
  bool ping() override { return open_ && ok(client_.ping()); }

  /// 命令格式：<verb> [collection] [json]
  ///   find users {"age":{"$gte":18}}
  ///   count users
  ///   insert users {"name":"张三"}
  ///   command dbStats          -> 直接发 {"dbStats":1}
  ResultSet query(const std::string& line) override {
    ResultSet rs;
    if (!open_) { rs.error = "not connected"; return rs; }
    auto t0 = std::chrono::steady_clock::now();

    // 解析 "<verb> [collection] [json...]"
    // 注意：JSON 里可能有空格，不能按空白切全部词。
    auto skip_ws = [](const std::string& x, size_t& i) {
      while (i < x.size() && x[i] == ' ') ++i;
    };
    size_t i = 0;
    skip_ws(line, i);
    std::string verb;
    while (i < line.size() && line[i] != ' ') verb.push_back(line[i++]);
    skip_ws(line, i);
    std::string coll;
    // command / raw 后面直接是 JSON，没有集合名
    if (verb != "command" && verb != "raw") {
      while (i < line.size() && line[i] != ' ') coll.push_back(line[i++]);
      skip_ws(line, i);
    }
    std::string rest = line.substr(i);

    std::string out_json;
    uvcpp::uvcpp_db_status st = uvcpp::uvcpp_db_status::OK;

    if (verb == "find") {
      std::vector<std::string> docs;
      st = client_.find(default_db_, coll, rest.empty() ? "{}" : rest, "", &docs);
      std::ostringstream arr;
      arr << "[";
      for (size_t i = 0; i < docs.size(); ++i) { if (i) arr << ","; arr << docs[i]; }
      arr << "]";
      out_json = arr.str();
    } else if (verb == "count") {
      std::string out;
      st = client_.command(default_db_, "{\"count\":\"" + coll + "\"}", &out);
      out_json = out;
    } else if (verb == "insert") {
      st = client_.insert_one(default_db_, coll, rest);
      out_json = "{\"ok\":1}";
    } else if (verb == "delete") {
      st = client_.delete_one(default_db_, coll, rest.empty() ? "{}" : rest);
      out_json = "{\"ok\":1}";
    } else if (verb == "command" || verb == "raw") {
      std::string out;
      st = client_.command(default_db_, rest, &out);
      out_json = out;
    } else {
      // 退化：把整行当命令 JSON
      std::string out;
      st = client_.command(default_db_, line, &out);
      out_json = out;
    }

    if (!ok(st)) {
      rs.error = client_.last_error().empty() ? "mongo command failed" : client_.last_error();
    } else {
      rs.ok = true;
      ColumnMeta c; c.name = "document"; rs.columns.push_back(c);
      if (verb == "raw") {
        // raw：原样回完整命令应答（不拆数组），供结构化 CRUD 模块解析
        rs.rows.push_back({out_json});
      } else {
        // 若返回 JSON 数组，每个元素一行；否则整条一行
        auto elems = split_json_array(out_json);
        if (!elems.empty()) for (auto& e : elems) rs.rows.push_back({e});
        else rs.rows.push_back({out_json});
      }
      rs.affected_rows = rs.rows.size();
    }
    rs.elapsed_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    return rs;
  }

  ResultSet query(const std::string& sql, const std::vector<std::string>& params) override {
    (void)params;
    return query(sql);
  }

  const std::string& last_error() const override { return error_; }
  std::string database_name() const override { return db_name_; }
  std::string backend() const override { return "mongodb"; }
  DbCapability capabilities() const override { return DbCapability::Documents; }

  // MongoDB 的命令式接口没有会话级事务语义（单文档原子性由服务端保证，
  // 多文档事务需要会话/replica set 支持，本后端未实现）。如实返回不支持，
  // 不假装成功。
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
    if (err) *err = "mongodb 后端不支持会话级事务";
    return TxStatus::Unsupported;
  }

  uvcpp::uvcpp_mongo_client client_;
  std::string default_db_;
  bool open_ = false;
  std::string db_name_;
  std::string error_;
};

}  // namespace

std::unique_ptr<DbSession> make_mongo_session() {
  return uvcat::make_unique<MongoSession>();
}

#else
std::unique_ptr<DbSession> make_mongo_session() { return nullptr; }
#endif

}  // namespace uvcat
