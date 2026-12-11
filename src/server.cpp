/**
 * UvdbServer 实现 —— 路由 + 异步 DB 调度 + 静态资源
 */
#include "uvcat/server.h"
#include "uvcat/db/session.h"
#include "uvcat/db/metadata.h"
#include "uvcat/db/row_editor.h"
#include "uvcat/db/backup.h"
#include "uvcat/db/nb3.h"
#include "uvcat/db/nb3_writer.h"
#include "uvcat/db/export.h"
#include "uvcat/db/create.h"
#include "uvcat/db/sync.h"
#include "uvcat/db/native_backup.h"
#include "uvcat/db/extras.h"
#include "uvcat/db/objects.h"
#include "uvcat/db/paging.h"
#include "uvcat/db/connection_store.h"
#include "uvcat/db/import.h"
#include "schedule.h"

#include <webapp/uvcpp_web_app.h>
#include <webapp/uvcpp_web_request.h>
#include <webapp/uvcpp_web_response.h>
#include <webapp/uvcpp_web_handler.h>
#include <webapp/uvcpp_web_static.h>
#include <req/uvcpp_work.h>
#include <handle/uvcpp_loop.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace uvcat {

// libuvcpp 的 Web/DB 类型都在 uvcpp 命名空间
using uvcpp::uvcpp_web_app;
using uvcpp::uvcpp_web_request;
using uvcpp::uvcpp_web_response;
using uvcpp::uvcpp_web_next;
using uvcpp::uvcpp_work;
using uvcpp::uvcpp_web_stream;

namespace {

// 极简 JSON 转义
std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n";  break;
      case '\r': out += "\\r";  break;
      case '\t': out += "\\t";  break;
      case '\b': out += "\\b";  break;
      case '\f': out += "\\f";  break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out;
}

/// 驱动错误文本里偶尔混入定长缓冲区尾部的二进制垃圾（Oracle ODBC 常见：
/// 消息后跟一串 NUL 和乱码）。直接塞进 JSON 会产生非法 UTF-8，客户端解析失败。
/// 这里在第一个 NUL 处截断，并把非法 UTF-8 序列替换成 U+FFFD。
std::string sanitize_error(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  const size_t n = s.size();
  for (size_t i = 0; i < n;) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c == 0) break;                       // 缓冲区尾部垃圾
    size_t len = 0;
    if (c < 0x80) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (len == 0 || i + len > n) {
      out += "\xEF\xBF\xBD";
      ++i;
      continue;
    }
    bool valid = true;
    for (size_t k = 1; k < len; ++k) {
      if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) {
        valid = false;
        break;
      }
    }
    if (!valid) {
      out += "\xEF\xBF\xBD";
      ++i;
      continue;
    }
    out.append(s, i, len);
    i += len;
  }
  return out;
}

std::string result_to_json(const ResultSet& rs) {
  std::ostringstream o;
  o << "{\"ok\":" << (rs.ok ? "true" : "false");
  if (!rs.ok) {
    o << ",\"error\":\"" << json_escape(sanitize_error(rs.error)) << "\"";
  }
  o << ",\"elapsed_ms\":" << rs.elapsed_ms;
  o << ",\"affected_rows\":" << rs.affected_rows;
  o << ",\"columns\":[";
  for (size_t i = 0; i < rs.columns.size(); ++i) {
    if (i) o << ',';
    o << "{\"name\":\"" << json_escape(rs.columns[i].name) << "\""
      << ",\"type\":\"" << json_escape(rs.columns[i].type) << "\"}";
  }
  o << "],\"rows\":[";
  for (size_t r = 0; r < rs.rows.size(); ++r) {
    if (r) o << ',';
    o << '[';
    for (size_t c = 0; c < rs.rows[r].size(); ++c) {
      if (c) o << ',';
      o << '"' << json_escape(rs.rows[r][c]) << '"';
    }
    o << ']';
  }
  o << "]}";
  return o.str();
}

// 会话注册表：连接 id -> 会话
class SessionRegistry {
 public:
  struct Entry {
    std::unique_ptr<DbSession> session;
    DbKind kind;
    ConnectionSpec spec;
    std::string saved_name;  ///< 非空 = 由 /api/connections/open 建，记录名字
  };

  std::string create(const ConnectionSpec& spec,
                     const std::string& saved_name = std::string()) {
    auto sess = make_session(spec.kind);
    if (!sess) {
      throw std::runtime_error("backend not available: " +
                               std::string(to_string(spec.kind)));
    }
    if (!sess->open(spec)) {
      throw std::runtime_error(sess->last_error().empty()
                               ? "connection failed" : sess->last_error());
    }
    std::string id = "c" + std::to_string(++next_id_);
    std::lock_guard<std::mutex> lk(mu_);
    map_[id] = Entry{std::move(sess), spec.kind, spec, saved_name};
    return id;
  }

  DbSession* get(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    return it == map_.end() ? nullptr : it->second.session.get();
  }

  ConnectionSpec spec_of(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    return it == map_.end() ? ConnectionSpec{} : it->second.spec;
  }

  DbKind kind_of(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    return it == map_.end() ? DbKind::MySQL : it->second.kind;
  }

  bool drop(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    if (it == map_.end()) return false;
    it->second.session->close();
    map_.erase(it);
    return true;
  }

  /// 断开所有由已保存连接 `name` 建立的会话；返回断开的个数。
  /// 同名连接可能被 open 多次，所以是复数。在锁外调用 close() 会拉长
  /// 临界区，这里保持与其他方法一致的「锁内 close」。
  size_t drop_by_name(const std::string& name) {
    std::lock_guard<std::mutex> lk(mu_);
    size_t n = 0;
    for (auto it = map_.begin(); it != map_.end();) {
      if (it->second.saved_name != name) { ++it; continue; }
      it->second.session->close();
      it = map_.erase(it);
      ++n;
    }
    return n;
  }

  /// 服务停止时关闭全部会话。`DbSession::~DbSession` 不会自动 `close()`，
  /// 若还有未提交事务，`close()` 里的「先回滚再断开 + 记日志」就会漏掉 ——
  /// 进程退出后数据库虽然也会回滚，但那没有可查的日志。这里显式收尾。
  void close_all() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& kv : map_) kv.second.session->close();
    map_.clear();
  }

 private:
  std::mutex mu_;
  std::atomic<uint64_t> next_id_{0};
  std::unordered_map<std::string, Entry> map_;
};

// 后端不支持元数据浏览时的统一响应
inline const char* const kNoMetaJson =
    "{\"ok\":false,\"error\":\"该后端暂不支持元数据浏览\"}";

/// 提取 JSON 布尔字段（容忍 "k":true 与 "k": true）
bool json_get_bool(const std::string& body, const std::string& key,
                   bool fallback = false) {
  const std::string pat = "\"" + key + "\"";
  size_t p = body.find(pat);
  if (p == std::string::npos) return fallback;
  p = body.find(':', p + pat.size());
  if (p == std::string::npos) return fallback;
  ++p;
  while (p < body.size() && std::isspace((unsigned char)body[p])) ++p;
  if (body.compare(p, 4, "true") == 0) return true;
  if (body.compare(p, 5, "false") == 0) return false;
  return fallback;
}

/// 提取 JSON 数字字段（如 "port":5432）
long long json_get_num(const std::string& body, const std::string& key,
                       long long fallback) {
  const std::string pat = "\"" + key + "\"";
  size_t p = body.find(pat);
  if (p == std::string::npos) return fallback;
  p = body.find(':', p + pat.size());
  if (p == std::string::npos) return fallback;
  ++p;
  while (p < body.size() && std::isspace((unsigned char)body[p])) ++p;
  size_t e = p;
  while (e < body.size() && (std::isdigit((unsigned char)body[e]) || body[e] == '-')) ++e;
  if (e == p) return fallback;
  try { return std::stoll(body.substr(p, e - p)); } catch (...) { return fallback; }
}

/// 提取 JSON 字符串数组字段，如 "params":["a","b"]
std::vector<std::string> json_get_array(const std::string& body,
                                        const std::string& key) {
  std::vector<std::string> out;
  const std::string pat = "\"" + key + "\"";
  size_t p = body.find(pat);
  if (p == std::string::npos) return out;
  p = body.find('[', p + pat.size());
  if (p == std::string::npos) return out;
  ++p;
  while (p < body.size()) {
    while (p < body.size() && std::isspace(static_cast<unsigned char>(body[p]))) ++p;
    if (p >= body.size() || body[p] == ']') break;
    if (body[p] == ',') { ++p; continue; }
    if (body[p] != '"') break;
    ++p;
    std::string item;
    while (p < body.size() && body[p] != '"') {
      if (body[p] == '\\' && p + 1 < body.size()) {
        char n = body[++p];
        switch (n) {
          case 'n': item += '\n'; break;
          case 't': item += '\t'; break;
          case 'r': item += '\r'; break;
          case 'b': item += '\b'; break;
          case 'f': item += '\f'; break;
          case 'u': {
            // \uXXXX -> UTF-8
            if (p + 4 < body.size()) {
              unsigned cp = 0;
              bool ok = true;
              for (int k = 1; k <= 4; ++k) {
                char h = body[p + k];
                unsigned d;
                if (h >= '0' && h <= '9') d = h - '0';
                else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                else { ok = false; break; }
                cp = cp * 16 + d;
              }
              if (ok) {
                p += 4;
                if (cp < 0x80) item += (char)cp;
                else if (cp < 0x800) {
                  item += (char)(0xC0 | (cp >> 6));
                  item += (char)(0x80 | (cp & 0x3F));
                } else {
                  item += (char)(0xE0 | (cp >> 12));
                  item += (char)(0x80 | ((cp >> 6) & 0x3F));
                  item += (char)(0x80 | (cp & 0x3F));
                }
              }
            }
            break;
          }
          default:  item += n;
        }
      } else {
        item += body[p];
      }
      ++p;
    }
    if (p < body.size()) ++p;
    out.push_back(std::move(item));
  }
  return out;
}

// 简易 JSON 字段提取（仅用于本项目的固定结构请求体）
std::string json_get(const std::string& body, const std::string& key) {
  const std::string pat = "\"" + key + "\"";
  size_t p = body.find(pat);
  if (p == std::string::npos) return {};
  p = body.find(':', p + pat.size());
  if (p == std::string::npos) return {};
  ++p;
  while (p < body.size() && std::isspace(static_cast<unsigned char>(body[p]))) ++p;
  if (p >= body.size() || body[p] != '"') return {};
  ++p;
  std::string out;
  while (p < body.size() && body[p] != '"') {
    if (body[p] == '\\' && p + 1 < body.size()) {
      char n = body[++p];
      switch (n) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        default:  out += n;
      }
    } else {
      out += body[p];
    }
    ++p;
  }
  return out;
}

// 提取 JSON 对象子串（用于嵌套的 connection 对象）
std::string json_get_object(const std::string& body, const std::string& key) {
  const std::string pat = "\"" + key + "\"";
  size_t p = body.find(pat);
  if (p == std::string::npos) return {};
  p = body.find(':', p + pat.size());
  if (p == std::string::npos) return {};
  p = body.find('{', p);
  if (p == std::string::npos) return {};
  size_t depth = 0;
  bool in_str = false;
  for (size_t i = p; i < body.size(); ++i) {
    const char c = body[i];
    if (in_str) {
      if (c == '\\') { ++i; continue; }
      if (c == '"') in_str = false;
      continue;
    }
    if (c == '"') { in_str = true; continue; }
    if (c == '{') ++depth;
    else if (c == '}') {
      if (--depth == 0) return body.substr(p, i - p + 1);
    }
  }
  return {};
}

/// 解析 `"values": {"col": <val>, ...}` —— 列名 -> (文本值, 是否 NULL)。
/// 值可以是字符串、数字、true/false 或 null；数字/布尔按原文当文本绑定，
/// 由驱动做类型转换（与 /api/query 的 params 一致）。也接受 `values: {}`。
struct InsertValue {
  std::string name;
  std::string value;
  bool is_null = false;
};
std::vector<InsertValue> json_get_values(const std::string& body,
                                         const std::string& key) {
  std::vector<InsertValue> out;
  const std::string pat = "\"" + key + "\"";
  size_t p = body.find(pat);
  if (p == std::string::npos) return out;
  p = body.find(':', p + pat.size());
  if (p == std::string::npos) return out;
  p = body.find('{', p);
  if (p == std::string::npos) return out;
  ++p;
  while (p < body.size()) {
    while (p < body.size() &&
           std::isspace(static_cast<unsigned char>(body[p]))) ++p;
    if (p >= body.size() || body[p] == '}') break;
    if (body[p] == ',') { ++p; continue; }
    if (body[p] != '"') break;          // 不是合法的对象成员，停止
    ++p;
    // 键（转义按 JSON 规则）
    std::string name;
    while (p < body.size() && body[p] != '"') {
      if (body[p] == '\\' && p + 1 < body.size()) {
        char n = body[++p];
        switch (n) {
          case 'n': name += '\n'; break;
          case 't': name += '\t'; break;
          case 'r': name += '\r'; break;
          default:  name += n;
        }
      } else {
        name += body[p];
      }
      ++p;
    }
    if (p >= body.size()) break;
    ++p;                                 // 跳过键的结束引号
    p = body.find(':', p);
    if (p == std::string::npos) break;
    ++p;
    while (p < body.size() &&
           std::isspace(static_cast<unsigned char>(body[p]))) ++p;
    if (p >= body.size()) break;

    InsertValue iv;
    iv.name = name;
    if (body[p] == '"') {
      ++p;
      while (p < body.size() && body[p] != '"') {
        if (body[p] == '\\' && p + 1 < body.size()) {
          char n = body[++p];
          switch (n) {
            case 'n': iv.value += '\n'; break;
            case 't': iv.value += '\t'; break;
            case 'r': iv.value += '\r'; break;
            case 'b': iv.value += '\b'; break;
            case 'f': iv.value += '\f'; break;
            case 'u': {
              if (p + 4 < body.size()) {
                unsigned cp = 0;
                bool ok = true;
                for (int k = 1; k <= 4; ++k) {
                  char h = body[p + k];
                  unsigned d;
                  if (h >= '0' && h <= '9') d = h - '0';
                  else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                  else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                  else { ok = false; break; }
                  cp = cp * 16 + d;
                }
                if (ok) {
                  p += 4;
                  if (cp < 0x80) iv.value += (char)cp;
                  else if (cp < 0x800) {
                    iv.value += (char)(0xC0 | (cp >> 6));
                    iv.value += (char)(0x80 | (cp & 0x3F));
                  } else {
                    iv.value += (char)(0xE0 | (cp >> 12));
                    iv.value += (char)(0x80 | ((cp >> 6) & 0x3F));
                    iv.value += (char)(0x80 | (cp & 0x3F));
                  }
                }
              }
              break;
            }
            default: iv.value += n;
          }
        } else {
          iv.value += body[p];
        }
        ++p;
      }
      if (p < body.size()) ++p;
    } else if (body.compare(p, 4, "null") == 0) {
      iv.is_null = true;
      p += 4;
    } else {
      // 数字 / true / false：按原文当文本绑定
      size_t e = p;
      while (e < body.size() && body[e] != ',' && body[e] != '}' &&
             !std::isspace(static_cast<unsigned char>(body[e]))) ++e;
      iv.value = body.substr(p, e - p);
      p = e;
    }
    out.push_back(std::move(iv));
  }
  return out;
}

}  // namespace

class UvdbServer::Impl {
 public:
  explicit Impl(const AppConfig& cfg)
      : cfg_(cfg),
        schedule_(app_.loop(), cfg.data_dir,
                  [this](std::function<void()> fn) {
                    app_.post(std::move(fn));
                  }),
        connections_(cfg.data_dir) {}

  bool start() {
    app_.set_port(cfg_.port);
    app_.set_max_body_size(cfg_.max_body);

    // 健康检查
    app_.get("/api/health", [](uvcpp_web_request&, uvcpp_web_response& resp,
                               uvcpp_web_next) {
      resp.json_str("{\"ok\":true,\"service\":\"uvcat\"}");
      resp.end();
    });

    // 后端能力清单：前端据此决定连接类型下拉与树节点展示
    app_.get("/api/backends", [](uvcpp_web_request&, uvcpp_web_response& resp,
                                 uvcpp_web_next) {
      struct Row { DbKind kind; const char* label; };
      static const Row rows[] = {
        {DbKind::MySQL,      "MySQL"},
        {DbKind::MariaDB,    "MariaDB"},
        {DbKind::PostgreSQL, "PostgreSQL"},
        {DbKind::SQLServer,  "SQL Server"},
        {DbKind::Oracle,     "Oracle"},
        {DbKind::SQLite,     "SQLite"},
        {DbKind::MongoDB,    "MongoDB"},
        {DbKind::Redis,      "Redis"},
        {DbKind::Snowflake,  "Snowflake"},
      };
      std::ostringstream o;
      o << "{\"ok\":true,\"backends\":[";
      bool first = true;
      for (const auto& r : rows) {
        if (!first) o << ',';
        first = false;
        o << "{\"kind\":\"" << to_string(r.kind) << "\""
          << ",\"label\":\"" << r.label << "\""
          << ",\"available\":" << (backend_available(r.kind) ? "true" : "false")
          << "}";
      }
      o << "]}";
      resp.json_str(o.str());
      resp.end();
    });

    // 建立连接
    app_.post("/api/connect", [this](uvcpp_web_request& req,
                                     uvcpp_web_response& resp,
                                     uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      auto kind_s = json_get(body, "kind");
      ConnectionSpec spec;
      spec.kind = db_kind_from_string(kind_s.empty() ? "mysql" : kind_s);
      spec.host = json_get(body, "host");
      spec.user = json_get(body, "user");
      spec.password = json_get(body, "password");
      spec.database = json_get(body, "database");
      // 端口既可能是数字也可能带引号
      const uint16_t default_port = (spec.kind == DbKind::PostgreSQL) ? 5432
                                : (spec.kind == DbKind::MongoDB)    ? 27017
                                : (spec.kind == DbKind::SQLServer)  ? 1433
                                : (spec.kind == DbKind::Oracle)     ? 1521
                                : 3306;
      spec.port = static_cast<uint16_t>(json_get_num(body, "port", default_port));
      const std::string ps = json_get(body, "port");
      if (!ps.empty()) { try { spec.port = (uint16_t)std::stoul(ps); } catch (...) {} }
      if (spec.host.empty()) spec.host = "127.0.0.1";
      spec.ssl_mode = json_get(body, "ssl_mode");
      spec.ssl_ca   = json_get(body, "ssl_ca");
      spec.ssl_cert = json_get(body, "ssl_cert");
      spec.ssl_key  = json_get(body, "ssl_key");

      auto* rp = &resp;
      auto* reg = &sessions_;
      uvcpp_web_next n = next;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [reg, spec, rp](uvcpp_work*) {
            // 工作线程：建立连接（阻塞）
            try {
              std::string id = reg->create(spec);
              rp->json_str("{\"ok\":true,\"connection_id\":\"" + id + "\"}");
            } catch (const std::exception& e) {
              rp->status(400).json_str(
                  "{\"ok\":false,\"error\":\"" + json_escape(e.what()) + "\"}");
            }
            rp->end();
          },
          [n, w](uvcpp_work*, int) {
            n();       // 回 loop 线程继续
            delete w;
          });
    });

    // 断开
    app_.post("/api/disconnect", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      auto id = json_get(body, "connection_id");
      bool ok = sessions_.drop(id);
      resp.json_str(std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
      resp.end();
    });

    // 执行查询
    app_.post("/api/query", [this](uvcpp_web_request& req,
                                   uvcpp_web_response& resp,
                                   uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      auto id = json_get(body, "connection_id");
      auto sql = json_get(body, "sql");
      auto params = json_get_array(body, "params");

      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }

      auto* rp = &resp;
      uvcpp_web_next n = next;
      size_t max_rows = cfg_.max_rows;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [sess, sql, params, rp, max_rows](uvcpp_work*) {
            ResultSet rs = params.empty() ? sess->query(sql)
                                          : sess->query(sql, params);
            if (rs.rows.size() > max_rows) rs.rows.resize(max_rows);
            rp->json_str(result_to_json(rs));
            rp->end();
          },
          [n, w](uvcpp_work*, int) {
            n();
            delete w;
          });
    });

    // 结果分页：把用户 SQL 包一层，按后端方言取 limit/offset。
    app_.post("/api/query/page", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string sql = json_get(body, "sql");
      auto params = json_get_array(body, "params");
      const long long req_limit = json_get_num(body, "limit",
                                               static_cast<long long>(cfg_.max_rows));
      const long long req_offset = json_get_num(body, "offset", 0);
      const bool want_count = json_get_bool(body, "count");

      auto fail = [&resp](const std::string& msg) {
        resp.json_str("{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (sql.empty()) { fail("sql 不能为空"); return; }
      if (req_limit <= 0) { fail("limit 必须大于 0"); return; }
      if (req_offset < 0) { fail("offset 不能为负数"); return; }

      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);
      const size_t max_rows = cfg_.max_rows;
      const uint64_t requested = static_cast<uint64_t>(req_limit);
      const uint64_t limit = requested > max_rows ? max_rows : requested;
      const bool truncated = requested > max_rows;
      const uint64_t offset = static_cast<uint64_t>(req_offset);
      // 多取一行判断是否还有下一页；结果里仍然只返回 limit 行。
      const uint64_t fetch = limit + 1;

      run_async(resp, next, [sess, kind, sql, params, offset, fetch, limit,
                             want_count, truncated](std::string* out) {
        PagingSql page;
        std::string err;
        auto emit_error = [&](const std::string& msg) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(sanitize_error(msg)) + "\"}";
          return true;
        };
        if (!build_page_sql(kind, sql, params, offset, fetch, &page, &err))
          return emit_error(err);

        ResultSet rs = page.params.empty() ? sess->query(page.sql)
                                           : sess->query(page.sql, page.params);
        if (!rs.ok) return emit_error(rs.error);
        if (kind == DbKind::Oracle) strip_oracle_page_helper(&rs);

        bool has_more = rs.rows.size() > limit;
        if (rs.rows.size() > limit) rs.rows.resize(limit);

        bool count_ok = false;
        uint64_t total = 0;
        uint64_t count_ms = 0;
        if (want_count) {
          PagingSql count;
          if (build_count_sql(kind, sql, params, &count, &err)) {
            ResultSet crs = count.params.empty() ? sess->query(count.sql)
                                                 : sess->query(count.sql, count.params);
            count_ms = crs.elapsed_ms;
            if (crs.ok && !crs.rows.empty() && !crs.rows[0].empty()) {
              try {
                total = std::stoull(crs.rows[0][0]);
                count_ok = true;
              } catch (...) {
                count_ok = false;
              }
            }
          }
          // 计数失败不影响分页结果，total 返回 null。
        }

        std::ostringstream o;
        o << "{\"ok\":true"
          << ",\"limit\":" << limit
          << ",\"offset\":" << offset
          << ",\"truncated\":" << (truncated ? "true" : "false")
          << ",\"has_more\":" << (has_more ? "true" : "false")
          << ",\"elapsed_ms\":" << (rs.elapsed_ms + count_ms)
          << ",\"columns\":[";
        for (size_t i = 0; i < rs.columns.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(rs.columns[i].name) << "\""
            << ",\"type\":\"" << json_escape(rs.columns[i].type) << "\"}";
        }
        o << "],\"rows\":[";
        for (size_t r = 0; r < rs.rows.size(); ++r) {
          if (r) o << ',';
          o << '[';
          for (size_t c = 0; c < rs.rows[r].size(); ++c) {
            if (c) o << ',';
            o << '"' << json_escape(rs.rows[r][c]) << '"';
          }
          o << ']';
        }
        o << ']';
        if (want_count) {
          if (count_ok) o << ",\"total\":" << total;
          else          o << ",\"total\":null";
        }
        o << "}";
        *out = o.str();
        return true;
      });
    });

    // 结果导出（CSV / JSON / SQL）
    app_.post("/api/export", [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string sql = json_get(body, "sql");
      std::string format = json_get(body, "format");
      std::string schema = json_get(body, "schema");
      std::string table = json_get(body, "table");
      bool bom = json_get_bool(body, "bom", true);
      auto params = json_get_array(body, "params");
      if (format.empty()) format = "csv";

      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      auto* rp = &resp;
      uvcpp_web_next n = next;
      size_t max_rows = cfg_.max_rows;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(app_.loop(),
        [sess, sql, params, format, schema, table, bom, rp, max_rows](uvcpp_work*) {
          ResultSet rs = params.empty() ? sess->query(sql) : sess->query(sql, params);
          if (!rs.ok) {
            rp->status(400).json_str("{\"ok\":false,\"error\":\"" +
                                     json_escape(sanitize_error(rs.error)) + "\"}");
            rp->end();
            return;
          }
          if (rs.rows.size() > max_rows) rs.rows.resize(max_rows);
          ExportOptions opt;
          opt.csv_bom = bom;
          std::string content;
          std::string ctype = "text/plain; charset=utf-8";
          std::string filename = "export";
          if (format == "json") {
            content = ResultExporter::to_json(rs);
            ctype = "application/json; charset=utf-8";
            filename += ".json";
          } else if (format == "sql") {
            content = ResultExporter::to_sql_inserts(rs, schema, table);
            ctype = "text/plain; charset=utf-8";
            filename += ".sql";
          } else {
            content = ResultExporter::to_csv(rs, opt);
            ctype = "text/csv; charset=utf-8";
            filename += ".csv";
          }
          rp->set_header("Content-Type", ctype);
          rp->set_header("Content-Disposition",
                         "attachment; filename=\"" + filename + "\"");
          rp->text(content);
          rp->end();
        },
        [n, w](uvcpp_work*, int) { n(); delete w; });
    });

    // 取消查询：需要一个独立连接执行 KILL / pg_cancel_backend
    app_.post("/api/cancel", [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const uint64_t sid = sess->server_session_id();
      if (sid == 0) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"backend does not expose a session id\"}");
        resp.end(); return;
      }
      // 用同一后端另开一个连接执行取消
      const DbKind kind = sessions_.kind_of(id);
      // 我们不知道原连接参数；由调用方在请求体里附带（或复用同一 dsn）
      auto spec_kind = kind;
      auto conn = make_session(spec_kind);
      if (!conn) { resp.status(400).json_str("{\"ok\":false,\"error\":\"cannot open cancel connection\"}"); resp.end(); return; }

      ConnectionSpec cs;
      cs.kind = kind;
      cs.host = json_get(body, "host");
      cs.user = json_get(body, "user");
      cs.password = json_get(body, "password");
      cs.database = json_get(body, "database");
      cs.port = (uint16_t)json_get_num(body, "port",
                    kind == DbKind::PostgreSQL ? 5432 : 3306);

      std::string err;
      if (!conn->open(cs)) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(conn->last_error()) + "\"}");
        resp.end(); return;
      }
      std::string sql;
      if (kind == DbKind::PostgreSQL) {
        sql = "SELECT pg_cancel_backend(" + std::to_string(sid) + ")";
      } else {
        sql = "KILL QUERY " + std::to_string(sid);
      }
      ResultSet rs = conn->query(sql);
      conn->close();
      std::ostringstream o;
      o << "{\"ok\":" << (rs.ok ? "true" : "false")
        << ",\"session_id\":" << sid
        << ",\"sql\":\"" << json_escape(sql) << "\"";
      if (!rs.ok) o << ",\"error\":\"" << json_escape(sanitize_error(rs.error)) << "\"";
      o << "}";
      resp.json_str(o.str());
      resp.end();
    });

    // ---- 执行计划 / 权限 / 序列 / 字符集 ----
    app_.post("/api/explain", [this](uvcpp_web_request& req,
                                     uvcpp_web_response& resp,
                                     uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string sql = json_get(body, "sql");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, sql](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ExtrasService ex(*sess, *meta);
        ExplainResult r = ex.explain(sql);
        std::ostringstream o;
        o << "{\"ok\":" << (r.ok ? "true" : "false")
          << ",\"format\":\"" << json_escape(r.format) << "\"";
        if (r.ok) {
          o << ",\"plan\":\"" << json_escape(r.plan) << "\"";
          o << ",\"columns\":[";
          for (size_t i = 0; i < r.columns.size(); ++i) {
            if (i) o << ',';
            o << '"' << json_escape(r.columns[i]) << '"';
          }
          o << "],\"rows\":[";
          for (size_t i = 0; i < r.rows.size(); ++i) {
            if (i) o << ',';
            o << '[';
            for (size_t j = 0; j < r.rows[i].size(); ++j) {
              if (j) o << ',';
              o << '"' << json_escape(r.rows[i][j]) << '"';
            }
            o << ']';
          }
          o << "]";
        } else {
          o << ",\"error\":\"" << json_escape(r.error) << "\"";
        }
        o << "}";
        *out = o.str();
        return true;
      });
    });

    app_.get("/api/meta/sequences", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ExtrasService ex(*sess, *meta);
        std::vector<SequenceInfo> v; std::string err;
        if (!ex.list_sequences(schema, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}"; return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"sequences\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"start\":\"" << json_escape(v[i].start_value) << "\""
            << ",\"increment\":\"" << json_escape(v[i].increment) << "\""
            << ",\"min\":\"" << json_escape(v[i].min_value) << "\""
            << ",\"max\":\"" << json_escape(v[i].max_value) << "\""
            << ",\"cycle\":\"" << json_escape(v[i].cycle) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    app_.get("/api/meta/privileges", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ExtrasService ex(*sess, *meta);
        std::vector<PrivilegeInfo> v; std::string err;
        if (!ex.list_privileges(schema, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}"; return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"privileges\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"grantee\":\"" << json_escape(v[i].grantee) << "\""
            << ",\"host\":\"" << json_escape(v[i].grantee_host) << "\""
            << ",\"privilege\":\"" << json_escape(v[i].privilege) << "\""
            << ",\"object\":\"" << json_escape(v[i].object) << "\""
            << ",\"grantable\":\"" << json_escape(v[i].grantable) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    app_.post("/api/meta/grant", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string grantee = json_get(body, "grantee");
      std::string privs = json_get(body, "privileges");
      std::string object = json_get(body, "object");
      bool revoke = json_get_bool(body, "revoke");
      bool wgo = json_get_bool(body, "with_grant_option");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, grantee, privs, object, revoke, wgo](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ExtrasService ex(*sess, *meta);
        std::string sql, err;
        bool ok = revoke ? ex.revoke(grantee, privs, object, &sql, &err)
                         : ex.grant(grantee, privs, object, wgo, &sql, &err);
        std::ostringstream o;
        o << "{\"ok\":" << (ok ? "true" : "false")
          << ",\"sql\":\"" << json_escape(sql) << "\"";
        if (!ok) o << ",\"error\":\"" << json_escape(err) << "\"";
        o << "}";
        *out = o.str();
        return true;
      });
    });

    // 用户详情
    app_.get("/api/meta/user_details", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ExtrasService ex(*sess, *meta);
        std::vector<ExtrasService::UserDetail> v; std::string err;
        if (!ex.list_user_details(&v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}"; return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"users\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"host\":\"" << json_escape(v[i].host) << "\""
            << ",\"attributes\":\"" << json_escape(v[i].attributes) << "\""
            << ",\"created\":\"" << json_escape(v[i].created) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // 服务器级权限
    app_.get("/api/meta/server_privileges", [this](uvcpp_web_request& req,
                                                   uvcpp_web_response& resp,
                                                   uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ExtrasService ex(*sess, *meta);
        std::vector<PrivilegeInfo> v; std::string err;
        if (!ex.list_server_privileges(&v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}"; return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"privileges\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"grantee\":\"" << json_escape(v[i].grantee) << "\""
            << ",\"host\":\"" << json_escape(v[i].grantee_host) << "\""
            << ",\"privilege\":\"" << json_escape(v[i].privilege) << "\""
            << ",\"object\":\"" << json_escape(v[i].object) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // 用户管理（改密码 / 改属性 / 删除）
    app_.post("/api/user/alter", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string user = json_get(body, "user");
      std::string host = json_get(body, "host");
      std::string password = json_get(body, "password");
      std::string attributes = json_get(body, "attributes");
      bool drop = json_get_bool(body, "drop");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, user, host, password, attributes, drop](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ExtrasService ex(*sess, *meta);
        std::string sql, err;
        bool ok = false;
        if (drop) {
          ok = ex.drop_user(user, host, &sql, &err);
        } else if (!password.empty()) {
          ok = ex.alter_password(user, host, password, &sql, &err);
        } else if (!attributes.empty()) {
          ok = ex.alter_user(user, host, attributes, &sql, &err);
        } else {
          err = "需要 password / attributes / drop 之一";
        }
        std::ostringstream o;
        o << "{\"ok\":" << (ok ? "true" : "false")
          << ",\"sql\":\"" << json_escape(sql) << "\"";
        if (!ok) o << ",\"error\":\"" << json_escape(err) << "\"";
        o << "}";
        *out = o.str();
        return true;
      });
    });

    // 对象操作：重命名 / 清空 / 删除
    app_.post("/api/object/op", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string op = json_get(body, "op");        // rename|truncate|drop
      std::string kind_s = json_get(body, "kind");  // table|view|sequence|index|procedure|function
      std::string schema = json_get(body, "schema");
      std::string name = json_get(body, "name");
      std::string new_name = json_get(body, "new_name");
      bool cascade = json_get_bool(body, "cascade");

      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind dk = sessions_.kind_of(id);
      run_async(resp, next, [sess, dk, op, kind_s, schema, name, new_name, cascade](std::string* out) {
        auto meta = make_metadata_provider(dk, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ObjectService os(*sess, *meta);
        ObjectKind kind = ObjectKind::Table;
        if (kind_s == "view") kind = ObjectKind::View;
        else if (kind_s == "sequence") kind = ObjectKind::Sequence;
        else if (kind_s == "index") kind = ObjectKind::Index;
        else if (kind_s == "procedure") kind = ObjectKind::Procedure;
        else if (kind_s == "function") kind = ObjectKind::Function;

        ObjectOpResult r;
        if (op == "rename") r = os.rename(kind, schema, name, new_name);
        else if (op == "truncate") r = os.truncate(schema, name);
        else if (op == "drop") r = os.drop(kind, schema, name, true, cascade);
        else { *out = "{\"ok\":false,\"error\":\"unknown op\"}"; return true; }

        std::ostringstream o;
        o << "{\"ok\":" << (r.ok ? "true" : "false")
          << ",\"sql\":\"" << json_escape(r.sql) << "\"";
        if (!r.error.empty()) o << ",\"error\":\"" << json_escape(r.error) << "\"";
        o << "}";
        *out = o.str();
        return true;
      });
    });

    app_.get("/api/meta/charsets", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        ExtrasService ex(*sess, *meta);
        std::vector<CharsetInfo> v; std::string err;
        if (!ex.list_charsets(&v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}"; return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"charsets\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"charset\":\"" << json_escape(v[i].charset) << "\""
            << ",\"description\":\"" << json_escape(v[i].description) << "\""
            << ",\"default_collation\":\"" << json_escape(v[i].default_collation) << "\""
            << ",\"maxlen\":\"" << json_escape(v[i].maxlen) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // ---- 官方格式备份 / 还原 ----
    app_.post("/api/backup/native", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string output = json_get(body, "output");
      std::string fmt = json_get(body, "format");
      std::string restore_from = json_get(body, "restore_from");
      bool with_schema = json_get_bool(body, "schema_part", true);
      bool with_data = json_get_bool(body, "data", true);
      auto tables = json_get_array(body, "tables");

      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      ConnectionSpec spec = sessions_.spec_of(id);

      NativeFormat nf = NativeFormat::SqlDump;
      if (fmt == "pg_custom")      nf = NativeFormat::PgCustom;
      else if (fmt == "mssql_bak") nf = NativeFormat::SqlServerBak;
      else if (fmt == "mongo_archive") nf = NativeFormat::MongoArchive;
      else if (fmt == "mongo_dir") nf = NativeFormat::MongoDir;
      else if (fmt == "sqlite_file") nf = NativeFormat::SqliteFile;

      run_async(resp, next, [sess, kind, spec, schema, output, nf, restore_from,
                             with_schema, with_data, tables](std::string* out) {
        NativeBackupService svc(*sess, spec);
        NativeResult r;
        if (!restore_from.empty()) {
          r = svc.restore(schema, restore_from, nf);
        } else {
          NativeBackupOptions opt;
          opt.format = nf;
          opt.output = output;
          opt.with_schema = with_schema;
          opt.with_data = with_data;
          opt.tables = tables;
          r = svc.backup(schema, opt);
        }
        std::ostringstream o;
        o << "{\"ok\":" << (r.ok ? "true" : "false")
          << ",\"output\":\"" << json_escape(r.output) << "\""
          << ",\"bytes\":" << r.bytes;
        if (!r.error.empty()) o << ",\"error\":\"" << json_escape(r.error) << "\"";
        if (!r.command.empty()) o << ",\"command\":\"" << json_escape(r.command) << "\"";
        if (!r.stderr_tail.empty())
          o << ",\"stderr\":\"" << json_escape(r.stderr_tail) << "\"";
        o << "}";
        *out = o.str();
        return true;
      });
    });

    // ---- 数据传输（结构 + 数据一次搬完）----
    app_.post("/api/transfer", [this](uvcpp_web_request& req,
                                      uvcpp_web_response& resp,
                                      uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string srcid = json_get(body, "src_connection_id");
      std::string dstid = json_get(body, "dst_connection_id");
      std::string src_schema = json_get(body, "src_schema");
      std::string dst_schema = json_get(body, "dst_schema");
      bool apply = json_get_bool(body, "apply");
      bool with_structure = json_get_bool(body, "structure", true);
      bool with_data = json_get_bool(body, "data", true);
      const long long commit_batch2 = json_get_num(body, "commit_batch", 500);
      auto tables = json_get_array(body, "tables");

      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"need src and dst connections\"}");
        resp.end(); return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);
      run_async(resp, next, [s1, s2, k1, k2, src_schema, dst_schema, apply,
                             with_structure, with_data, tables, commit_batch2](std::string* out) {
        auto m1 = make_metadata_provider(k1, *s1);
        auto m2 = make_metadata_provider(k2, *s2);
        if (!m1 || !m2) { *out = kNoMetaJson; return true; }

        std::vector<std::string> failures;
        std::string err;
        std::string struct_script, data_script;
        uint64_t changes = 0, inserts = 0, updates = 0;

        if (with_structure) {
          StructSyncService svc(*s1, *m1, *s2, *m2);
          StructSyncOptions opt;
          StructSyncReport rep;
          if (!svc.diff(src_schema, dst_schema, opt, &rep, &err)) {
            *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
            return true;
          }
          struct_script = rep.ddl_script;
          changes = rep.changes;
          if (apply && !struct_script.empty()) svc.apply(struct_script, &failures, &err);
        }

        // 结构应用成功后才搬数据（否则列可能不存在）
        if (with_data && (!apply || failures.empty())) {
          DataSyncService dsvc(*s1, *m1, *s2, *m2);
          DataSyncOptions opt;
          opt.tables = tables;
          DataSyncReport rep;
          if (!dsvc.diff(src_schema, dst_schema, opt, &rep, &err)) {
            *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
            return true;
          }
          data_script = rep.sql_script;
          inserts = rep.inserts; updates = rep.updates;
          if (apply && !data_script.empty())
            dsvc.apply(data_script, &failures, &err, (size_t)commit_batch2);
        }

        std::ostringstream o;
        o << "{\"ok\":" << ((!apply || failures.empty()) ? "true" : "false")
          << ",\"applied\":" << (apply ? "true" : "false")
          << ",\"structure_changes\":" << changes
          << ",\"data_inserts\":" << inserts
          << ",\"data_updates\":" << updates
          << ",\"structure_script\":\"" << json_escape(struct_script) << "\""
          << ",\"data_script\":\"" << json_escape(data_script) << "\""
          << ",\"failures\":[";
        for (size_t i = 0; i < failures.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(failures[i]) << '"';
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // ---- 结构同步 / 数据同步 ----
    // 需要两个连接：src_connection_id 与 dst_connection_id
    app_.post("/api/sync/structure", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string srcid = json_get(body, "src_connection_id");
      std::string dstid = json_get(body, "dst_connection_id");
      std::string src_schema = json_get(body, "src_schema");
      std::string dst_schema = json_get(body, "dst_schema");
      bool apply = json_get_bool(body, "apply");
      bool include_drops = json_get_bool(body, "include_drops");

      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"need src and dst connections\"}");
        resp.end(); return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);
      run_async(resp, next, [s1, s2, k1, k2, src_schema, dst_schema, apply, include_drops](std::string* out) {
        auto m1 = make_metadata_provider(k1, *s1);
        auto m2 = make_metadata_provider(k2, *s2);
        if (!m1 || !m2) { *out = kNoMetaJson; return true; }
        StructSyncService svc(*s1, *m1, *s2, *m2);
        StructSyncOptions opt;
        opt.include_drops = include_drops;
        StructSyncReport rep;
        std::string err;
        if (!svc.diff(src_schema, dst_schema, opt, &rep, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return true;
        }
        std::vector<std::string> failures;
        if (apply && !rep.ddl_script.empty()) svc.apply(rep.ddl_script, &failures, &err);

        std::ostringstream o;
        o << "{\"ok\":" << ((!apply || failures.empty()) ? "true" : "false")
          << ",\"changes\":" << rep.changes
          << ",\"diffs\":[";
        for (size_t i = 0; i < rep.diffs.size(); ++i) {
          if (i) o << ',';
          const auto& d = rep.diffs[i];
          o << "{\"kind\":\"" << to_string(d.kind) << "\""
            << ",\"table\":\"" << json_escape(d.table) << "\""
            << ",\"column\":\"" << json_escape(d.column) << "\""
            << ",\"source\":\"" << json_escape(d.source_value) << "\""
            << ",\"target\":\"" << json_escape(d.target_value) << "\"}";
        }
        o << "],\"script\":\"" << json_escape(rep.ddl_script) << "\""
          << ",\"warnings\":[";
        for (size_t i = 0; i < rep.warnings.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(rep.warnings[i]) << '"';
        }
        o << "],\"applied\":" << (apply ? "true" : "false")
          << ",\"failures\":[";
        for (size_t i = 0; i < failures.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(failures[i]) << '"';
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    app_.post("/api/sync/data", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string srcid = json_get(body, "src_connection_id");
      std::string dstid = json_get(body, "dst_connection_id");
      std::string src_schema = json_get(body, "src_schema");
      std::string dst_schema = json_get(body, "dst_schema");
      bool apply = json_get_bool(body, "apply");
      bool include_deletes = json_get_bool(body, "include_deletes");
      auto tables = json_get_array(body, "tables");
      const std::string conflict = json_get(body, "conflict");   // "" | "delete_insert"
      const long long commit_batch = json_get_num(body, "commit_batch", 500);

      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"need src and dst connections\"}");
        resp.end(); return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);
      run_async(resp, next, [s1, s2, k1, k2, src_schema, dst_schema, apply,
                             include_deletes, tables, conflict, commit_batch](std::string* out) {
        auto m1 = make_metadata_provider(k1, *s1);
        auto m2 = make_metadata_provider(k2, *s2);
        if (!m1 || !m2) { *out = kNoMetaJson; return true; }
        DataSyncService svc(*s1, *m1, *s2, *m2);
        DataSyncOptions opt;
        opt.tables = tables;
        opt.include_deletes = include_deletes;
        if (conflict == "delete_insert") opt.conflict = ConflictMode::DeleteInsert;
        DataSyncReport rep;
        std::string err;
        if (!svc.diff(src_schema, dst_schema, opt, &rep, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return true;
        }
        std::vector<std::string> failures;
        if (apply && !rep.sql_script.empty())
          svc.apply(rep.sql_script, &failures, &err, (size_t)commit_batch);

        std::ostringstream o;
        o << "{\"ok\":" << ((!apply || failures.empty()) ? "true" : "false")
          << ",\"rows_compared\":" << rep.rows_compared
          << ",\"inserts\":" << rep.inserts
          << ",\"updates\":" << rep.updates
          << ",\"deletes\":" << rep.deletes
          << ",\"script\":\"" << json_escape(rep.sql_script) << "\""
          << ",\"warnings\":[";
        for (size_t i = 0; i < rep.warnings.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(rep.warnings[i]) << '"';
        }
        o << "],\"applied\":" << (apply ? "true" : "false")
          << ",\"failures\":[";
        for (size_t i = 0; i < failures.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(failures[i]) << '"';
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // 新建对象（数据库 / 表 / 视图 / 例程 / 用户 / 事件 / 表空间）
    app_.post("/api/create/:kind", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      const std::string* kindp = req.param("kind");
      std::string kind = kindp ? *kindp : "";
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind dk = sessions_.kind_of(id);
      const auto dialect = (dk == DbKind::PostgreSQL)
                            ? ObjectCreator::Dialect::PostgreSQL
                            : (dk == DbKind::SQLServer)
                              ? ObjectCreator::Dialect::SQLServer
                              : (dk == DbKind::Oracle)
                                ? ObjectCreator::Dialect::Oracle
                                : ObjectCreator::Dialect::MySQL;
      const bool preview = json_get_bool(body, "preview");

      run_async(resp, next, [sess, dialect, kind, body, preview](std::string* out) {
        ObjectCreator oc(*sess, dialect);
        CreateResult r;
        auto arr = json_get_array(body, "columns");   // 简化：列名列表

        if (kind == "database") {
          CreateDatabaseRequest q;
          q.name = json_get(body, "name");
          q.charset = json_get(body, "charset");
          if (q.charset.empty()) q.charset = "utf8mb4";
          q.collation = json_get(body, "collation");
          if (q.collation.empty()) q.collation = "utf8mb4_unicode_ci";
          if (preview) { r.ok = true; r.sql = ObjectCreator::build_create_database(q, dialect); }
          else r = oc.create_database(q);
        } else if (kind == "table") {
          CreateTableRequest q;
          q.schema = json_get(body, "schema");
          q.name = json_get(body, "name");
          q.engine = json_get(body, "engine");
          if (q.engine.empty()) q.engine = "InnoDB";
          q.charset = json_get(body, "charset");
          if (q.charset.empty()) q.charset = "utf8mb4";
          q.comment = json_get(body, "comment");
          q.primary_key = json_get_array(body, "primary_key");
          // columns 支持两种写法：
          //   a) 简单串 "name type[ 修饰符...]"，修饰符会被剥离
          //   b) 结构化对象 {name,type,not_null,auto_increment,primary_key,
          //                 default,comment}（见 columns_spec）
          auto strip_flags = [](std::string& ty, const std::string& flag) -> bool {
            const std::string up = ty;
            auto pos = up.find(flag);
            if (pos == std::string::npos) return false;
            ty.erase(pos, flag.size());
            return true;
          };
          for (const auto& spec : arr) {
            std::istringstream is(spec);
            CreateTableColumn c;
            is >> c.name;
            std::string ty;
            std::getline(is, ty);
            if (!ty.empty() && ty[0] == ' ') ty.erase(0, 1);

            auto upper = [](std::string s) {
              for (char& ch : s) ch = (char)std::toupper((unsigned char)ch);
              return s;
            };
            std::string tyU = upper(ty);
            auto has = [&](const char* f) { return tyU.find(f) != std::string::npos; };
            if (has("PRIMARY KEY")) c.primary_key = true;
            if (has("AUTO_INCREMENT") || has("IDENTITY")) c.auto_increment = true;
            if (has("NOT NULL")) c.not_null = true;

            // 从类型串里剥掉修饰符，只留类型本体
            strip_flags(ty, "PRIMARY KEY");
            strip_flags(ty, "AUTO_INCREMENT");
            strip_flags(ty, "NOT NULL");
            strip_flags(ty, "IDENTITY");
            // 去掉遗留的多余空格
            while (!ty.empty() && (ty.back() == ' ' || ty.back() == '\t')) ty.pop_back();
            while (!ty.empty() && (ty.front() == ' ' || ty.front() == '\t')) ty.erase(0,1);
            c.type = ty;
            q.columns.push_back(std::move(c));
          }
          if (preview) { r.ok = true; r.sql = ObjectCreator::build_create_table(q, dialect); }
          else r = oc.create_table(q);
        } else if (kind == "view") {
          CreateViewRequest q;
          q.schema = json_get(body, "schema");
          q.name = json_get(body, "name");
          q.select_sql = json_get(body, "select");
          if (preview) { r.ok = true; r.sql = ObjectCreator::build_create_view(q, dialect); }
          else r = oc.create_view(q);
        } else if (kind == "routine") {
          CreateRoutineRequest q;
          q.schema = json_get(body, "schema");
          q.name = json_get(body, "name");
          q.type = json_get(body, "type");
          if (q.type.empty()) q.type = "PROCEDURE";
          q.params = json_get(body, "params");
          q.body = json_get(body, "body");
          q.returns = json_get(body, "returns");
          r = oc.create_routine(q);
        } else if (kind == "user") {
          CreateUserRequest q;
          q.name = json_get(body, "name");
          q.host = json_get(body, "host");
          if (q.host.empty()) q.host = "%";
          q.password = json_get(body, "password");
          r = oc.create_user(q);
        } else if (kind == "event") {
          CreateEventRequest q;
          q.schema = json_get(body, "schema");
          q.name = json_get(body, "name");
          q.schedule = json_get(body, "schedule");
          q.body = json_get(body, "body");
          r = oc.create_event(q);
        } else if (kind == "tablespace") {
          r = oc.create_tablespace(json_get(body, "name"), json_get(body, "path"));
        } else {
          *out = "{\"ok\":false,\"error\":\"unknown kind\"}";
          return true;
        }

        std::ostringstream o;
        o << "{\"ok\":" << (r.ok ? "true" : "false")
          << ",\"sql\":\"" << json_escape(r.sql) << "\"";
        if (!r.error.empty()) o << ",\"error\":\"" << json_escape(r.error) << "\"";
        o << "}";
        *out = o.str();
        return true;
      });
    });

    // ---- 连接配置（保存的连接列表）----
    register_connection_routes();

    std::string conn_err;
    if (!connections_.load(&conn_err)) {
      std::fprintf(stderr, "uvcat: connections.json 读取失败: %s\n",
                   conn_err.c_str());
    } else if (!conn_err.empty()) {
      std::fprintf(stderr, "uvcat: connections.json: %s\n",
                   conn_err.c_str());
    }

    // ---- 元数据 API（对象树）----
    // 统一形式：GET /api/meta/<what>?connection_id=c1&schema=...&table=...
    register_metadata_routes();
    register_search_routes();
    register_edit_routes();
    register_backup_routes();
    register_schedule_routes();
    register_import_routes();
    register_tx_routes();

    std::string sched_err;
    if (!schedule_.load(&sched_err)) {
      std::fprintf(stderr, "uvcat: schedules.json 读取失败: %s\n",
                   sched_err.c_str());
    }

    // 根路径 → index.html
    std::string root = cfg_.web_root;
    app_.get("/", [root](uvcpp_web_request&, uvcpp_web_response& resp,
                         uvcpp_web_next) {
      std::string path = root + "/index.html";
      FILE* f = std::fopen(path.c_str(), "rb");
      if (!f) {
        resp.status(500).text("web/index.html not found at " + path);
        resp.end();
        return;
      }
      std::string html;
      char buf[8192];
      size_t n;
      while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) html.append(buf, n);
      std::fclose(f);
      resp.set_header("Content-Type", "text/html; charset=utf-8");
      resp.html(html);
      resp.end();
    });

    // 其余静态资源
    if (!cfg_.web_root.empty()) {
      app_.serve_static("/static", cfg_.web_root);
    }

    int rc = app_.start();
    if (rc != 0) {
      std::fprintf(stderr, "uvcat: failed to bind %s:%u\n",
                   cfg_.bind.c_str(), cfg_.port);
      return false;
    }
    // 定时器句柄必须在事件循环线程上建
    app_.post([this]() { schedule_.start_timer(); });
    return true;
  }

  void join() { app_.join(); }
  void stop() {
    schedule_.request_stop();
    app_.stop();
    // 未提交事务的会话在退出前回滚一次（close() 内部记一行日志）。
    // 此时事件循环已停，但驱动调用本身是同步的、可以安全执行。
    sessions_.close_all();
  }

 private:
  /// 把一个元数据任务投到工作线程执行
  template <typename Fn>
  void run_async(uvcpp_web_response& resp, uvcpp_web_next next, Fn fn) {
    auto* rp = &resp;
    uvcpp_web_next n = next;
    auto* w = new uvcpp_work();
    w->init();
    w->queue_work(
        app_.loop(),
        [fn, rp](uvcpp_work*) {
          std::string json;
          bool ok = fn(&json);
          if (!ok) {
            rp->status(500).json_str(json);
          } else {
            rp->json_str(json);
          }
          rp->end();
        },
        [n, w](uvcpp_work*, int) {
          n();
          delete w;
        });
  }

  /// 与 run_async 相同，但由任务自己决定 HTTP 状态码（冲突 409 等）。
  /// fn 返回状态码；返回 0 视为 500。
  template <typename Fn>
  void run_async_status(uvcpp_web_response& resp, uvcpp_web_next next, Fn fn) {
    auto* rp = &resp;
    uvcpp_web_next n = next;
    auto* w = new uvcpp_work();
    w->init();
    w->queue_work(
        app_.loop(),
        [fn, rp](uvcpp_work*) {
          std::string json;
          int status = fn(&json);
          if (status <= 0) status = 500;
          rp->status(status).json_str(json);
          rp->end();
        },
        [n, w](uvcpp_work*, int) {
          n();
          delete w;
        });
  }

  /// 导入结果 -> JSON。`ok` 之外还带 rows / skipped / elapsed_ms / errors。
  static std::string import_report_json(const ImportReport& rep) {
    std::ostringstream o;
    o << "{\"ok\":" << (rep.ok ? "true" : "false")
      << ",\"rows\":" << rep.rows
      << ",\"skipped\":" << rep.skipped
      << ",\"elapsed_ms\":" << rep.elapsed_ms
      << ",\"errors\":[";
    for (size_t i = 0; i < rep.errors.size(); ++i) {
      if (i) o << ',';
      o << "{\"line\":" << rep.errors[i].line
        << ",\"reason\":\"" << json_escape(sanitize_error(rep.errors[i].reason))
        << "\"}";
    }
    o << "]";
    if (!rep.error.empty())
      o << ",\"error\":\"" << json_escape(sanitize_error(rep.error)) << '"';
    if (rep.statements > 0 || rep.executed > 0 || rep.failed > 0) {
      o << ",\"executed\":" << rep.executed
        << ",\"failed\":" << rep.failed;
      if (!rep.first_error.empty())
        o << ",\"first_error\":\""
          << json_escape(sanitize_error(rep.first_error)) << '"';
    }
    o << "}";
    return o.str();
  }

  /// 从 JSON 里读一个非负整数参数（接受整数或数字字符串）
  static size_t json_size(const nlohmann::json& doc, const char* key,
                          size_t fallback) {
    auto it = doc.find(key);
    if (it == doc.end()) return fallback;
    long long v = -1;
    if (it->is_number_unsigned()) v = static_cast<long long>(it->get<unsigned long long>());
    else if (it->is_number_integer()) v = it->get<long long>();
    else if (it->is_string()) {
      try { v = std::stoll(it->get<std::string>()); } catch (...) { return fallback; }
    } else {
      return fallback;
    }
    return v < 0 ? fallback : static_cast<size_t>(v);
  }

  /// 导入类路由的公共参数解析与错误响应。
  struct ImportRequest {
    std::string connection_id;
    std::string schema;
    std::string table;
    std::string text;       ///< csv 或 sql
    std::string error;      ///< 非空 = 直接回 400
    ImportOptions opt;
  };

  ImportRequest parse_import_request(const std::string& raw,
                                     const char* text_key) {
    ImportRequest q;
    nlohmann::json doc;
    try {
      doc = nlohmann::json::parse(raw);
    } catch (const std::exception& e) {
      q.error = std::string("请求体不是合法 JSON: ") + e.what();
      return q;
    }
    if (!doc.is_object()) {
      q.error = "请求体必须是 JSON 对象";
      return q;
    }
    auto str_of = [&doc](const char* key) -> std::string {
      auto it = doc.find(key);
      return (it != doc.end() && it->is_string()) ? it->get<std::string>()
                                                  : std::string();
    };
    q.connection_id = str_of("connection_id");
    q.schema = str_of("schema");
    q.table = str_of("table");
    q.text = str_of(text_key);
    auto bool_of = [&doc](const char* key, bool fallback) {
      auto it = doc.find(key);
      return (it != doc.end() && it->is_boolean()) ? it->get<bool>() : fallback;
    };
    q.opt.has_header = bool_of("has_header", true);
    q.opt.stop_on_error = bool_of("stop_on_error", true);
    q.opt.dry_run = bool_of("dry_run", false);
    q.opt.null_as_empty = bool_of("null_as_empty", false);
    q.opt.commit_batch = json_size(doc, "commit_batch", 500);
    q.opt.max_rows = json_size(doc, "max_rows", 100000);
    return q;
  }

  /// 取 query 参数，缺失返回空串
  static std::string qparam(uvcpp_web_request& req, const char* name) {
    const std::string* v = req.query(name);
    return v ? *v : std::string();
  }

  /// 保存的连接 —— 永不输出口令，只给 has_password
  static std::string saved_connection_json(const SavedConnection& s) {
    const ConnectionSpec& c = s.spec;
    std::ostringstream o;
    o << "{\"name\":\"" << json_escape(c.name) << "\""
      << ",\"group\":\"" << json_escape(c.group) << "\""
      << ",\"color\":\"" << json_escape(c.color) << "\""
      << ",\"kind\":\"" << to_string(c.kind) << "\""
      << ",\"host\":\"" << json_escape(c.host) << "\""
      << ",\"port\":" << c.port
      << ",\"user\":\"" << json_escape(c.user) << "\""
      << ",\"database\":\"" << json_escape(c.database) << "\""
      << ",\"has_password\":" << (s.has_password ? "true" : "false")
      << "}";
    return o.str();
  }

  /// 从 /api/connections* 请求体解析连接描述（与 /api/connect 同构，多
  /// name/group/color/save_password）。
  ///
  /// 这里用 nlohmann/json 而不是 server.cpp 里那个极简 json_get：name /
  /// group / color 是用户输入，可能含中文，极简解析器不处理 \uXXXX。
  /// 返回 false 表示请求体不是合法 JSON 对象。
  static bool connection_spec_from_body(const std::string& body,
                                        ConnectionSpec* out,
                                        std::string* err) {
    using json = nlohmann::json;
    json doc;
    try {
      doc = json::parse(body);
    } catch (const std::exception& e) {
      if (err) *err = std::string("请求体不是合法 JSON: ") + e.what();
      return false;
    }
    if (!doc.is_object()) {
      if (err) *err = "请求体必须是 JSON 对象";
      return false;
    }
    auto str = [&doc](const char* key) -> std::string {
      auto it = doc.find(key);
      return (it != doc.end() && it->is_string())
                 ? it->get<std::string>() : std::string();
    };
    auto boolean = [&doc](const char* key, bool fallback) -> bool {
      auto it = doc.find(key);
      return (it != doc.end() && it->is_boolean())
                 ? it->get<bool>() : fallback;
    };

    ConnectionSpec spec;
    const std::string kind_s = str("kind");
    spec.kind = db_kind_from_string(kind_s.empty() ? "mysql" : kind_s);
    spec.name = str("name");
    spec.group = str("group");
    spec.color = str("color");
    spec.host = str("host");
    if (spec.host.empty()) spec.host = "127.0.0.1";
    spec.user = str("user");
    spec.password = str("password");
    spec.database = str("database");
    spec.ssl_mode = str("ssl_mode");
    spec.ssl_ca = str("ssl_ca");
    spec.ssl_cert = str("ssl_cert");
    spec.ssl_key = str("ssl_key");
    spec.save_password = boolean("save_password", false);

    spec.port = spec.default_port();
    auto pit = doc.find("port");
    if (pit != doc.end()) {
      if (pit->is_number_integer()) {
        const long long n = pit->get<long long>();
        if (n > 0 && n <= 65535) spec.port = static_cast<uint16_t>(n);
      } else if (pit->is_string()) {
        try {
          const unsigned long n = std::stoul(pit->get<std::string>());
          if (n > 0 && n <= 65535) spec.port = static_cast<uint16_t>(n);
        } catch (...) {}
      }
    }
    *out = std::move(spec);
    return true;
  }

  /// 连接配置：增删查改 + 按名字打开
  void register_connection_routes() {
    // 列表：永不返回明文口令
    app_.get("/api/connections", [this](uvcpp_web_request&,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next) {
      auto items = connections_.list();
      std::ostringstream o;
      o << "{\"ok\":true,\"count\":" << items.size() << ",\"connections\":[";
      for (size_t i = 0; i < items.size(); ++i) {
        if (i) o << ',';
        o << saved_connection_json(items[i]);
      }
      o << "]}";
      resp.json_str(o.str());
      resp.end();
    });

    // 新建 / 覆盖同名
    app_.post("/api/connections", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      ConnectionSpec spec;
      std::string perr;
      if (!connection_spec_from_body(body, &spec, &perr)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(perr) + "\"}");
        resp.end();
        return;
      }
      if (spec.name.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"name 不能为空\"}");
        resp.end();
        return;
      }
      std::string err;
      if (!connections_.upsert(spec, &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      resp.json_str("{\"ok\":true,\"name\":\"" + json_escape(spec.name) +
                    "\",\"has_password\":" +
                    (connections_.has_password(spec.name) ? "true" : "false") +
                    "}");
      resp.end();
    });

    // 更新已有连接（不存在则失败，不会隐式新建）
    app_.post("/api/connections/update", [this](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      ConnectionSpec spec;
      std::string perr;
      if (!connection_spec_from_body(body, &spec, &perr)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(perr) + "\"}");
        resp.end();
        return;
      }
      if (spec.name.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"name 不能为空\"}");
        resp.end();
        return;
      }
      std::string err;
      if (!connections_.update(spec, &err)) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      resp.json_str("{\"ok\":true,\"name\":\"" + json_escape(spec.name) +
                    "\",\"has_password\":" +
                    (connections_.has_password(spec.name) ? "true" : "false") +
                    "}");
      resp.end();
    });

    // 删除；先断开由它建立的会话，再删配置
    app_.post("/api/connections/delete", [this](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string name;
      try {
        const auto doc = nlohmann::json::parse(body);
        if (doc.is_object()) {
          auto it = doc.find("name");
          if (it != doc.end() && it->is_string())
            name = it->get<std::string>();
        }
      } catch (const std::exception&) {
        // 非法 JSON 归入下面的 name 为空错误
      }
      if (name.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"name 不能为空\"}");
        resp.end();
        return;
      }
      const size_t disconnected = sessions_.drop_by_name(name);
      if (!connections_.remove(name)) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"连接不存在\",\"disconnected\":" +
            std::to_string(disconnected) + "}");
        resp.end();
        return;
      }
      resp.json_str("{\"ok\":true,\"name\":\"" + json_escape(name) +
                    "\",\"disconnected\":" +
                    std::to_string(disconnected) + "}");
      resp.end();
    });

    // 按名字直接打开：口令优先取存储里的；存储没有时用请求里带的
    app_.post("/api/connections/open", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string name;
      std::string req_password;
      try {
        const auto doc = nlohmann::json::parse(body);
        if (doc.is_object()) {
          auto it = doc.find("name");
          if (it != doc.end() && it->is_string())
            name = it->get<std::string>();
          auto pit = doc.find("password");
          if (pit != doc.end() && pit->is_string())
            req_password = pit->get<std::string>();
        }
      } catch (const std::exception&) {
        // 非法 JSON 归入下面的 name 为空错误
      }
      if (name.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"name 不能为空\"}");
        resp.end();
        return;
      }
      ConnectionSpec spec;
      if (!connections_.get(name, &spec)) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"连接不存在\"}");
        resp.end();
        return;
      }
      if (spec.password.empty()) spec.password = req_password;
      spec.name = name;

      auto* rp = &resp;
      auto* reg = &sessions_;
      uvcpp_web_next n = next;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [reg, spec, name, rp](uvcpp_work*) {
            try {
              std::string id = reg->create(spec, name);
              rp->json_str("{\"ok\":true,\"connection_id\":\"" + id +
                           "\",\"name\":\"" + json_escape(name) + "\"}");
            } catch (const std::exception& e) {
              rp->status(400).json_str(
                  "{\"ok\":false,\"error\":\"" + json_escape(e.what()) +
                  "\"}");
            }
            rp->end();
          },
          [n, w](uvcpp_work*, int) {
            n();
            delete w;
          });
    });
  }

  /// 定时备份任务 —— 列表里不含口令
  static std::string schedule_task_json(const ScheduleTask& t) {
    std::ostringstream o;
    o << "{\"id\":\"" << json_escape(t.id) << "\""
      << ",\"name\":\"" << json_escape(t.name) << "\""
      << ",\"kind\":\"" << json_escape(t.kind) << "\""
      << ",\"connection\":{\"kind\":\"" << to_string(t.connection.kind) << "\""
      << ",\"host\":\"" << json_escape(t.connection.host) << "\""
      << ",\"port\":" << t.connection.port
      << ",\"user\":\"" << json_escape(t.connection.user) << "\""
      << ",\"database\":\"" << json_escape(t.connection.database) << "\"}"
      << ",\"has_password\":" << (t.has_password() ? "true" : "false")
      << ",\"schema\":\"" << json_escape(t.schema) << "\""
      << ",\"out_dir\":\"" << json_escape(t.out_dir) << "\""
      << ",\"interval_sec\":" << t.interval_sec
      << ",\"enabled\":" << (t.enabled ? "true" : "false")
      << ",\"format\":\"" << json_escape(t.format) << "\""
      << ",\"last_run\":\"" << json_escape(t.last_run) << "\""
      << ",\"last_status\":\"" << json_escape(t.last_status) << "\""
      << ",\"last_error\":\"" << json_escape(t.last_error) << "\"}";
    return o.str();
  }

  /// 定时备份路由
  void register_schedule_routes() {
    app_.get("/api/schedule/list", [this](uvcpp_web_request&,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next) {
      auto tasks = schedule_.list();
      std::ostringstream o;
      o << "{\"ok\":true,\"count\":" << tasks.size() << ",\"tasks\":[";
      for (size_t i = 0; i < tasks.size(); ++i) {
        if (i) o << ',';
        o << schedule_task_json(tasks[i]);
      }
      o << "]}";
      resp.json_str(o.str());
      resp.end();
    });

    app_.post("/api/schedule/add", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());

      ScheduleTask t;
      t.name = json_get(body, "name");
      t.kind = json_get(body, "kind");
      t.schema = json_get(body, "schema");
      t.out_dir = json_get(body, "out_dir");
      t.format = json_get(body, "format");
      t.interval_sec = (int)json_get_num(body, "interval_sec", 60);
      t.enabled = json_get_bool(body, "enabled", true);

      const std::string conn = json_get_object(body, "connection");
      const std::string ck = json_get(conn, "kind");
      t.connection.kind = db_kind_from_string(ck.empty() ? "mysql" : ck);
      t.connection.host = json_get(conn, "host");
      t.connection.user = json_get(conn, "user");
      t.connection.password = json_get(conn, "password");
      t.connection.database = json_get(conn, "database");
      t.connection.port = (uint16_t)json_get_num(
          conn, "port", t.connection.default_port());
      const std::string ps = json_get(conn, "port");
      if (!ps.empty()) {
        try { t.connection.port = (uint16_t)std::stoul(ps); } catch (...) {}
      }
      if (t.connection.host.empty()) t.connection.host = "127.0.0.1";
      if (t.schema.empty()) t.schema = t.connection.database;

      std::string err;
      if (t.kind != "schema" && t.kind != "dump_sql" && t.kind != "native")
        err = "kind 必须是 schema / dump_sql / native";
      else if (t.interval_sec < 60)
        err = "interval_sec 不能小于 60";
      else if (t.schema.empty())
        err = "缺少 schema（或 connection.database）";
      if (err.empty() && t.out_dir.empty())
        t.out_dir = cfg_.data_dir + "/backup-" + t.schema;
      if (err.empty() && t.name.empty())
        t.name = t.kind + "-" + t.schema;

      if (!err.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }

      const std::string id = schedule_.add(t, &err);
      std::ostringstream o;
      o << "{\"ok\":true,\"id\":\"" << json_escape(id) << "\"}";
      resp.json_str(o.str());
      resp.end();
    });

    app_.post("/api/schedule/remove", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      const std::string id = json_get(body, "id");
      std::string err;
      if (id.empty()) err = "缺少 id";
      else if (!schedule_.remove(id, &err)) { /* err 已填 */ }
      if (!err.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      resp.json_str("{\"ok\":true,\"removed\":\"" + json_escape(id) + "\"}");
      resp.end();
    });

    app_.post("/api/schedule/run_now", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      const std::string id = json_get(body, "id");
      std::string err;
      if (id.empty()) err = "缺少 id";
      else if (!schedule_.run_now(id, &err)) { /* err 已填 */ }
      if (!err.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      resp.json_str("{\"ok\":true,\"id\":\"" + json_escape(id) +
                    "\",\"started\":true}");
      resp.end();
    });

    app_.post("/api/schedule/enable", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      const std::string id = json_get(body, "id");
      const bool enabled = json_get_bool(body, "enabled", true);
      std::string err;
      if (id.empty()) err = "缺少 id";
      else if (!schedule_.set_enabled(id, enabled, &err)) { /* err 已填 */ }
      if (!err.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      resp.json_str(std::string("{\"ok\":true,\"id\":\"") +
                    json_escape(id) + "\",\"enabled\":" +
                    (enabled ? "true" : "false") + "}");
      resp.end();
    });
  }

  /// 备份路由
  void register_backup_routes() {
    // 备份整个 schema
    app_.post("/api/backup/schema", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string out_dir = json_get(body, "output_dir");
      if (out_dir.empty()) out_dir = cfg_.data_dir + "/backup-" + schema;
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, out_dir](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        BackupService bs(*sess, *meta);
        BackupOptions opt;
        BackupReport rep;
        std::string err;
        bool ok = bs.backup_schema(schema, out_dir, opt, &rep, &err);
        std::ostringstream o;
        o << "{\"ok\":" << (ok ? "true" : "false")
          << ",\"output_dir\":\"" << json_escape(rep.output_dir) << "\""
          << ",\"tables\":" << rep.tables
          << ",\"rows\":" << rep.total_rows
          << ",\"bytes\":" << rep.bytes_written;
        if (!err.empty()) o << ",\"error\":\"" << json_escape(err) << "\"";
        o << ",\"warnings\":[";
        for (size_t i = 0; i < rep.errors.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(rep.errors[i]) << '"';
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // 从自有格式备份目录还原（schema/<table>.sql + data/<table>.tsv.gz）
    app_.post("/api/backup/restore", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string dir = json_get(body, "dir");
      std::string target_schema = json_get(body, "target_schema");
      bool overwrite = json_get_bool(body, "overwrite", false);
      bool dry_run = json_get_bool(body, "dry_run", false);
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      if (dir.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 dir\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async_status(resp, next,
                       [sess, kind, dir, target_schema, overwrite, dry_run](
                           std::string* out) -> int {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return 500; }
        BackupService bs(*sess, *meta);
        RestoreOptions opt;
        opt.overwrite = overwrite;
        opt.dry_run = dry_run;
        RestoreReport rep;
        std::string err;
        const bool ok = bs.restore(dir, target_schema, opt, &rep, &err);

        std::ostringstream o;
        o << "{\"ok\":" << (ok ? "true" : "false")
          << ",\"statements\":" << rep.statements
          << ",\"elapsed_ms\":" << rep.elapsed_ms
          << ",\"rows\":" << rep.rows
          << ",\"dry_run\":" << (dry_run ? "true" : "false")
          << ",\"target_schema\":\"" << json_escape(rep.target_schema) << "\"";
        if (!err.empty()) o << ",\"error\":\"" << json_escape(err) << "\"";
        o << ",\"conflicts\":[";
        for (size_t i = 0; i < rep.conflicts.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(rep.conflicts[i]) << '"';
        }
        o << "],\"objects\":[";
        for (size_t i = 0; i < rep.objects.size(); ++i) {
          const auto& ob = rep.objects[i];
          if (i) o << ',';
          o << "{\"object\":\"" << json_escape(ob.object) << '"'
            << ",\"kind\":\"" << json_escape(ob.kind) << '"'
            << ",\"status\":\"" << json_escape(ob.status) << '"'
            << ",\"rows\":" << ob.rows;
          if (!ob.error.empty())
            o << ",\"error\":\"" << json_escape(ob.error) << '"';
          o << '}';
        }
        o << "]}";
        *out = o.str();
        if (!rep.conflicts.empty()) return 409;
        return ok ? 200 : 500;
      });
    });

    // 导出 SQL
    app_.post("/api/backup/dump_sql", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string out_file = json_get(body, "output_file");
      if (out_file.empty()) out_file = cfg_.data_dir + "/" + schema + ".sql";
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, out_file](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        BackupService bs(*sess, *meta);
        BackupOptions opt; BackupReport rep; std::string err;
        bool ok = bs.dump_sql(schema, out_file, opt, &rep, &err);
        std::ostringstream o;
        o << "{\"ok\":" << (ok ? "true" : "false")
          << ",\"output_file\":\"" << json_escape(out_file) << "\""
          << ",\"tables\":" << rep.tables << ",\"rows\":" << rep.total_rows;
        if (!err.empty()) o << ",\"error\":\"" << json_escape(err) << "\"";
        o << "}";
        *out = o.str();
        return true;
      });
    });

    // 读取 nb3 元数据
    app_.post("/api/backup/nb3/read", [](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string path = json_get(body, "path");
      Nb3Reader rd; Nb3Backup bk; std::string err;
      if (!rd.read_metadata(path, &bk, &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      std::ostringstream o;
      o << "{\"ok\":true"
        << ",\"meta_version\":\"" << json_escape(bk.meta_version) << "\""
        << ",\"database_type\":\"" << json_escape(bk.database_type) << "\""
        << ",\"schema\":\"" << json_escape(bk.schema) << "\""
        << ",\"encryption\":\"" << json_escape(bk.encryption) << "\""
        << ",\"start_time\":\"" << json_escape(bk.start_time) << "\""
        << ",\"objects\":[";
      for (size_t i = 0; i < bk.objects.size(); ++i) {
        const auto& ob = bk.objects[i];
        if (i) o << ',';
        o << "{\"name\":\"" << json_escape(ob.name) << "\""
          << ",\"type\":\"" << json_escape(ob.type) << "\""
          << ",\"rows\":\"" << json_escape(ob.rows) << "\""
          << ",\"fields\":" << ob.fields.size()
          << ",\"data_files\":" << ob.data_files.size()
          << ",\"ddl\":\"" << json_escape(ob.ddl) << "\"}";
      }
      o << "]}";
      resp.json_str(o.str());
      resp.end();
    });

    // 读取 nb3 某个对象的数据
    app_.post("/api/backup/nb3/data", [](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string path = json_get(body, "path");
      std::string name = json_get(body, "name");
      Nb3Reader rd; Nb3Backup bk; std::string err;
      if (!rd.read_metadata(path, &bk, &err)) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end(); return;
      }
      const Nb3Object* target = nullptr;
      for (const auto& ob : bk.objects) if (ob.name == name) target = &ob;
      if (!target) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"object not found\"}");
        resp.end(); return;
      }
      std::vector<std::string> rows;
      if (!rd.read_object_data(path, *target, &rows, &err)) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end(); return;
      }
      std::ostringstream o;
      o << "{\"ok\":true,\"name\":\"" << json_escape(name) << "\""
        << ",\"fields\":[";
      for (size_t i = 0; i < target->fields.size(); ++i) {
        if (i) o << ',';
        o << '"' << json_escape(target->fields[i]) << '"';
      }
      o << "],\"rows\":[";
      for (size_t i = 0; i < rows.size(); ++i) {
        if (i) o << ',';
        o << '"' << json_escape(rows[i]) << '"';
      }
      o << "]}";
      resp.json_str(o.str());
      resp.end();
    });

    // 生成 nb3（参考实现 兼容）
    app_.post("/api/backup/nb3/write", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string out_path = json_get(body, "output_path");
      if (out_path.empty()) out_path = cfg_.data_dir + "/" + schema + ".nb3";
      bool no_routines = !json_get_bool(body, "include_routines", true);
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, out_path, no_routines](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        Nb3Writer w(*sess, *meta);
        Nb3WriteOptions opt;
        opt.include_routines = !no_routines;
        Nb3WriteReport rep;
        std::string err;
        bool ok = w.write_schema(schema, out_path, opt, &rep, &err);
        std::ostringstream o;
        o << "{\"ok\":" << (ok ? "true" : "false")
          << ",\"output_path\":\"" << json_escape(rep.output_path) << "\""
          << ",\"objects\":" << rep.objects
          << ",\"rows\":" << rep.rows
          << ",\"bytes\":" << rep.bytes;
        if (!err.empty()) o << ",\"error\":\"" << json_escape(err) << "\"";
        o << ",\"warnings\":[";
        for (size_t i = 0; i < rep.warnings.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(rep.warnings[i]) << '"';
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // 校验 nb3
    app_.post("/api/backup/nb3/verify", [](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string path = json_get(body, "path");
      Nb3Reader rd;
      std::vector<std::string> fails;
      std::string err;
      bool ok = rd.verify_checksums(path, &fails, &err);
      std::ostringstream o;
      o << "{\"ok\":" << (ok ? "true" : "false")
        << ",\"failures\":["; 
      for (size_t i = 0; i < fails.size(); ++i) {
        if (i) o << ',';
        o << '"' << json_escape(fails[i]) << '"';
      }
      o << "]";
      if (!err.empty()) o << ",\"error\":\"" << json_escape(err) << "\"";
      o << "}";
      resp.json_str(o.str());
      resp.end();
    });
  }

  /// 会话级事务：BEGIN / COMMIT / ROLLBACK / autocommit / status。
  ///
  /// 语义（所有 SQL 后端一致）：
  ///   - 重复 `begin`、无事务时 `commit` / `rollback` → `ok:false` + `code:"misuse"`；
  ///   - Mongo / Redis → `ok:false` + `code:"unsupported"`，不假装成功；
  ///   - 事务进行中，同一连接上的其它请求排队在驱动自身的串行锁上，
  ///     与既有的并发模型一致。
  void register_tx_routes() {
    auto fail = [](uvcpp_web_response& resp, int status,
                   const std::string& code, const std::string& msg) {
      resp.status(status).json_str(
          "{\"ok\":false,\"code\":\"" + code +
          "\",\"error\":\"" + json_escape(sanitize_error(msg)) + "\"}");
      resp.end();
    };

    auto tx_status_json = [](TxStatus st, const std::string& err) {
      if (st == TxStatus::Ok) return std::string("{\"ok\":true}");
      const char* code = st == TxStatus::Unsupported ? "unsupported"
                        : st == TxStatus::Misuse      ? "misuse"
                                                      : "failed";
      std::string o = "{\"ok\":false,\"code\":\"";
      o += code;
      o += "\",\"error\":\"";
      o += json_escape(sanitize_error(err));
      o += "\"}";
      return o;
    };

    auto tx_session = [this](uvcpp_web_response& resp,
                             const std::string& id) -> DbSession* {
      auto* sess = sessions_.get(id);
      if (!sess)
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"unknown connection\"}");
      return sess;
    };

    // POST /api/tx/{begin,commit,rollback}
    auto register_action = [this, fail, tx_status_json, tx_session](
                               const char* path, TxStatus (DbSession::*op)(
                                                     std::string*)) {
      app_.post(path, [this, fail, tx_status_json, tx_session, op](
                          uvcpp_web_request& req, uvcpp_web_response& resp,
                          uvcpp_web_next next) {
        std::string body(req.body_data(), req.body_size());
        std::string id = json_get(body, "connection_id");
        if (id.empty()) { fail(resp, 400, "bad_request", "缺少 connection_id"); return; }
        auto* sess = tx_session(resp, id);
        if (!sess) { resp.end(); return; }
        run_async(resp, next, [sess, op, tx_status_json](std::string* out) {
          std::string err;
          TxStatus st = (sess->*op)(&err);
          *out = tx_status_json(st, err);
          return true;
        });
      });
    };
    register_action("/api/tx/begin", &DbSession::begin);
    register_action("/api/tx/commit", &DbSession::commit);
    register_action("/api/tx/rollback", &DbSession::rollback);

    // POST /api/tx/autocommit {connection_id, enabled}
    app_.post("/api/tx/autocommit",
              [this, fail, tx_status_json, tx_session](
                  uvcpp_web_request& req, uvcpp_web_response& resp,
                  uvcpp_web_next next) {
                std::string body(req.body_data(), req.body_size());
                std::string id = json_get(body, "connection_id");
                if (id.empty()) {
                  fail(resp, 400, "bad_request", "缺少 connection_id");
                  return;
                }
                if (body.find("\"enabled\"") == std::string::npos) {
                  fail(resp, 400, "bad_request", "缺少 enabled");
                  return;
                }
                const bool enabled = json_get_bool(body, "enabled", true);
                auto* sess = tx_session(resp, id);
                if (!sess) { resp.end(); return; }
                run_async(resp, next, [sess, enabled, tx_status_json](
                                          std::string* out) {
                  std::string err;
                  TxStatus st = sess->set_autocommit(enabled, &err);
                  *out = tx_status_json(st, err);
                  return true;
                });
              });

    // GET /api/tx/status?connection_id=c1
    app_.get("/api/tx/status",
             [this, fail, tx_session](uvcpp_web_request& req,
                                      uvcpp_web_response& resp,
                                      uvcpp_web_next next) {
               std::string id = qparam(req, "connection_id");
               if (id.empty()) {
                 fail(resp, 400, "bad_request", "缺少 connection_id");
                 return;
               }
               auto* sess = tx_session(resp, id);
               if (!sess) { resp.end(); return; }
               run_async(resp, next, [sess](std::string* out) {
                 DbSession::TxState st = sess->tx_state();
                 if (!st.supported) {
                   *out = "{\"ok\":false,\"code\":\"unsupported\","
                          "\"error\":\"该后端不支持会话级事务\"}";
                   return true;
                 }
                 std::ostringstream o;
                 o << "{\"ok\":true"
                   << ",\"in_transaction\":" << (st.in_transaction ? "true" : "false")
                   << ",\"autocommit\":" << (st.autocommit ? "true" : "false")
                   << ",\"since_ms\":" << st.since_ms
                   << "}";
                 *out = o.str();
                 return true;
               });
             });
  }

  /// 导入路由（CSV / SQL）
  ///
  /// 两条路由都用**流式收体**（`post_stream`）。原因：`AppConfig::max_body`
  /// 默认为 256 MiB，普通路由一旦超过框架上限，HTTP 层会直接回 413 纯文本且
  /// 不路由；流式收体让本层自己累计字节数，超限时回一个可读的
  /// `{ok:false, error:"…分片…"}`。
  ///
  /// 流式路由的 `on_end` 返回后，框架会立刻续跑链并收尾。解析与写库要放到
  /// 工作线程，所以这里先切到 chunked 响应（`begin_chunked`）—— 链收尾时只把
  /// 响应头发出去并 hold 住上下文，真正的 JSON 正文由工作线程完成后在 loop
  /// 线程上 `write_chunk` + `end` 发出。事件循环因此不会被数据库调用阻塞。
  void register_import_routes() {
    auto fail = [](uvcpp_web_response& resp, int status,
                   const std::string& msg) {
      resp.status(status).json_str(
          "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
      resp.end();
    };

    // 校验参数；合法时把实际工作投到线程池，结果以 chunked JSON 回写。
    auto dispatch = [this, fail](uvcpp_web_response& resp,
                                 const std::string& raw, bool is_csv) {
      ImportRequest q = parse_import_request(raw, is_csv ? "csv" : "sql");
      if (!q.error.empty()) { fail(resp, 400, q.error); return; }
      if (q.connection_id.empty()) { fail(resp, 400, "缺少 connection_id"); return; }
      if (q.text.empty()) {
        fail(resp, 400, is_csv ? "缺少 csv" : "缺少 sql");
        return;
      }
      if (is_csv && (q.schema.empty() || q.table.empty())) {
        fail(resp, 400, "缺少 schema 或 table");
        return;
      }
      auto* sess = sessions_.get(q.connection_id);
      if (!sess) { fail(resp, 400, "unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(q.connection_id);

      // 链收尾前把响应切成流式：头先发、正文等 worker。
      resp.begin_chunked("application/json; charset=utf-8");
      auto* rp = &resp;
      auto result = std::make_shared<std::string>();
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [sess, kind, q, is_csv, result](uvcpp_work*) {
            auto meta = make_metadata_provider(kind, *sess);
            ImportReport rep;
            if (!meta) {
              rep.error = "该后端暂不支持导入（需要表结构与参数化插入）";
            } else {
              ImportService svc(*sess, *meta);
              rep = is_csv ? svc.import_csv(q.schema, q.table, q.text, q.opt)
                           : svc.import_sql(q.text, q.opt);
            }
            *result = import_report_json(rep);
          },
          [rp, result, w](uvcpp_work*, int) {
            // loop 线程：写正文并结束这条 chunked 流。
            rp->write_chunk(*result);
            rp->end();
            delete w;
          });
    };

    auto on_oversize = [this, fail](uvcpp_web_response& resp, bool is_csv) {
      fail(resp, 413,
           std::string("请求体超过 max_body（") +
               std::to_string(cfg_.max_body) +
               " 字节），请分片导入：把 " + (is_csv ? "CSV 按行" : "脚本按语句") +
               "拆成多个请求，每次不超过 max_rows " + (is_csv ? "行" : "条语句"));
    };

    auto register_one = [this, dispatch, on_oversize](const char* path,
                                                      bool is_csv) {
      app_.post_stream(
          path,
          [this, dispatch, on_oversize, is_csv](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next) {
            // text/plain：body 直接是脚本文本，连接/库表等参数放查询串。
            // `text/plain` 请求的 body 不可能同时是 JSON 与脚本文本，所以按
            // Content-Type 二选一；其余 Content-Type 一律按 JSON 解析。
            const bool plain = req.content_type().rfind("text/plain", 0) == 0;
            uvcpp_web_stream* s = req.stream();
            if (!s) {  // 理论上不会走到；兜底按普通请求体处理
              dispatch(resp,
                       std::string(req.body_data(), req.body_size()), is_csv);
              return;
            }
            const size_t limit = cfg_.max_body;
            auto received = std::make_shared<std::string>();
            auto over = std::make_shared<bool>(false);
            // 超限后**继续收但不再累积**（丢弃），让 on_end 有机会回一个
            // 可读的 JSON。返回 false 会让框架自己 `abort(413)` 并回纯文本，
            // 那与这里约定的 `{ok:false,error}` 形状不一致。
            s->on_data([received, over, limit](const char* d, size_t n) -> bool {
              if (*over) return true;
              if (limit > 0 && received->size() + n > limit) {
                *over = true;
                received->clear();
                received->shrink_to_fit();
                return true;
              }
              received->append(d, n);
              return true;
            });
            auto plain_params = [&req, is_csv]() -> std::string {
              auto qs = [&req](const char* name) {
                const std::string* v = req.query(name);
                return v ? *v : std::string();
              };
              nlohmann::json doc = nlohmann::json::object();
              doc["connection_id"] = qs("connection_id");
              if (is_csv) {
                doc["schema"] = qs("schema");
                doc["table"] = qs("table");
              }
              auto b = [&](const char* n) -> nlohmann::json {
                const std::string* v = req.query(n);
                return (v && (*v == "1" || *v == "true"));
              };
              for (const char* n : {"has_header", "null_as_empty", "dry_run",
                                    "stop_on_error"}) {
                if (req.query(n)) doc[n] = b(n);
              }
              for (const char* n : {"commit_batch", "max_rows"}) {
                if (const std::string* v = req.query(n)) {
                  try { doc[n] = std::stoll(*v); } catch (...) {}
                }
              }
              return doc.dump();
            };
            s->on_end([dispatch, on_oversize, received, over, &resp, is_csv,
                       plain, plain_params]() {
              if (*over) {
                on_oversize(resp, is_csv);
                return;
              }
              if (plain) {
                nlohmann::json doc = nlohmann::json::parse(plain_params());
                doc[is_csv ? "csv" : "sql"] = *received;
                dispatch(resp, doc.dump(), is_csv);
                return;
              }
              dispatch(resp, *received, is_csv);
            });
          });
    };

    register_one("/api/import/csv", true);
    register_one("/api/import/sql", false);
  }

  /// 数据编辑路由
  void register_edit_routes() {
    // 查主键/定位键
    app_.get("/api/edit/locator", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        RowEditor ed(*sess, *meta);
        std::vector<std::string> keys;
        std::string err;
        if (!ed.resolve_locator(schema, table, &keys, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"keys\":[";
        for (size_t i = 0; i < keys.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(keys[i]) << '"';
        }
        o << "],\"editable\":" << (keys.empty() ? "false" : "true") << "}";
        *out = o.str();
        return true;
      });
    });

    // 更新单元格
    app_.post("/api/edit/update_cell", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string table = json_get(body, "table");
      std::string column = json_get(body, "column");
      std::string value = json_get(body, "value");
      bool is_null = json_get_bool(body, "is_null");
      bool force = json_get_bool(body, "force");
      auto key_cols = json_get_array(body, "key_columns");
      auto key_vals = json_get_array(body, "key_values");

      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table, column, value,
                             is_null, force, key_cols, key_vals](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        RowEditor ed(*sess, *meta);
        RowLocator loc;
        loc.key_columns = key_cols;
        loc.key_values = key_vals;
        EditResult r = ed.update_cell(schema, table, loc, column, value, is_null, force);
        std::ostringstream o;
        o << "{\"ok\":" << (r.ok ? "true" : "false")
          << ",\"affected\":" << r.affected
          << ",\"sql\":\"" << json_escape(r.sql) << "\"";
        if (!r.ok) o << ",\"error\":\"" << json_escape(r.error) << "\"";
        o << "}";
        *out = o.str();
        return true;
      });
    });

    // 删除行
    app_.post("/api/edit/delete_row", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string table = json_get(body, "table");
      bool force = json_get_bool(body, "force");
      auto key_cols = json_get_array(body, "key_columns");
      auto key_vals = json_get_array(body, "key_values");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table, force, key_cols, key_vals](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        RowEditor ed(*sess, *meta);
        RowLocator loc; loc.key_columns = key_cols; loc.key_values = key_vals;
        EditResult r = ed.delete_row(schema, table, loc, force);
        std::ostringstream o;
        o << "{\"ok\":" << (r.ok ? "true" : "false")
          << ",\"affected\":" << r.affected
          << ",\"sql\":\"" << json_escape(r.sql) << "\"";
        if (!r.ok) o << ",\"error\":\"" << json_escape(r.error) << "\"";
        o << "}";
        *out = o.str();
        return true;
      });
    });
    // 插入行
    app_.post("/api/edit/insert_row", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string table = json_get(body, "table");
      bool preview = json_get_bool(body, "preview");
      auto values = json_get_values(body, "values");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table, preview, values](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        RowEditor ed(*sess, *meta);
        std::vector<std::string> columns, vals;
        std::vector<bool> nulls;
        for (const auto& v : values) {
          columns.push_back(v.name);
          vals.push_back(v.value);
          nulls.push_back(v.is_null);
        }
        std::ostringstream o;
        auto emit_error = [&](const std::string& err) {
          o << "{\"ok\":false,\"error\":\"" << json_escape(sanitize_error(err)) << "\"}";
        };
        if (columns.empty()) {
          emit_error("values 不能为空：至少给出一列（缺失列由数据库默认值填充）");
          *out = o.str();
          return true;
        }
        EditResult r = ed.insert_row(schema, table, columns, vals, nulls, preview);
        o << "{\"ok\":" << (r.ok ? "true" : "false");
        if (r.ok) {
          o << ",\"affected_rows\":" << r.affected;
          if (preview) {
            o << ",\"preview\":true"
              << ",\"sql\":\"" << json_escape(r.sql) << "\""
              << ",\"params\":[";
            for (size_t i = 0; i < r.params.size(); ++i) {
              if (i) o << ',';
              o << '"' << json_escape(r.params[i]) << '"';
            }
            o << "]";
          } else {
            if (r.has_insert_id)
              o << ",\"insert_id\":\"" << json_escape(r.insert_id) << "\"";
            else
              o << ",\"insert_id\":null";
            o << ",\"sql\":\"" << json_escape(r.sql) << "\"";
          }
        } else {
          o << ",\"error\":\"" << json_escape(sanitize_error(r.error)) << "\"";
        }
        o << "}";
        *out = o.str();
        return true;
      });
    });
  }

  /// 对象搜索：POST /api/search
  ///
  /// 跨 schema 按 LIKE 模式找表 / 列。schema 列表省略时取当前库的全部
  /// schema，但超过 kMaxAutoSchemas 个就拒绝，要求调用方显式给出
  /// （避免在大实例上无差别扫一遍）。
  void register_search_routes() {
    static constexpr size_t kMaxAutoSchemas = 20;
    app_.post("/api/search", [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(body);
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      if (!doc.is_object()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体必须是 JSON 对象\"}");
        resp.end();
        return;
      }

      // 取字符串字段；类型不对时按缺省处理（不抛异常）
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };

      const std::string id = str_of("connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);

      SearchOptions opts;
      opts.pattern = str_of("pattern");
      if (opts.pattern.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"pattern 不能为空（LIKE 语义，"
            "% 与 _ 需由调用方给出）\"}");
        resp.end();
        return;
      }
      const std::string scope = str_of("scope");
      if (scope.empty() || scope == "both") {
        opts.scope = SearchScope::Both;
      } else if (scope == "tables") {
        opts.scope = SearchScope::Tables;
      } else if (scope == "columns") {
        opts.scope = SearchScope::Columns;
      } else {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"scope 必须是 tables / columns / both\"}");
        resp.end();
        return;
      }
      {
        auto it = doc.find("case_sensitive");
        opts.case_sensitive = (it != doc.end() && it->is_boolean())
                                  ? it->get<bool>() : false;
      }

      // limit：缺省 200；接受整数或数字字符串；夹在 [1, max_rows]
      long long limit = 200;
      auto lit = doc.find("limit");
      if (lit != doc.end()) {
        if (lit->is_number_integer()) {
          limit = lit->get<long long>();
        } else if (lit->is_string()) {
          try { limit = std::stoll(lit->get<std::string>()); } catch (...) {}
        }
      }
      if (limit <= 0) limit = 200;
      const long long cap = static_cast<long long>(cfg_.max_rows);
      if (cap > 0 && limit > cap) limit = cap;
      opts.limit = static_cast<size_t>(limit);

      std::vector<std::string> schemas;
      auto sit = doc.find("schemas");
      if (sit != doc.end()) {
        if (!sit->is_array()) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"schemas 必须是字符串数组\"}");
          resp.end();
          return;
        }
        for (const auto& s : *sit) {
          if (!s.is_string()) {
            resp.status(400).json_str(
                "{\"ok\":false,\"error\":\"schemas 必须是字符串数组\"}");
            resp.end();
            return;
          }
          if (!s.get<std::string>().empty()) {
            schemas.push_back(s.get<std::string>());
          }
        }
      }

      run_async(resp, next,
                [sess, kind, opts, schemas](std::string* out) {
                  auto rd = make_metadata_provider(kind, *sess);
                  if (!rd) { *out = kNoMetaJson; return true; }

                  std::string err;
                  std::vector<std::string> target = schemas;
                  if (target.empty()) {
                    std::vector<SchemaInfo> all;
                    if (!rd->list_schemas(&all, &err)) {
                      *out = "{\"ok\":false,\"error\":\"" +
                             json_escape(err) + "\"}";
                      return false;
                    }
                    if (all.size() > kMaxAutoSchemas) {
                      *out = "{\"ok\":false,\"error\":\"当前实例有 " +
                             std::to_string(all.size()) +
                             " 个 schema，超过自动搜索上限 " +
                             std::to_string(kMaxAutoSchemas) +
                             "，请用 schemas 显式指定要搜索的范围\"}";
                      return true;
                    }
                    for (const auto& s : all) target.push_back(s.name);
                  }

                  std::vector<SearchHit> hits;
                  bool truncated = false;
                  if (!rd->search_objects(target, opts, &hits, &truncated,
                                          &err)) {
                    *out = "{\"ok\":false,\"error\":\"" +
                           json_escape(err) + "\"}";
                    return false;
                  }

                  std::ostringstream o;
                  o << "{\"ok\":true,\"truncated\":"
                    << (truncated ? "true" : "false")
                    << ",\"count\":" << hits.size()
                    << ",\"results\":[";
                  for (size_t i = 0; i < hits.size(); ++i) {
                    if (i) o << ',';
                    o << "{\"schema\":\"" << json_escape(hits[i].schema)
                      << "\",\"table\":\"" << json_escape(hits[i].table)
                      << '"';
                    if (!hits[i].column.empty()) {
                      o << ",\"column\":\"" << json_escape(hits[i].column)
                        << '"';
                    }
                    o << ",\"kind\":\"" << json_escape(hits[i].kind)
                      << "\",\"match\":\"" << json_escape(hits[i].match)
                      << "\"}";
                  }
                  o << "]}";
                  *out = o.str();
                  return true;
                });
    });
  }

  void register_metadata_routes() {
    // B1/B2: 库列表
    app_.get("/api/meta/schemas", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        (void)0;
        std::vector<SchemaInfo> v;
        std::string err;
        if (!rd->list_schemas(&v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"schemas\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"charset\":\"" << json_escape(v[i].charset) << "\""
            << ",\"collation\":\"" << json_escape(v[i].collation) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B3/B4: 表列表
    app_.get("/api/meta/tables", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        (void)0;
        std::vector<TableInfo> v;
        std::string err;
        if (!rd->list_tables(schema, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"tables\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"type\":\"" << json_escape(v[i].type) << "\""
            << ",\"engine\":\"" << json_escape(v[i].engine) << "\""
            << ",\"collation\":\"" << json_escape(v[i].collation) << "\""
            << ",\"rows\":\"" << v[i].rows_estimate << "\""
            << ",\"data_length\":\"" << v[i].data_length << "\""
            << ",\"index_length\":\"" << v[i].index_length << "\""
            << ",\"comment\":\"" << json_escape(v[i].comment) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B5: 列
    app_.get("/api/meta/columns", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        (void)0;
        std::vector<ColumnInfo> v;
        std::string err;
        if (!rd->list_columns(schema, table, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"columns\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"data_type\":\"" << json_escape(v[i].data_type) << "\""
            << ",\"column_type\":\"" << json_escape(v[i].column_type) << "\""
            << ",\"nullable\":\"" << json_escape(v[i].is_nullable) << "\""
            << ",\"key\":\"" << json_escape(v[i].column_key) << "\""
            << ",\"default\":\"" << json_escape(v[i].column_default) << "\""
            << ",\"extra\":\"" << json_escape(v[i].extra) << "\""
            << ",\"comment\":\"" << json_escape(v[i].comment) << "\""
            << ",\"ordinal\":" << v[i].ordinal << "}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B6: 索引
    app_.get("/api/meta/indexes", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        (void)0;
        std::vector<IndexInfo> v;
        std::string err;
        if (!rd->list_indexes(schema, table, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"indexes\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"unique\":" << (v[i].unique ? "true" : "false")
            << ",\"column\":\"" << json_escape(v[i].column) << "\""
            << ",\"seq\":" << v[i].seq
            << ",\"type\":\"" << json_escape(v[i].index_type) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B7: 外键
    app_.get("/api/meta/foreign_keys", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        (void)0;
        std::vector<ForeignKeyInfo> v;
        std::string err;
        if (!rd->list_foreign_keys(schema, table, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"foreign_keys\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"column\":\"" << json_escape(v[i].column) << "\""
            << ",\"ref_schema\":\"" << json_escape(v[i].ref_schema) << "\""
            << ",\"ref_table\":\"" << json_escape(v[i].ref_table) << "\""
            << ",\"ref_column\":\"" << json_escape(v[i].ref_column) << "\""
            << ",\"on_update\":\"" << json_escape(v[i].on_update) << "\""
            << ",\"on_delete\":\"" << json_escape(v[i].on_delete) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B8: 触发器
    app_.get("/api/meta/triggers", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        (void)0;
        std::vector<TriggerInfo> v;
        std::string err;
        if (!rd->list_triggers(schema, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"triggers\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"event\":\"" << json_escape(v[i].event) << "\""
            << ",\"table\":\"" << json_escape(v[i].table) << "\""
            << ",\"timing\":\"" << json_escape(v[i].timing) << "\""
            << ",\"statement\":\"" << json_escape(v[i].statement) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B9: 视图
    app_.get("/api/meta/views", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        (void)0;
        std::vector<ViewInfo> v;
        std::string err;
        if (!rd->list_views(schema, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"views\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"updatable\":\"" << json_escape(v[i].is_updatable) << "\""
            << ",\"definition\":\"" << json_escape(v[i].definition) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B10: 存储过程 / 函数
    app_.get("/api/meta/routines", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        std::vector<RoutineInfo> v; std::string err;
        if (!rd->list_routines(schema, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"routines\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"type\":\"" << json_escape(v[i].type) << "\""
            << ",\"ddl\":\"" << json_escape(v[i].ddl) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B12: 事件（MySQL 专有）
    app_.get("/api/meta/events", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        std::vector<EventInfo> v; std::string err;
        if (!rd->list_events(schema, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"events\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"status\":\"" << json_escape(v[i].status) << "\""
            << ",\"ddl\":\"" << json_escape(v[i].ddl) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // 用户 / 角色
    app_.get("/api/meta/users", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        std::vector<UserInfo> v; std::string err;
        if (!rd->list_users(&v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"users\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"host\":\"" << json_escape(v[i].host) << "\""
            << ",\"plugin\":\"" << json_escape(v[i].plugin) << "\""
            << ",\"privileges\":\"" << json_escape(v[i].privileges) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // B11: 建表语句
    app_.get("/api/meta/ddl", [this](uvcpp_web_request& req,
                                     uvcpp_web_response& resp,
                                     uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        (void)0;
        std::string ddl, err;
        if (!rd->show_create_table(schema, table, &ddl, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        *out = "{\"ok\":true,\"ddl\":\"" + json_escape(ddl) + "\"}";
        return true;
      });
    });
  }

  AppConfig cfg_;
  uvcpp_web_app app_;
  SessionRegistry sessions_;
  ScheduleService schedule_;
  ConnectionStore connections_;
};

UvdbServer::UvdbServer(AppConfig cfg)
    : cfg_(std::move(cfg)), impl_(new Impl(cfg_)) {}

UvdbServer::~UvdbServer() { delete impl_; }

bool UvdbServer::start() { return impl_->start(); }
void UvdbServer::join() { impl_->join(); }
void UvdbServer::stop() { impl_->stop(); }

}  // namespace uvcat
