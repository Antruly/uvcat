/**
 * UvcatServer 实现 —— 路由 + 异步 DB 调度 + 静态资源
 */
#include "uvcat/server.h"
#include "uvcat/db/session.h"
#include "uvcat/db/sql_split.h"
#include "uvcat/db/metadata.h"
#include "uvcat/db/row_editor.h"
#include "uvcat/db/backup.h"
#include "uvcat/db/nb3.h"
#include "uvcat/db/nb3_writer.h"
#include "uvcat/db/export.h"
#include "xlsx_writer.h"
#include "zip_writer.h"
#include "uvcat/db/create.h"
#include "uvcat/db/alter.h"
#include "uvcat/db/sync.h"
#include "uvcat/db/smart_sync.h"
#include "uvcat/db/transfer.h"
#include "uvcat/db/transfer_template_store.h"
#include "uvcat/db/native_backup.h"
#include "uvcat/db/extras.h"
#include "uvcat/db/objects.h"
#include "uvcat/db/paging.h"
#include "uvcat/db/connection_store.h"
#include "uvcat/db/favorite_store.h"
#include "uvcat/db/snippet_store.h"
#include "uvcat/db/import.h"
#include "uvcat/db/query_history.h"
#include "uvcat/db/task_history.h"
#include "uvcat/db/timeout.h"
#include "uvcat/db/ssh_tunnel.h"
#include "uvcat/db/proxy_tunnel.h"
#include "uvcat/db/maintenance.h"
#include "uvcat/db/routine_call.h"
#include "uvcat/db/batch_edit.h"
#include "uvcat/db/dbf.h"
#include "uvcat/db/slow_query.h"
#include "uvcat/db/processes.h"
#include "uvcat/db/server_vars.h"
#include "uvcat/db/sql_format.h"
#include "uvcat/db/profiler.h"
#include "uvcat/db/dictionary.h"
#include "uvcat/db/masking.h"
#include "uvcat/db/generator.h"
#include "uvcat/db/redis_pubsub.h"
#include "uvcat/db/query_builder.h"
#include "uvcat/db/binary_cell.h"
#include "uvcat/db/alter_object.h"
#include "uvcat/db/sql_complete.h"
#include "uvcat/db/redis_keys.h"
#include "uvcat/db/mongo_data.h"
#include "uvcat/db/profile_store.h"
#include "uvcat/db/mask_template_store.h"
#include "uvcat/db/security_store.h"
#include "uvcat/server_settings.h"
#include "uvcat/db/mask_runtime.h"
#include "uvcat/db/danger_guard.h"
#include "uvcat/db/audit_store.h"
#include "uvcat/db/log_store.h"
#include "uvcat/fs_compat.h"
#include "uvcat/db/approval_store.h"
#include "uvcat/db/api_key_store.h"
#include "uvcat/db/skill_store.h"
#include "uvcat/db/server_monitor.h"
#include "uvcat/db/bi_store.h"
#include "uvcat/db/model_store.h"
#include "uvcat/db/model_service.h"
#include "schedule.h"
#include "schedule_time.h"
#include "uvcat/terminal.h"

#include <webapp/uvcpp_web_app.h>
#include <webapp/uvcpp_web_request.h>
#include <webapp/uvcpp_web_response.h>
#include <webapp/uvcpp_web_handler.h>
#include <webapp/uvcpp_web_static.h>
#include <req/uvcpp_work.h>
#include <handle/uvcpp_loop.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <limits.h>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <fstream>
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

/// 记录一条用户发起的查询。`/api/query`、`/api/query/page` 与 SQL 导入
/// 共用；内部元数据查询不经过这里，历史不会被刷满。
/// `conn_kind` / `db_name` 由调用方在**当时**的会话上取（库可能被 USE 切走，
/// 记录的是执行那一刻的库）。`code` 是稳定错误码（query_timeout / unsupported
/// / failed），用于历史检索与回放提示。
void record_history(QueryHistory& hist, const std::string& conn_id,
                    const std::string& conn_name, const std::string& sql,
                    const ResultSet& rs, const char* source,
                    const std::string& conn_kind = {},
                    const std::string& db_name = {},
                    const std::string& code = {},
                    const std::string& username = {}) {
  QueryHistoryEntry e;
  e.ts = QueryHistory::now_iso8601_ms();
  e.username = username;
  e.connection_id = conn_id;
  e.connection_name = conn_name;
  e.connection_kind = conn_kind;
  e.database = db_name;
  e.sql = sql;
  e.elapsed_ms = rs.elapsed_ms;
  e.ok = rs.ok;
  if (!rs.ok) {
    e.error = sanitize_error(rs.error);
    e.error_code = code.empty() ? "failed" : code;
  }
  e.rows = rs.rows.size();
  e.source = source;
  hist.record(std::move(e));
}

std::string result_to_json(const ResultSet& rs, const char* code = nullptr,
                           bool truncated = false) {
  std::ostringstream o;
  o << "{\"ok\":" << (rs.ok ? "true" : "false");
  if (code && *code) {
    o << ",\"code\":\"" << json_escape(code) << "\"";
  }
  if (!rs.ok) {
    o << ",\"error\":\"" << json_escape(sanitize_error(rs.error)) << "\"";
  }
  o << ",\"truncated\":" << (truncated ? "true" : "false");
  o << ",\"elapsed_ms\":" << rs.elapsed_ms;
  o << ",\"affected_rows\":" << rs.affected_rows;
  o << ",\"columns\":[";
  for (size_t i = 0; i < rs.columns.size(); ++i) {
    if (i) o << ',';
    o << "{\"name\":\"" << json_escape(rs.columns[i].name) << "\""
      << ",\"type\":\"" << json_escape(rs.columns[i].type) << "\"";
    if (!rs.columns[i].type_name.empty()) {
      o << ",\"type_name\":\"" << json_escape(rs.columns[i].type_name) << "\"";
    }
    o << "}";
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

/// 多语句里单个结果集的 JSON 片段（不含 `ok` —— 整批的 ok 在顶层）。
std::string multi_result_body_json(const ResultSet& rs, bool truncated) {
  std::ostringstream o;
  o << "{\"affected_rows\":" << rs.affected_rows;
  o << ",\"elapsed_ms\":" << rs.elapsed_ms;
  o << ",\"truncated\":" << (truncated ? "true" : "false");
  o << ",\"columns\":[";
  for (size_t i = 0; i < rs.columns.size(); ++i) {
    if (i) o << ',';
    o << "{\"name\":\"" << json_escape(rs.columns[i].name) << "\""
      << ",\"type\":\"" << json_escape(rs.columns[i].type) << "\"";
    if (!rs.columns[i].type_name.empty()) {
      o << ",\"type_name\":\"" << json_escape(rs.columns[i].type_name) << "\"";
    }
    o << "}";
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

struct ProxyTunnelInfo {
  uint16_t local_port = 0;
  std::string type;
  bool valid() const { return local_port != 0; }
};

// 会话注册表：连接 id -> 会话
class SessionRegistry {
 public:
  struct Entry {
    std::unique_ptr<DbSession> session;
    DbKind kind;
    ConnectionSpec spec;
    std::string saved_name;  ///< 非空 = 由 /api/connections/open 建，记录名字
    /// 非空 = 这条会话走 SSH 隧道；析构/断开时随会话一起关闭。
    /// `spec` 里保存的是原始 host/port（跳板机视角），不是隧道本地端口，
    /// 这样备份 / 同步等按 spec 工作的路由看到的仍是用户填的地址。
    std::shared_ptr<SshTunnel> tunnel;
    /// 非空 = 这条会话走 HTTP CONNECT / SOCKS5 代理隧道（外层本地端口）。
    std::shared_ptr<ProxyTunnel> proxy;
    /// 连接断开或 ssh/proxy 退出后，下一次查询直接回这条错误，不再打到
    /// 一个已经关掉的本地端口上（否则驱动会挂到它自己的超时）。
    std::string tunnel_error;
  };

  /// 连接失败时抛出 `std::runtime_error`，消息是可直接回给用户的中文文本。
  /// `timeout_ms` 由调用方决定（请求里的 `connect_timeout_ms` 优先，否则用
  /// `--connect-timeout`）；0 = 不限。
  ///
  /// 走隧道时：先校验参数 → 建隧道 → 用 `127.0.0.1:<本地端口>` 连数据库。
  /// 隧道失败抛 `kSshErrorPrefix` 开头的错误；数据库失败时也会关掉隧道，
  /// 不留下没人用的 ssh 进程。
  std::string create(const ConnectionSpec& spec,
                     const std::string& saved_name = std::string(),
                     int timeout_ms = 10000) {
    if (spec.has_ssh()) {
      std::string verr;
      if (!validate_ssh_spec(spec, &verr)) {
        throw std::runtime_error(std::string(kSshErrorPrefix) + "：" + verr);
      }
    }
    if (spec.has_proxy()) {
      std::string perr;
      if (!validate_proxy_spec(spec, &perr)) {
        throw std::runtime_error(std::string(kProxyErrorPrefix) + "：" + perr);
      }
    }

    std::shared_ptr<SshTunnel> tunnel;
    std::shared_ptr<ProxyTunnel> proxy;
    ConnectionSpec effective = spec;
    if (spec.has_ssh()) {
      std::string terr;
      tunnel = SshTunnel::open(spec, &terr);
      if (!tunnel) {
        if (terr.rfind(kSshErrorPrefix, 0) == 0) {
          throw std::runtime_error(terr);
        }
        throw std::runtime_error(
            std::string(kSshErrorPrefix) +
            "：无法免交互登录（只支持免密钥登录，请配置免密钥登录）；原始报错：" +
            (terr.empty() ? "无输出" : terr));
      }
      effective.host = "127.0.0.1";
      effective.port = tunnel->local_port();
    }
    if (spec.has_proxy()) {
      std::string perr;
      proxy = ProxyTunnel::open(spec, effective.host, effective.port, &perr);
      if (!proxy) {
        if (tunnel) tunnel->close();
        throw std::runtime_error(std::string(kProxyErrorPrefix) + "：" +
                                 (perr.empty() ? "代理不可用" : perr));
      }
      effective.host = "127.0.0.1";
      effective.port = proxy->local_port();
    }

    auto sess = make_session(spec.kind);
    if (!sess) {
      if (proxy) proxy->close();
      if (tunnel) tunnel->close();
      throw std::runtime_error("backend not available: " +
                               std::string(to_string(spec.kind)));
    }
    OpenSessionResult r =
        open_session_with_timeout(std::move(sess), effective, timeout_ms);
    if (!r.ok) {
      if (proxy) proxy->close();
      if (tunnel) {
        std::string tail = tunnel->stderr_tail(500);
        tunnel->close();
        if (!tail.empty()) {
          // ssh 自己的报错比驱动的「连接被拒绝」有用，放在前面。
          throw std::runtime_error(r.error + "（隧道 stderr：" + tail + "）");
        }
      }
      throw std::runtime_error(r.error);
    }
    std::string id = "c" + std::to_string(++next_id_);
    std::lock_guard<std::mutex> lk(mu_);
    map_[id] = Entry{std::move(r.session), spec.kind, spec, saved_name,
                     std::move(tunnel), std::move(proxy), std::string()};
    return id;
  }

  DbSession* get(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    return it == map_.end() ? nullptr : it->second.session.get();
  }

  std::vector<std::string> ids() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::string> out;
    for (auto& kv : map_) out.push_back(kv.first);
    return out;
  }

  bool has(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    return map_.find(id) != map_.end();
  }

  /// 隧道已失效时返回 true 并写 `*err`；无隧道 / 隧道已退出时返回 false。
  bool tunnel_broken(const std::string& id, std::string* err) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    if (it == map_.end()) return false;
    if (!it->second.tunnel_error.empty()) {
      if (err) *err = it->second.tunnel_error;
      return true;
    }
    bool broken = false;
    if (it->second.tunnel && it->second.tunnel->exited()) {
      const std::string tail = it->second.tunnel->stderr_tail(300);
      it->second.tunnel_error =
          "SSH 隧道已断开（ssh 进程退出），当前连接不可用，请重新连接";
      if (!tail.empty()) it->second.tunnel_error += "；stderr：" + tail;
      broken = true;
    }
    if (it->second.proxy && it->second.proxy->exited()) {
      const std::string tail = it->second.proxy->error_tail();
      it->second.tunnel_error =
          "代理隧道已断开，当前连接不可用，请重新连接";
      if (!tail.empty()) it->second.tunnel_error += "：" + tail;
      broken = true;
    }
    if (!broken) return false;
    it->second.session->close();
    if (err) *err = it->second.tunnel_error;
    return true;
  }

  /// 隧道信息（/api/connect 回包用）。无隧道时 `valid()` 为 false。
  SshTunnelInfo tunnel_info(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    if (it == map_.end() || !it->second.tunnel) return SshTunnelInfo{};
    SshTunnelInfo info;
    info.local_port = it->second.tunnel->local_port();
    info.ssh_pid = it->second.tunnel->pid();
    return info;
  }

  ProxyTunnelInfo proxy_info(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    if (it == map_.end() || !it->second.proxy) return ProxyTunnelInfo{};
    ProxyTunnelInfo info;
    info.local_port = it->second.proxy->local_port();
    info.type = it->second.spec.proxy_type;
    return info;
  }

  ConnectionSpec spec_of(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    return it == map_.end() ? ConnectionSpec{} : it->second.spec;
  }

  /// 重建会话：保留原 entry 的 spec/saved_name（隧道失效时重建 SSH 隧道），
  /// 新会话 open 成功后替换旧会话；失败保留旧 entry 并返回错误。
  /// 所有后端通用（SQLite/PG/ODBC/Redis/Mongo）。
  bool reconnect(const std::string& id, std::string* err) {
    ConnectionSpec spec;
    std::shared_ptr<SshTunnel> old_tunnel;
    std::shared_ptr<ProxyTunnel> old_proxy;
    bool had_tunnel = false, had_proxy = false;
    bool tunnel_dead = false, proxy_dead = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      auto it = map_.find(id);
      if (it == map_.end()) {
        if (err) *err = "unknown connection";
        return false;
      }
      spec = it->second.spec;
      old_tunnel = it->second.tunnel;
      old_proxy = it->second.proxy;
      had_tunnel = (old_tunnel != nullptr);
      had_proxy = (old_proxy != nullptr);
      tunnel_dead = had_tunnel && (old_tunnel->exited() ||
                                   !it->second.tunnel_error.empty());
      proxy_dead = had_proxy && (old_proxy->exited() ||
                                 !it->second.tunnel_error.empty());
    }
    std::shared_ptr<SshTunnel> tunnel = old_tunnel;
    ConnectionSpec effective = spec;
    bool new_tunnel = false;
    if (spec.has_ssh()) {
      if (!had_tunnel || tunnel_dead) {
        std::string terr;
        tunnel = SshTunnel::open(spec, &terr);
        if (!tunnel) {
          if (err) *err = std::string(kSshErrorPrefix) + "：重建隧道失败：" + terr;
          return false;
        }
        new_tunnel = true;
      }
      effective.host = "127.0.0.1";
      effective.port = tunnel->local_port();
    }
    std::shared_ptr<ProxyTunnel> proxy = old_proxy;
    bool new_proxy = false;
    if (spec.has_proxy()) {
      if (!had_proxy || proxy_dead) {
        std::string perr;
        proxy = ProxyTunnel::open(spec, effective.host, effective.port, &perr);
        if (!proxy) {
          if (new_tunnel && tunnel) tunnel->close();
          if (err) *err = std::string(kProxyErrorPrefix) + "：重建代理失败：" + perr;
          return false;
        }
        new_proxy = true;
      }
      effective.host = "127.0.0.1";
      effective.port = proxy->local_port();
    }
    auto nsess = make_session(spec.kind);
    if (!nsess) {
      if (new_proxy && proxy) proxy->close();
      if (new_tunnel && tunnel) tunnel->close();
      if (err) *err = "backend not available: " + std::string(to_string(spec.kind));
      return false;
    }
    const int timeout_ms = static_cast<int>(spec.connect_timeout_sec) * 1000;
    OpenSessionResult r =
        open_session_with_timeout(std::move(nsess), effective, timeout_ms);
    if (!r.ok) {
      if (new_proxy && proxy) proxy->close();
      if (new_tunnel && tunnel) tunnel->close();
      if (err) *err = r.error;
      return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    if (it == map_.end()) {
      r.session->close();
      if (new_proxy && proxy) proxy->close();
      if (new_tunnel && tunnel) tunnel->close();
      if (err) *err = "连接已被断开";
      return false;
    }
    it->second.session->close();
    it->second.session = std::move(r.session);
    if (new_tunnel && tunnel) it->second.tunnel = tunnel;
    if (new_proxy && proxy) it->second.proxy = proxy;
    it->second.tunnel_error.clear();
    return true;
  }

  /// 与 spec_of 相同，但走 SSH 隧道的连接把 host/port 换成隧道本地端口
  /// （Pub/Sub 订阅要新建一条连接，不能连原始跳板机内网地址）。
  ConnectionSpec effective_spec_of(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    if (it == map_.end()) return ConnectionSpec{};
    ConnectionSpec s = it->second.spec;
    if (it->second.tunnel) {
      s.host = "127.0.0.1";
      s.port = it->second.tunnel->local_port();
    }
    if (it->second.proxy) {
      s.host = "127.0.0.1";
      s.port = it->second.proxy->local_port();
    }
    return s;
  }

  /// 会话名（/api/connections/open 建立的连接）：临时连接返回空串。
  std::string saved_name_of(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    return it == map_.end() ? std::string() : it->second.saved_name;
  }

  DbKind kind_of(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    return it == map_.end() ? DbKind::MySQL : it->second.kind;
  }

  bool drop(const std::string& id) {
    // 隧道关闭要等子进程收尾（SIGTERM → 3s → SIGKILL），不能攥着注册表锁做：
    // 那段时间里所有查询路由都会被堵住。
    std::shared_ptr<SshTunnel> tunnel;
    std::shared_ptr<ProxyTunnel> proxy;
    {
      std::lock_guard<std::mutex> lk(mu_);
      auto it = map_.find(id);
      if (it == map_.end()) return false;
      it->second.session->close();
      tunnel = std::move(it->second.tunnel);
      proxy = std::move(it->second.proxy);
      map_.erase(it);
    }
    if (proxy) proxy->close();
    if (tunnel) tunnel->close();
    return true;
  }

  /// 断开所有由已保存连接 `name` 建立的会话；返回断开的个数。
  /// 同名连接可能被 open 多次，所以是复数。关闭隧道（可能等 3 秒）放到锁外。
  size_t drop_by_name(const std::string& name) {
    std::vector<std::shared_ptr<SshTunnel>> tunnels;
    std::vector<std::shared_ptr<ProxyTunnel>> proxies;
    size_t n = 0;
    {
      std::lock_guard<std::mutex> lk(mu_);
      for (auto it = map_.begin(); it != map_.end();) {
        if (it->second.saved_name != name) { ++it; continue; }
        it->second.session->close();
        if (it->second.tunnel) tunnels.push_back(std::move(it->second.tunnel));
        if (it->second.proxy) proxies.push_back(std::move(it->second.proxy));
        it = map_.erase(it);
        ++n;
      }
    }
    for (auto& p : proxies) p->close();
    for (auto& t : tunnels) t->close();
    return n;
  }

  /// 服务停止时关闭全部会话。`DbSession::~DbSession` 不会自动 `close()`，
  /// 若还有未提交事务，`close()` 里的「先回滚再断开 + 记日志」就会漏掉 ——
  /// 进程退出后数据库虽然也会回滚，但那没有可查的日志。这里显式收尾。
  /// 走隧道的会话在这里一并回收 ssh 子进程（`uv_walk` 做不到 —— 这些进程
  /// 不是 libuv 句柄，注册表就是它们的回收表）。
  void close_all() {
    std::vector<std::shared_ptr<SshTunnel>> tunnels;
    std::vector<std::shared_ptr<ProxyTunnel>> proxies;
    {
      std::lock_guard<std::mutex> lk(mu_);
      for (auto& kv : map_) {
        kv.second.session->close();
        if (kv.second.tunnel) tunnels.push_back(std::move(kv.second.tunnel));
        if (kv.second.proxy) proxies.push_back(std::move(kv.second.proxy));
      }
      map_.clear();
    }
    for (auto& p : proxies) p->close();
    for (auto& t : tunnels) t->close();
  }

 private:
  std::mutex mu_;
  std::atomic<uint64_t> next_id_{0};
  std::unordered_map<std::string, Entry> map_;
};

// 后端不支持元数据浏览时的统一响应
constexpr const char* kNoMetaJson =
    "{\"ok\":false,\"error\":\"该后端暂不支持元数据浏览\"}";

/// 定位 JSON 键本身（`"key":`），避免把字符串值里的 `"key"` 误当成键。
size_t json_key_pos(const std::string& body, const std::string& key) {
  const std::string pat = "\"" + key + "\"";
  size_t start = 0;
  while (true) {
    const size_t p = body.find(pat, start);
    if (p == std::string::npos) return p;
    size_t q = p + pat.size();
    while (q < body.size() &&
           std::isspace(static_cast<unsigned char>(body[q])))
      ++q;
    if (q < body.size() && body[q] == ':') return p;
    start = p + pat.size();
  }
}

/// 提取 JSON 布尔字段（容忍 "k":true 与 "k": true）
bool json_get_bool(const std::string& body, const std::string& key,
                   bool fallback = false) {
  const std::string pat = "\"" + key + "\"";
  size_t p = json_key_pos(body, key);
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
  size_t p = json_key_pos(body, key);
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
  size_t p = json_key_pos(body, key);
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

/// 请求体里是否出现某个顶层 JSON 键（用于区分新结构化字段与旧 interval_sec 请求）
bool json_has_key(const std::string& body, const std::string& key) {
  return json_key_pos(body, key) != std::string::npos;
}

/// 提取 JSON 数字数组字段，如 "weekdays":[1,3,5]
std::vector<long long> json_get_num_array(const std::string& body,
                                          const std::string& key) {
  std::vector<long long> out;
  const std::string pat = "\"" + key + "\"";
  size_t p = json_key_pos(body, key);
  if (p == std::string::npos) return out;
  p = body.find(':', p + pat.size());
  if (p == std::string::npos) return out;
  p = body.find('[', p);
  if (p == std::string::npos) return out;
  ++p;
  while (p < body.size()) {
    while (p < body.size() &&
           (std::isspace((unsigned char)body[p]) || body[p] == ','))
      ++p;
    if (p >= body.size() || body[p] == ']') break;
    if (body[p] == '"') {
      ++p;
      const size_t st = p;
      while (p < body.size() && body[p] != '"') ++p;
      try { out.push_back(std::stoll(body.substr(st, p - st))); } catch (...) {}
      if (p < body.size()) ++p;
      continue;
    }
    const size_t st = p;
    if (body[p] == '-' || body[p] == '+') ++p;
    while (p < body.size() && std::isdigit((unsigned char)body[p])) ++p;
    if (p == st) break;
    try { out.push_back(std::stoll(body.substr(st, p - st))); } catch (...) {}
  }
  return out;
}

// 简易 JSON 字段提取（仅用于本项目的固定结构请求体）
std::string json_get(const std::string& body, const std::string& key) {
  const std::string pat = "\"" + key + "\"";
  size_t p = json_key_pos(body, key);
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
  size_t p = json_key_pos(body, key);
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


std::string tf_str(const nlohmann::json& j, const char* key,
                   const std::string& def = std::string()) {
  auto it = j.find(key);
  if (it != j.end() && it->is_string()) return it->get<std::string>();
  return def;
}

bool tf_bool(const nlohmann::json& j, const char* key, bool def) {
  auto it = j.find(key);
  if (it != j.end() && it->is_boolean()) return it->get<bool>();
  return def;
}

long long tf_num(const nlohmann::json& j, const char* key, long long def) {
  auto it = j.find(key);
  if (it != j.end() && it->is_number()) {
    if (it->is_number_unsigned()) return static_cast<long long>(it->get<unsigned long long>());
    return static_cast<long long>(it->get<double>());
  }
  return def;
}

bool tf_string_map(const nlohmann::json& j, const char* key,
                   std::map<std::string, std::string>* out,
                   std::string* err) {
  auto it = j.find(key);
  if (it == j.end() || it->is_null()) return true;
  if (!it->is_object()) {
    if (err) *err = std::string(key) + " 必须是对象";
    return false;
  }
  out->clear();
  for (auto p = it->begin(); p != it->end(); ++p) {
    if (!p.value().is_string()) {
      if (err) *err = std::string(key) + " 的值必须是字符串";
      return false;
    }
    (*out)[p.key()] = p.value().get<std::string>();
  }
  return true;
}

bool tf_parse_plan_options(const nlohmann::json& doc, TransferPlanOptions* opt,
                           std::string* err) {
  if (!doc.is_object()) {
    if (err) *err = "请求体必须是 JSON 对象";
    return false;
  }
  opt->source_schema = tf_str(doc, "src_schema", tf_str(doc, "source_schema"));
  opt->target_schema = tf_str(doc, "dst_schema", tf_str(doc, "target_schema"));
  auto tit = doc.find("tables");
  if (tit != doc.end()) {
    if (!tit->is_array()) {
      if (err) *err = "tables 必须是字符串数组";
      return false;
    }
    for (auto it = tit->begin(); it != tit->end(); ++it) {
      if (!it->is_string() || it->get<std::string>().empty()) {
        if (err) *err = "tables 必须是字符串数组";
        return false;
      }
      opt->tables.push_back(it->get<std::string>());
    }
  }
  if (!tf_string_map(doc, "table_map", &opt->table_map, err)) return false;
  if (!tf_string_map(doc, "column_map", &opt->global_column_map, err)) return false;
  auto cms = doc.find("column_maps");
  if (cms != doc.end() && !cms->is_null()) {
    if (!cms->is_object()) {
      if (err) *err = "column_maps 必须是对象";
      return false;
    }
    for (auto it = cms->begin(); it != cms->end(); ++it) {
      if (!it.value().is_object()) {
        if (err) *err = "column_maps 的值必须是对象";
        return false;
      }
      std::map<std::string, std::string> m;
      for (auto ci = it.value().begin(); ci != it.value().end(); ++ci) {
        if (!ci.value().is_string()) {
          if (err) *err = "column_maps 的列映射值必须是字符串";
          return false;
        }
        m[ci.key()] = ci.value().get<std::string>();
      }
      opt->column_maps[it.key()] = std::move(m);
    }
  }
  opt->auto_map = tf_bool(doc, "auto_map", tf_bool(doc, "auto_column_map", true));
  opt->conflict = tf_str(doc, "conflict", "insert");
  if (opt->conflict != "insert" && opt->conflict != "skip" &&
      opt->conflict != "upsert" && opt->conflict != "replace") {
    if (err) *err = "conflict 必须是 insert / skip / upsert / replace";
    return false;
  }
  opt->verify_content = tf_bool(doc, "verify_content", false);
  opt->verify_sample_rows = static_cast<size_t>(std::max<long long>(
      1, std::min<long long>(10000, tf_num(doc, "verify_sample_rows", 20))));
  opt->include_structure = tf_bool(doc, "structure", tf_bool(doc, "include_structure", true));
  opt->include_data = tf_bool(doc, "data", tf_bool(doc, "include_data", true));
  opt->create_tables = tf_bool(doc, "create_tables",
                               tf_bool(doc, "create_missing_tables", true));
  opt->truncate = tf_bool(doc, "truncate", false);
  opt->where = tf_str(doc, "where");
  if (opt->where.find(';') != std::string::npos) {
    if (err) *err = "where 不能包含分号";
    return false;
  }
  opt->max_rows = static_cast<uint64_t>(std::max<long long>(0, tf_num(doc, "max_rows", 0)));
  opt->batch_rows = static_cast<size_t>(std::max<long long>(
      1, std::min<long long>(10000, tf_num(doc, "batch_rows", 1000))));
  auto mit = doc.find("mask");
  if (mit != doc.end() && mit->is_object()) {
    opt->mask_enabled = tf_bool(*mit, "enabled", true);
    opt->mask_auto_rules = tf_bool(*mit, "auto_rules", true);
    opt->mask_salt = tf_str(*mit, "salt");
    auto mcs = mit->find("categories");
    if (mcs != mit->end() && mcs->is_object()) {
      for (auto ti = mcs->begin(); ti != mcs->end(); ++ti) {
        if (!ti.value().is_object()) continue;
        for (auto ci = ti.value().begin(); ci != ti.value().end(); ++ci)
          if (ci.value().is_string())
            opt->mask_categories[ti.key()][ci.key()] = ci.value().get<std::string>();
      }
    }
  } else {
    opt->mask_enabled = tf_bool(doc, "mask_enabled", false);
    opt->mask_auto_rules = tf_bool(doc, "mask_auto_rules", true);
    opt->mask_salt = tf_str(doc, "mask_salt");
  }
  auto mcs = doc.find("mask_categories");
  if (mcs != doc.end() && mcs->is_object()) {
    for (auto ti = mcs->begin(); ti != mcs->end(); ++ti) {
      if (!ti.value().is_object()) continue;
      for (auto ci = ti.value().begin(); ci != ti.value().end(); ++ci)
        if (ci.value().is_string())
          opt->mask_categories[ti.key()][ci.key()] = ci.value().get<std::string>();
    }
  }
  return true;
}

nlohmann::json tf_template_to_json(const TransferTemplate& t) {
  nlohmann::json j;
  j["source_schema"] = t.source_schema;
  j["target_schema"] = t.target_schema;
  j["source_backend"] = t.source_backend;
  j["target_backend"] = t.target_backend;
  j["include_structure"] = t.include_structure;
  j["include_data"] = t.include_data;
  j["auto_map"] = t.auto_map;
  j["create_tables"] = t.create_tables;
  j["truncate"] = t.truncate;
  j["mask_enabled"] = t.mask_enabled;
  j["mask_salt"] = t.mask_salt;
  j["conflict"] = t.conflict;
  j["verify_content"] = t.verify_content;
  j["verify_sample_rows"] = t.verify_sample_rows;
  j["where"] = t.where;
  j["max_rows"] = t.max_rows;
  j["batch_rows"] = t.batch_rows;
  for (size_t i = 0; i < t.warnings.size(); ++i)
    j["warnings"].push_back(sanitize_error(t.warnings[i]));
  nlohmann::json arr = nlohmann::json::array();
  for (size_t i = 0; i < t.tables.size(); ++i) {
    const TransferTableSpec& s = t.tables[i];
    nlohmann::json tj;
    tj["source_table"] = s.source_table;
    tj["target_table"] = s.target_table;
    tj["target_exists"] = s.target_exists;
    tj["create_table"] = s.create_table;
    tj["primary_key"] = s.primary_key;
    for (size_t k = 0; k < s.warnings.size(); ++k)
      tj["warnings"].push_back(sanitize_error(s.warnings[k]));
    tj["unmapped_source"] = s.unmapped_source;
    tj["unmapped_target"] = s.unmapped_target;
    tj["create_ddl"] = s.create_ddl;
    nlohmann::json cols = nlohmann::json::array();
    for (size_t c = 0; c < s.columns.size(); ++c) {
      const TransferColumnSpec& cs = s.columns[c];
      cols.push_back({{"source_column", cs.source_column},
                      {"target_column", cs.target_column},
                      {"source_type", cs.source_type},
                      {"target_type", cs.target_type},
                      {"auto_mapped", cs.auto_mapped},
                      {"mask_category", cs.mask_category}});
    }
    tj["columns"] = std::move(cols);
    arr.push_back(std::move(tj));
  }
  j["tables"] = std::move(arr);
  return j;
}

bool tf_template_from_json(const nlohmann::json& j, TransferTemplate* t,
                           std::string* err) {
  if (!j.is_object()) {
    if (err) *err = "template 必须是对象";
    return false;
  }
  t->source_schema = tf_str(j, "source_schema");
  t->target_schema = tf_str(j, "target_schema");
  t->source_backend = tf_str(j, "source_backend");
  t->target_backend = tf_str(j, "target_backend");
  t->include_structure = tf_bool(j, "include_structure", true);
  t->include_data = tf_bool(j, "include_data", true);
  t->auto_map = tf_bool(j, "auto_map", true);
  t->create_tables = tf_bool(j, "create_tables", true);
  t->truncate = tf_bool(j, "truncate", false);
  t->mask_enabled = tf_bool(j, "mask_enabled", false);
  t->mask_salt = tf_str(j, "mask_salt", "uvcat-transfer");
  t->conflict = tf_str(j, "conflict", "insert");
  if (t->conflict != "insert" && t->conflict != "skip" &&
      t->conflict != "upsert" && t->conflict != "replace") {
    if (err) *err = "conflict 必须是 insert / skip / upsert / replace";
    return false;
  }
  t->verify_content = tf_bool(j, "verify_content", false);
  t->verify_sample_rows = static_cast<size_t>(std::max<long long>(
      1, std::min<long long>(10000, tf_num(j, "verify_sample_rows", 20))));
  t->where = tf_str(j, "where");
  if (t->where.find(';') != std::string::npos) {
    if (err) *err = "where 不能包含分号";
    return false;
  }
  t->max_rows = static_cast<uint64_t>(std::max<long long>(0, tf_num(j, "max_rows", 0)));
  t->batch_rows = static_cast<size_t>(std::max<long long>(
      1, std::min<long long>(10000, tf_num(j, "batch_rows", 1000))));
  auto tit = j.find("tables");
  if (tit == j.end() || !tit->is_array()) {
    if (err) *err = "template.tables 必须是数组";
    return false;
  }
  t->tables.clear();
  for (auto it = tit->begin(); it != tit->end(); ++it) {
    if (!it->is_object()) {
      if (err) *err = "template.tables 项必须是对象";
      return false;
    }
    TransferTableSpec s;
    s.source_table = tf_str(*it, "source_table");
    s.target_table = tf_str(*it, "target_table", s.source_table);
    if (s.source_table.empty()) {
      if (err) *err = "template.tables 项缺少 source_table";
      return false;
    }
    s.target_exists = tf_bool(*it, "target_exists", false);
    s.create_table = tf_bool(*it, "create_table", !s.target_exists);
    auto cit = it->find("columns");
    if (cit != it->end() && cit->is_array()) {
      for (auto ci = cit->begin(); ci != cit->end(); ++ci) {
        if (!ci->is_object()) continue;
        TransferColumnSpec cs;
        cs.source_column = tf_str(*ci, "source_column");
        cs.target_column = tf_str(*ci, "target_column");
        cs.source_type = tf_str(*ci, "source_type");
        cs.target_type = tf_str(*ci, "target_type");
        cs.auto_mapped = tf_bool(*ci, "auto_mapped", true);
        cs.mask_category = tf_str(*ci, "mask_category");
        if (cs.source_column.empty()) continue;
        if (cs.target_column.empty()) cs.target_column = cs.source_column;
        s.columns.push_back(std::move(cs));
      }
    }
    auto pit = it->find("primary_key");
    if (pit != it->end() && pit->is_array()) {
      for (auto pi = pit->begin(); pi != pit->end(); ++pi)
        if (pi->is_string()) s.primary_key.push_back(pi->get<std::string>());
    }
    t->tables.push_back(std::move(s));
  }
  if (t->tables.empty()) {
    if (err) *err = "template.tables 不能为空";
    return false;
  }
  return true;
}

nlohmann::json tf_apply_report_to_json(const TransferApplyReport& r) {
  nlohmann::json j;
  j["ok"] = r.ok;
  j["code"] = r.code;
  j["error"] = sanitize_error(r.error);
  j["applied"] = true;
  j["source_schema"] = r.source_schema;
  j["target_schema"] = r.target_schema;
  j["source_backend"] = r.source_backend;
  j["target_backend"] = r.target_backend;
  j["tables_total"] = r.tables_total;
  j["tables_ok"] = r.tables_ok;
  j["rows_read"] = r.rows_read;
  j["rows_written"] = r.rows_written;
  j["rows_inserted"] = r.rows_inserted;
  j["rows_updated"] = r.rows_updated;
  j["rows_skipped"] = r.rows_skipped;
  j["elapsed_ms"] = r.elapsed_ms;
  for (size_t i = 0; i < r.failures.size(); ++i) j["failures"].push_back(sanitize_error(r.failures[i]));
  for (size_t i = 0; i < r.warnings.size(); ++i) j["warnings"].push_back(sanitize_error(r.warnings[i]));
  nlohmann::json arr = nlohmann::json::array();
  for (size_t i = 0; i < r.tables.size(); ++i) {
    const TransferTableResult& t = r.tables[i];
    nlohmann::json tj;
    tj["source_table"] = t.source_table;
    tj["target_table"] = t.target_table;
    tj["ok"] = t.ok;
    tj["created_table"] = t.created_table;
    tj["truncated"] = t.truncated;
    tj["verified"] = t.verified;
    tj["verify_skipped"] = t.verify_skipped;
    tj["code"] = t.code;
    tj["error"] = sanitize_error(t.error);
    tj["rows_read"] = t.rows_read;
    tj["rows_written"] = t.rows_written;
    tj["rows_inserted"] = t.rows_inserted;
    tj["rows_updated"] = t.rows_updated;
    tj["rows_skipped"] = t.rows_skipped;
    tj["source_count"] = t.source_count;
    tj["target_count"] = t.target_count;
    tj["content_verified"] = t.content_verified;
    tj["content_verify_skipped"] = t.content_verify_skipped;
    tj["content_rows_checked"] = t.content_rows_checked;
    tj["content_mismatches"] = t.content_mismatches;
    tj["content_detail"] = sanitize_error(t.content_detail);
    tj["columns"] = t.columns_covered;
    tj["elapsed_ms"] = t.elapsed_ms;
    for (size_t k = 0; k < t.errors.size(); ++k)
      tj["errors"].push_back(sanitize_error(t.errors[k]));
    for (size_t k = 0; k < t.warnings.size(); ++k)
      tj["warnings"].push_back(sanitize_error(t.warnings[k]));
    arr.push_back(std::move(tj));
  }
  j["tables"] = std::move(arr);
  return j;
}


// ==================== 传输后台任务（进度 / 取消 / 断点续传） ====================

std::string tf_now_iso_ms() {
  using namespace std::chrono;
  const auto t = system_clock::now();
  const auto ms = duration_cast<milliseconds>(t.time_since_epoch()).count();
  return std::to_string(static_cast<long long>(ms));
}

uint64_t tf_wall_ms() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count());
}

uint64_t tf_steady_ms() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool tf_valid_job_id(const std::string& id) {
  if (id.empty() || id.size() > 80) return false;
  for (char c : id) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (!(std::isalnum(u) || c == '_' || c == '-')) return false;
  }
  return true;
}

std::string tf_hex_encode(const std::string& in) {
  static const char* H = "0123456789abcdef";
  std::string out;
  out.reserve(in.size() * 2);
  for (unsigned char c : in) {
    out.push_back(H[c >> 4]);
    out.push_back(H[c & 15]);
  }
  return out;
}

std::string tf_hex_decode(const std::string& in) {
  auto hv = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  for (size_t i = 0; i + 1 < in.size(); i += 2) {
    const int a = hv(in[i]), b = hv(in[i + 1]);
    if (a < 0 || b < 0) return std::string();
    out.push_back(static_cast<char>((a << 4) | b));
  }
  return out;
}

nlohmann::json tf_checkpoint_to_json(
    const std::map<std::string, TransferTableCheckpoint>& cp) {
  nlohmann::json j = nlohmann::json::object();
  for (auto it = cp.begin(); it != cp.end(); ++it) {
    const TransferTableCheckpoint& c = it->second;
    j[it->first] = {{"done", c.done},
                    {"created_table", c.created_table},
                    {"truncated", c.truncated},
                    {"rows_read", c.rows_read},
                    {"rows_written", c.rows_written},
                    {"has_last_pk", c.has_last_pk},
                    {"last_pk_hex", tf_hex_encode(c.last_pk)},
                    {"offset", c.offset}};
  }
  return j;
}

bool tf_checkpoint_from_json(const nlohmann::json& j,
                             std::map<std::string, TransferTableCheckpoint>* out) {
  out->clear();
  if (!j.is_object()) return true;
  for (auto it = j.begin(); it != j.end(); ++it) {
    if (!it.value().is_object()) continue;
    const auto& v = it.value();
    TransferTableCheckpoint c;
    c.done = tf_bool(v, "done", false);
    c.created_table = tf_bool(v, "created_table", false);
    c.truncated = tf_bool(v, "truncated", false);
    c.rows_read = static_cast<uint64_t>(std::max<long long>(0, tf_num(v, "rows_read", 0)));
    c.rows_written = static_cast<uint64_t>(std::max<long long>(0, tf_num(v, "rows_written", 0)));
    c.has_last_pk = tf_bool(v, "has_last_pk", false);
    c.last_pk = tf_hex_decode(tf_str(v, "last_pk_hex"));
    c.offset = static_cast<uint64_t>(std::max<long long>(0, tf_num(v, "offset", 0)));
    (*out)[it.key()] = c;
  }
  return true;
}

bool tf_write_atomic_file(const std::string& path, const std::string& content) {
  const std::string tmp = path + ".tmp";
  {
    std::ofstream out(tmp.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out.good()) return false;
  }
  ::chmod(tmp.c_str(), 0600);
  return std::rename(tmp.c_str(), path.c_str()) == 0;
}

bool tf_read_file(const std::string& path, std::string* out) {
  std::ifstream in(path.c_str(), std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  *out = ss.str();
  return true;
}

std::string tf_jobs_dir(const std::string& data_dir) {
  return data_dir + "/transfer_jobs";
}

void tf_ensure_jobs_dir(const std::string& dir) {
  ::mkdir(dir.c_str(), 0700);
}

class TransferJob {
 public:
  struct Snapshot {
    std::string id;
    std::string state = "running";
    std::string current_table;
    std::string error;
    size_t table_index = 0;
    size_t tables_total = 0;
    size_t tables_done = 0;
    uint64_t rows_read = 0;
    uint64_t rows_written = 0;
    uint64_t rows_total_estimate = 0;
    double elapsed_ms = 0;
    uint64_t started_at_ms = 0;
    uint64_t finished_at_ms = 0;
    bool cancel_requested = false;
    std::vector<std::string> failures;
    std::string result_json;
  };

  explicit TransferJob(const std::string& id)
      : id_(id), started_steady_(tf_steady_ms()), started_at_(tf_wall_ms()) {}

  const std::string& id() const { return id_; }

  void set_tables_total(size_t n) {
    std::lock_guard<std::mutex> lk(mu_);
    tables_total_ = n;
  }
  void set_total_estimate(uint64_t n) {
    std::lock_guard<std::mutex> lk(mu_);
    rows_total_estimate_ = n;
  }
  void set_state(const std::string& st) {
    std::lock_guard<std::mutex> lk(mu_);
    state_ = st;
  }
  void request_cancel() {
    cancel_.store(true, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(mu_);
    cancel_requested_ = true;
  }
  bool cancel_requested() const {
    return cancel_.load(std::memory_order_relaxed);
  }
  void update_progress(const std::string& cur_table, size_t table_idx,
                       size_t tables_done, uint64_t rows_read,
                       uint64_t rows_written, bool table_done) {
    std::lock_guard<std::mutex> lk(mu_);
    current_table_ = cur_table;
    table_index_ = table_idx;
    tables_done_ = tables_done;
    rows_read_ = rows_read;
    rows_written_ = rows_written;
    if (table_done) current_table_.clear();
  }
  void finish(const TransferApplyReport& rep, const std::string& result_json) {
    std::lock_guard<std::mutex> lk(mu_);
    const uint64_t now = tf_steady_ms();
    elapsed_base_ms_ += static_cast<double>(now - started_steady_);
    started_steady_ = now;
    finished_ = true;
    finished_at_ = tf_wall_ms();
    if (rep.cancelled) {
      state_ = "cancelled";
      error_ = rep.error;
    } else if (rep.ok) {
      state_ = "done";
      error_.clear();
    } else {
      state_ = "failed";
      error_ = rep.error.empty() ? "传输失败" : rep.error;
    }
    if (rep.tables_total > 0) tables_total_ = rep.tables_total;
    if (!rep.cancelled) {
      if (rep.rows_read > rows_read_) rows_read_ = rep.rows_read;
      if (rep.rows_written > rows_written_) rows_written_ = rep.rows_written;
      if (rep.tables_ok > tables_done_) tables_done_ = rep.tables_ok;
    }
    for (size_t i = 0; i < rep.failures.size(); ++i)
      failures_.push_back(sanitize_error(rep.failures[i]));
    result_json_ = result_json;
  }
  void fail(const std::string& error) {
    std::lock_guard<std::mutex> lk(mu_);
    const uint64_t now = tf_steady_ms();
    elapsed_base_ms_ += static_cast<double>(now - started_steady_);
    started_steady_ = now;
    finished_ = true;
    finished_at_ = tf_wall_ms();
    state_ = "failed";
    error_ = sanitize_error(error);
  }
  void set_result_json(const std::string& r) {
    std::lock_guard<std::mutex> lk(mu_);
    result_json_ = r;
  }
  void restore_elapsed_and_state(const std::string& state,
                                 const std::string& cur_table, size_t idx,
                                 size_t total, size_t done, uint64_t rr,
                                 uint64_t rw, uint64_t est, double elapsed_ms,
                                 uint64_t started_at, uint64_t finished_at,
                                 const std::string& err,
                                 const std::vector<std::string>& failures) {
    std::lock_guard<std::mutex> lk(mu_);
    state_ = state;
    current_table_ = cur_table;
    table_index_ = idx;
    tables_total_ = total;
    tables_done_ = done;
    rows_read_ = rr;
    rows_written_ = rw;
    rows_total_estimate_ = est;
    elapsed_base_ms_ = elapsed_ms;
    started_steady_ = tf_steady_ms();
    started_at_ = started_at ? started_at : tf_wall_ms();
    finished_at_ = finished_at;
    finished_ = (state == "done" || state == "failed" || state == "cancelled");
    error_ = err;
    failures_ = failures;
  }

  Snapshot snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    Snapshot sn;
    sn.id = id_;
    sn.state = state_;
    sn.current_table = current_table_;
    sn.error = error_;
    sn.table_index = table_index_;
    sn.tables_total = tables_total_;
    sn.tables_done = tables_done_;
    sn.rows_read = rows_read_;
    sn.rows_written = rows_written_;
    sn.rows_total_estimate = rows_total_estimate_;
    sn.elapsed_ms = finished_
        ? elapsed_base_ms_
        : elapsed_base_ms_ + static_cast<double>(tf_steady_ms() - started_steady_);
    sn.started_at_ms = started_at_;
    sn.finished_at_ms = finished_at_;
    sn.cancel_requested = cancel_requested_;
    sn.failures = failures_;
    sn.result_json = result_json_;
    return sn;
  }

 private:
  std::string id_;
  mutable std::mutex mu_;
  std::string state_ = "running";
  std::string current_table_;
  std::string error_;
  size_t table_index_ = 0;
  size_t tables_total_ = 0;
  size_t tables_done_ = 0;
  uint64_t rows_read_ = 0;
  uint64_t rows_written_ = 0;
  uint64_t rows_total_estimate_ = 0;
  uint64_t started_steady_ = 0;
  double elapsed_base_ms_ = 0;
  uint64_t started_at_ = 0;
  uint64_t finished_at_ = 0;
  bool finished_ = false;
  bool cancel_requested_ = false;
  std::atomic<bool> cancel_{false};
  std::vector<std::string> failures_;
  std::string result_json_;
};

bool tf_save_job_state(const std::string& jobs_dir, const TransferJob::Snapshot& sn,
                       const std::map<std::string, TransferTableCheckpoint>& cp) {
  nlohmann::json j;
  j["id"] = sn.id;
  j["state"] = sn.state;
  j["current_table"] = sn.current_table;
  j["table_index"] = sn.table_index;
  j["tables_total"] = sn.tables_total;
  j["tables_done"] = sn.tables_done;
  j["rows_read"] = sn.rows_read;
  j["rows_written"] = sn.rows_written;
  j["rows_total_estimate"] = sn.rows_total_estimate;
  j["elapsed_ms"] = sn.elapsed_ms;
  j["started_at_ms"] = sn.started_at_ms;
  j["finished_at_ms"] = sn.finished_at_ms;
  j["cancel_requested"] = sn.cancel_requested;
  j["error"] = sanitize_error(sn.error);
  nlohmann::json fl = nlohmann::json::array();
  for (size_t i = 0; i < sn.failures.size(); ++i) fl.push_back(sanitize_error(sn.failures[i]));
  j["failures"] = std::move(fl);
  j["checkpoint"] = tf_checkpoint_to_json(cp);
  return tf_write_atomic_file(jobs_dir + "/" + sn.id + ".state.json",
                              j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

bool tf_save_job_meta(const std::string& jobs_dir, const std::string& id,
                      const TransferTemplate& tmpl, bool include_structure,
                      bool include_data, bool continue_on_error, bool verify,
                      const std::string& src_conn, const std::string& dst_conn) {
  nlohmann::json j;
  j["id"] = id;
  j["include_structure"] = include_structure;
  j["include_data"] = include_data;
  j["continue_on_error"] = continue_on_error;
  j["verify"] = verify;
  j["src_connection_id"] = src_conn;
  j["dst_connection_id"] = dst_conn;
  j["template"] = tf_template_to_json(tmpl);
  return tf_write_atomic_file(jobs_dir + "/" + id + ".meta.json",
                              j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

bool tf_save_job_result(const std::string& jobs_dir, const std::string& id,
                        const std::string& result_json) {
  return tf_write_atomic_file(jobs_dir + "/" + id + ".result.json", result_json);
}

nlohmann::json tf_job_status_json(const TransferJob::Snapshot& sn,
                                  const std::map<std::string, TransferTableCheckpoint>* cp,
                                  bool include_checkpoint) {
  nlohmann::json j;
  j["ok"] = true;
  j["job_id"] = sn.id;
  j["state"] = sn.state;
  j["cancel_requested"] = sn.cancel_requested;
  j["current_table"] = sn.current_table;
  j["table_index"] = sn.table_index;
  j["tables_total"] = sn.tables_total;
  j["tables_done"] = sn.tables_done;
  j["rows_read"] = sn.rows_read;
  j["rows_written"] = sn.rows_written;
  j["rows_total_estimate"] = sn.rows_total_estimate;
  double percent = 0;
  if (sn.state == "done") percent = 100.0;
  else if (sn.rows_total_estimate > 0)
    percent = std::min(99.9, 100.0 * static_cast<double>(sn.rows_written) /
                                 static_cast<double>(sn.rows_total_estimate));
  else if (sn.tables_total > 0)
    percent = std::min(99.9, 100.0 * static_cast<double>(sn.tables_done) /
                                 static_cast<double>(sn.tables_total));
  j["percent"] = percent;
  j["elapsed_ms"] = sn.elapsed_ms;
  j["started_at_ms"] = sn.started_at_ms;
  j["finished_at_ms"] = sn.finished_at_ms;
  j["error"] = sanitize_error(sn.error);
  j["failures"] = sn.failures;
  j["resumable"] = (sn.state == "cancelled" || sn.state == "failed");
  if (sn.state == "done" || sn.state == "failed" || sn.state == "cancelled") {
    if (!sn.result_json.empty()) {
      try {
        j["result"] = nlohmann::json::parse(sn.result_json);
      } catch (...) {}
    }
  }
  if (include_checkpoint && cp) j["checkpoint"] = tf_checkpoint_to_json(*cp);
  return j;
}

// ---------------------------------------------------------------- 备份任务
std::string bk_jobs_dir(const std::string& data_dir) {
  return data_dir + "/backup_jobs";
}

void bk_mkdir_p(const std::string& dir) {
  std::string cur;
  for (size_t i = 0; i < dir.size(); ++i) {
    if (dir[i] == '/' && i > 0) ::mkdir(cur.c_str(), 0755);
    cur.push_back(dir[i]);
  }
  if (!cur.empty()) ::mkdir(cur.c_str(), 0755);
}

std::string bk_safe_token(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size() && out.size() < 48; ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (std::isalnum(c) || c == '_' || c == '-' || c == '.') out.push_back(static_cast<char>(c));
    else out.push_back('_');
  }
  return out.empty() ? std::string("x") : out;
}

std::string bk_basename(const std::string& p) {
  size_t pos = p.find_last_of('/');
  return pos == std::string::npos ? p : p.substr(pos + 1);
}

void bk_remove_path(const std::string& p) {
  if (p.empty()) return;
  struct stat st;
  if (::lstat(p.c_str(), &st) != 0) return;
  if (!S_ISDIR(st.st_mode)) { ::unlink(p.c_str()); return; }
  DIR* d = opendir(p.c_str());
  if (d) {
    struct dirent* e;
    while ((e = readdir(d)) != nullptr) {
      std::string n = e->d_name;
      if (n == "." || n == "..") continue;
      bk_remove_path(p + "/" + n);
    }
    closedir(d);
  }
  ::rmdir(p.c_str());
}

std::string bk_rel_if_backups(const std::string& data_dir, const std::string& abs) {
  const std::string root = data_dir + "/backups/";
  if (abs.compare(0, root.size(), root) == 0) {
    std::string rel = abs.substr(root.size());
    if (!rel.empty() && rel.find('/') == std::string::npos &&
        rel.find("..") == std::string::npos)
      return rel;
  }
  return std::string();
}

class BackupJob {
 public:
  BackupJob(const std::string& id, const std::string& kind)
      : id_(id), kind_(kind), ctl_(std::make_shared<JobControl>()) {
    started_at_ms_ = tf_wall_ms();
  }

  const std::string& id() const { return id_; }
  const std::string& kind() const { return kind_; }
  std::shared_ptr<JobControl> control() const { return ctl_; }

  void set_meta(const std::string& conn_id, const std::string& conn_name,
                const std::string& schema, const std::string& scope) {
    std::lock_guard<std::mutex> lk(mu_);
    connection_id_ = conn_id;
    connection_name_ = conn_name;
    schema_ = schema;
    scope_ = scope;
  }
  void set_paths(const std::string& input_path, const std::string& output_path) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!input_path.empty()) input_path_ = input_path;
    if (!output_path.empty()) output_path_ = output_path;
  }
  void set_pausable(bool b) {
    std::lock_guard<std::mutex> lk(mu_);
    pausable_ = b;
  }
  void add_log(const std::string& line) {
    std::lock_guard<std::mutex> lk(mu_);
    logs_.push_back(line);
    if (logs_.size() > 60) logs_.erase(logs_.begin(), logs_.begin() + (logs_.size() - 60));
  }
  void set_progress(const TaskProgress& p) {
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_locked()) return;
    if (!p.phase.empty()) progress_.phase = p.phase;
    if (!p.message.empty()) progress_.message = p.message;
    if (!p.current_table.empty()) progress_.current_table = p.current_table;
    progress_.percent = p.percent;
    progress_.processed_bytes = p.processed_bytes;
    if (p.total_bytes > 0 || progress_.total_bytes == 0)
      progress_.total_bytes = p.total_bytes;
    if (p.tables_total > 0) {
      progress_.tables_total = p.tables_total;
      progress_.tables_done = p.tables_done;
    } else if (progress_.tables_total == 0) {
      progress_.tables_done = p.tables_done;
    }
    if (p.rows_total > 0) {
      progress_.rows_total = p.rows_total;
      progress_.rows_done = p.rows_done;
    } else if (progress_.rows_total == 0) {
      progress_.rows_done = p.rows_done;
    }
  }

  bool is_finished() const {
    std::lock_guard<std::mutex> lk(mu_);
    return finished_locked();
  }

  /// 返回 false 表示任务已结束或不可暂停。
  bool request_pause(bool* already_finished, bool* not_pausable) {
    if (already_finished) *already_finished = false;
    if (not_pausable) *not_pausable = false;
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_locked()) {
      if (already_finished) *already_finished = true;
      return false;
    }
    if (!pausable_) {
      if (not_pausable) *not_pausable = true;
      return false;
    }
    state_ = "paused";
    ctl_->pause();
    return true;
  }
  bool request_resume(bool* already_finished) {
    if (already_finished) *already_finished = false;
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_locked()) {
      if (already_finished) *already_finished = true;
      return false;
    }
    if (state_ == "paused") {
      state_ = "running";
      ctl_->resume();
    }
    return true;
  }
  bool request_cancel(bool* already_finished) {
    if (already_finished) *already_finished = false;
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_locked()) {
      if (already_finished) *already_finished = true;
      return false;
    }
    cancel_requested_ = true;
    ctl_->cancel();
    return true;
  }
  void finish_done(const nlohmann::json& result) {
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_locked()) return;
    state_ = "done";
    finished_at_ms_ = tf_wall_ms();
    progress_.percent = 100;
    progress_.phase = "done";
    progress_.message = "任务完成";
    result_json_ = result.dump(-1, ' ', false,
                               nlohmann::json::error_handler_t::replace);
    ctl_->finish();
  }
  void finish_failed(const std::string& error) {
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_locked()) return;
    state_ = "failed";
    finished_at_ms_ = tf_wall_ms();
    error_ = sanitize_error(error);
    progress_.message = error_;
    ctl_->finish();
  }
  void finish_cancelled(const std::string& message) {
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_locked()) return;
    state_ = "cancelled";
    finished_at_ms_ = tf_wall_ms();
    error_ = sanitize_error(message.empty() ? "已取消" : message);
    progress_.message = error_;
    ctl_->finish();
  }

  nlohmann::json to_json(bool include_logs) const {
    std::lock_guard<std::mutex> lk(mu_);
    nlohmann::json j;
    j["id"] = id_;
    j["job_id"] = id_;
    j["kind"] = kind_;
    j["state"] = state_;
    j["connection_id"] = connection_id_;
    j["connection"] = connection_name_;
    j["schema"] = schema_;
    j["scope"] = scope_;
    j["pausable"] = pausable_;
    j["cancel_requested"] = cancel_requested_;
    j["started_at_ms"] = started_at_ms_;
    j["finished_at_ms"] = finished_at_ms_;
    const uint64_t end = finished_at_ms_ ? finished_at_ms_ : tf_wall_ms();
    j["elapsed_ms"] = end >= started_at_ms_ ? end - started_at_ms_ : 0;
    nlohmann::json pj;
    pj["percent"] = progress_.percent;
    pj["phase"] = progress_.phase;
    pj["message"] = progress_.message;
    pj["current_table"] = progress_.current_table;
    pj["processed_bytes"] = progress_.processed_bytes;
    pj["total_bytes"] = progress_.total_bytes;
    pj["tables_done"] = progress_.tables_done;
    pj["tables_total"] = progress_.tables_total;
    pj["rows_done"] = progress_.rows_done;
    pj["rows_total"] = progress_.rows_total;
    j["progress"] = pj;
    // 顶层也放一份常用字段，便于脚本直接读
    j["percent"] = progress_.percent;
    j["phase"] = progress_.phase;
    j["processed_bytes"] = progress_.processed_bytes;
    j["total_bytes"] = progress_.total_bytes;
    j["tables_done"] = progress_.tables_done;
    j["tables_total"] = progress_.tables_total;
    j["rows_done"] = progress_.rows_done;
    j["rows_total"] = progress_.rows_total;
    j["progress_message"] = progress_.message;
    j["error"] = sanitize_error(error_);
    if (!input_path_.empty()) j["input_path"] = input_path_;
    if (!output_path_.empty()) j["output_path"] = output_path_;
    if (!result_json_.empty()) {
      try {
        j["result"] = nlohmann::json::parse(result_json_);
        if (j["result"].is_object() && j["result"].contains("items") &&
            j["result"]["items"].is_array()) {
          nlohmann::json files = nlohmann::json::array();
          for (auto it = j["result"]["items"].begin();
               it != j["result"]["items"].end(); ++it) {
            if (it->is_object() && it->contains("file"))
              files.push_back((*it)["file"]);
          }
          j["result_files"] = files;
        }
      } catch (...) {}
    }
    if (include_logs) j["logs"] = logs_;
    return j;
  }

  static std::shared_ptr<BackupJob> from_json(const nlohmann::json& j,
                                              bool* changed) {
    if (!j.is_object()) return std::shared_ptr<BackupJob>();
    std::string id = tf_str(j, "id", tf_str(j, "job_id", ""));
    if (id.empty()) return std::shared_ptr<BackupJob>();
    std::string kind = tf_str(j, "kind", "backup");
    std::shared_ptr<BackupJob> job(new BackupJob(id, kind));
    job->state_ = tf_str(j, "state", "failed");
    job->connection_id_ = tf_str(j, "connection_id", "");
    job->connection_name_ = tf_str(j, "connection", "");
    job->schema_ = tf_str(j, "schema", "");
    job->scope_ = tf_str(j, "scope", "");
    job->input_path_ = tf_str(j, "input_path", "");
    job->output_path_ = tf_str(j, "output_path", "");
    job->error_ = tf_str(j, "error", "");
    job->pausable_ = tf_bool(j, "pausable", true);
    job->cancel_requested_ = tf_bool(j, "cancel_requested", false);
    job->started_at_ms_ = static_cast<uint64_t>(
        std::max<long long>(0, tf_num(j, "started_at_ms", 0)));
    job->finished_at_ms_ = static_cast<uint64_t>(
        std::max<long long>(0, tf_num(j, "finished_at_ms", 0)));
    if (j.contains("progress") && j["progress"].is_object()) {
      const nlohmann::json& p = j["progress"];
      job->progress_.percent = static_cast<int>(tf_num(p, "percent", -1));
      job->progress_.phase = tf_str(p, "phase", "");
      job->progress_.message = tf_str(p, "message", "");
      job->progress_.current_table = tf_str(p, "current_table", "");
      job->progress_.processed_bytes = static_cast<uint64_t>(
          std::max<long long>(0, tf_num(p, "processed_bytes", 0)));
      job->progress_.total_bytes = static_cast<uint64_t>(
          std::max<long long>(0, tf_num(p, "total_bytes", 0)));
      job->progress_.tables_done = static_cast<uint64_t>(
          std::max<long long>(0, tf_num(p, "tables_done", 0)));
      job->progress_.tables_total = static_cast<uint64_t>(
          std::max<long long>(0, tf_num(p, "tables_total", 0)));
      job->progress_.rows_done = static_cast<uint64_t>(
          std::max<long long>(0, tf_num(p, "rows_done", 0)));
      job->progress_.rows_total = static_cast<uint64_t>(
          std::max<long long>(0, tf_num(p, "rows_total", 0)));
    }
    if (j.contains("logs") && j["logs"].is_array()) {
      for (auto it = j["logs"].begin(); it != j["logs"].end(); ++it)
        if (it->is_string()) job->logs_.push_back(it->get<std::string>());
    }
    if (j.contains("result")) {
      job->result_json_ = j["result"].dump(-1, ' ', false,
                                          nlohmann::json::error_handler_t::replace);
    }
    if (job->state_ == "running" || job->state_ == "paused") {
      job->state_ = "failed";
      job->error_ = "服务重启，任务已中断";
      if (job->finished_at_ms_ == 0) job->finished_at_ms_ = tf_wall_ms();
      job->progress_.message = job->error_;
      job->cancel_requested_ = false;
      if (changed) *changed = true;
    }
    return job;
  }

 private:
  struct SnapshotState {};
  bool finished_locked() const {
    return state_ == "done" || state_ == "failed" || state_ == "cancelled";
  }

  std::string id_;
  std::string kind_;
  mutable std::mutex mu_;
  std::string state_ = "running";
  std::string connection_id_, connection_name_, schema_, scope_;
  std::string error_;
  std::string input_path_, output_path_;
  TaskProgress progress_;
  std::vector<std::string> logs_;
  std::string result_json_;
  uint64_t started_at_ms_ = 0;
  uint64_t finished_at_ms_ = 0;
  bool cancel_requested_ = false;
  bool pausable_ = true;
  std::shared_ptr<JobControl> ctl_;
};

bool bk_persist(const std::string& jobs_dir, const std::shared_ptr<BackupJob>& job) {
  if (!job) return false;
  bk_mkdir_p(jobs_dir);
  const nlohmann::json j = job->to_json(true);
  const std::string path = jobs_dir + "/" + job->id() + ".json";
  static std::mutex tmp_mu;
  static uint64_t seq = 0;
  std::string tmp;
  {
    std::lock_guard<std::mutex> lk(tmp_mu);
    tmp = path + ".tmp." + std::to_string(static_cast<long long>(::getpid())) +
          "." + std::to_string(++seq);
  }
  const std::string data = j.dump(-1, ' ', false,
                                  nlohmann::json::error_handler_t::replace);
  {
    std::ofstream out(tmp.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out.good()) { out.close(); ::unlink(tmp.c_str()); return false; }
  }
  ::chmod(tmp.c_str(), 0600);
  if (::rename(tmp.c_str(), path.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

void bk_prune_jobs(const std::string& jobs_dir, size_t max_keep) {
  DIR* d = opendir(jobs_dir.c_str());
  if (!d) return;
  struct Ent { std::string path; long long mtime; };
  std::vector<Ent> ents;
  struct dirent* e;
  while ((e = readdir(d)) != nullptr) {
    std::string name = e->d_name;
    if (name.size() < 6 ||
        name.compare(name.size() - 5, 5, ".json") != 0)
      continue;
    const std::string p = jobs_dir + "/" + name;
    struct stat st;
    if (::stat(p.c_str(), &st) != 0) continue;
    Ent en;
    en.path = p;
    en.mtime = static_cast<long long>(st.st_mtime);
    ents.push_back(en);
  }
  closedir(d);
  if (ents.size() <= max_keep) return;
  std::sort(ents.begin(), ents.end(), [](const Ent& a, const Ent& b) {
    return a.mtime > b.mtime;
  });
  for (size_t i = max_keep; i < ents.size(); ++i)
    ::unlink(ents[i].path.c_str());
}

std::function<void(const TaskProgress&)> bk_progress_cb(
    const std::shared_ptr<BackupJob>& job, const std::string& jobs_dir) {
  struct State {
    uint64_t last_save = 0;
    std::string last_message;
  };
  std::shared_ptr<State> st = std::make_shared<State>();
  return [job, jobs_dir, st](const TaskProgress& p) {
    job->set_progress(p);
    if (!p.message.empty() && p.message != st->last_message) {
      st->last_message = p.message;
      job->add_log(p.message);
    }
    const uint64_t now = tf_steady_ms();
    if (now - st->last_save >= 200) {
      st->last_save = now;
      bk_persist(jobs_dir, job);
    }
  };
}

struct BackupJobRequest {
  std::string kind;  // uvb / native / both / sql / compress
  DbKind dbkind = DbKind::MySQL;
  ConnectionSpec spec;
  std::string connection_id;
  std::string connection_name;
  std::string schema;
  std::string scope;
  bool include_data = true;
  bool include_schema = true;
  bool include_routines = true;
  size_t max_rows_per_table = 0;
  std::vector<std::string> tables;
  std::string uvb_path;
  std::string native_path;
  std::string sql_path;
  std::string extra_opts;
  std::string dump_tool;
  std::string native_format;
  bool do_mask = false;
  MaskRuntime mask_rt;
  std::string input_path;
  std::string zip_path;
};

NativeFormat bk_parse_native_format(const std::string& s) {
  if (s == "pg_custom") return NativeFormat::PgCustom;
  if (s == "mssql_bak") return NativeFormat::SqlServerBak;
  if (s == "mongo_archive") return NativeFormat::MongoArchive;
  if (s == "mongo_dir") return NativeFormat::MongoDir;
  if (s == "sqlite_file") return NativeFormat::SqliteFile;
  return NativeFormat::SqlDump;
}

}  // namespace

namespace {
std::string cc_normalize_sqlite_path(std::string p) {
  size_t a = 0, b = p.size();
  while (a < b && std::isspace(static_cast<unsigned char>(p[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(p[b - 1]))) --b;
  p = p.substr(a, b - a);
  if (p.empty()) return p;
  if (p == "~" || p.rfind("~/", 0) == 0) {
    const char* home = std::getenv("HOME");
    if (home && *home) p = std::string(home) + (p == "~" ? "" : p.substr(1));
  }
  if (!p.empty() && (p.back() == '/' || uvcat::fs::is_directory(p))) {
    if (p.back() != '/') p.push_back('/');
    p += "local.db";
  }
  return p;
}
bool cc_prepare_sqlite_file(const std::string& p, std::string* err) {
  if (p.empty()) { if (err) *err = "SQLite 数据库文件路径不能为空"; return false; }
  if (uvcat::fs::is_directory(p)) {
    if (err) *err = "SQLite 路径是目录而不是数据库文件：" + p;
    return false;
  }
  const size_t cut = p.find_last_of('/');
  if (cut != std::string::npos && cut > 0) {
    const std::string parent = p.substr(0, cut);
    if (!uvcat::fs::create_directories(parent)) {
      if (err) *err = "创建 SQLite 目录失败（" + std::string(std::strerror(errno)) + "）：" + parent;
      return false;
    }
  }
  const int fd = ::open(p.c_str(), O_RDWR | O_CREAT, 0600);
  if (fd < 0) {
    if (err) *err = "创建 SQLite 数据库文件失败（" + std::string(std::strerror(errno)) + "）：" + p;
    return false;
  }
  ::close(fd);
  return true;
}
}  // namespace

class UvcatServer::Impl {
  friend class UvcatServer;

 public:
  explicit Impl(const AppConfig& cfg)
      : cfg_(cfg),
        task_runs_(cfg.data_dir, cfg.task_history_size),
        schedule_(app_.loop(), cfg.data_dir,
                  [this](std::function<void()> fn) {
                    app_.post(std::move(fn));
                  },
                  &task_runs_),
        connections_(cfg.data_dir),
        favorites_(cfg.data_dir),
        snippets_(cfg.data_dir),
        profiles_(cfg.data_dir),
        templates_(cfg.data_dir),
        security_(cfg.data_dir),
        server_settings_(cfg.data_dir),
        api_keys_(cfg.data_dir),
        approvals_(cfg.data_dir),
        audit_(cfg.data_dir),
        logs_(cfg.data_dir),
        skills_(cfg.data_dir),
        bi_(cfg.data_dir),
        models_(cfg.data_dir),
        history_(cfg.data_dir, cfg.history_size),
        transfer_templates_(cfg.data_dir) {
    std::string terr;
    if (!transfer_templates_.load(&terr) && !terr.empty())
      std::fprintf(stderr, "uvcat: %s\n", terr.c_str());
    std::string serr;
    if (!server_settings_.load(&serr) && !serr.empty())
      std::fprintf(stderr, "uvcat: server_settings.json: %s\n", serr.c_str());
  }

  /// 析构前先把在途的定时任务等完 —— 调度 worker 跑完 execute() 要回
  /// finish() 访问 ScheduleService / TaskHistory；`~Impl` 按成员声明逆序
  /// 析构，`schedule_` 先于 `task_runs_` 析构，但 worker 是异步的，所以这里
  /// 显式停 loop、join，再 wait_idle，确保成员销毁时没有 worker 还在用它们。
  ~Impl() {
    schedule_.request_stop();
    app_.stop();
    app_.join();
    schedule_.wait_idle();
  }

  struct AuthInfo {
    std::string username;
    std::string role;
    std::vector<std::string> permissions;
    bool authenticated = false;
    bool auth_required = false;
    bool is_api_key = false;
    bool invalid_token = false;
    std::string api_key_name;
    std::vector<std::string> allowed_connections;
    std::vector<std::string> allowed_schemas;
  };

  static std::string lower_str(std::string s) {
    for (size_t i = 0; i < s.size(); ++i)
      if (s[i] >= 'A' && s[i] <= 'Z') s[i] = static_cast<char>(s[i] - 'A' + 'a');
    return s;
  }
  static std::string trim_ws2(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
  }

  AuthInfo auth_for(const uvcpp_web_request& req) const {
    AuthInfo a;
    // 登录页/令牌始终生效；auth_enabled 仅作为兼容配置保留，不再绕过登录
    a.auth_required = true;
    std::string token;
    std::string h = req.header("authorization");
    if (!h.empty()) {
      const std::string lh = lower_str(h);
      if (lh.size() > 7 && lh.compare(0, 7, "bearer ") == 0)
        token = trim_ws2(h.substr(7));
      else
        token = trim_ws2(h);
    }
    if (token.empty()) token = trim_ws2(req.header("x-uvcat-token"));
    if (token.empty()) token = trim_ws2(req.header("x-api-key"));
    if (!token.empty()) {
      UvcatUser u;
      if (security_.find_by_token(token, &u)) {
        a.username = u.username;
        a.role = u.role;
        a.permissions = security_.effective_permissions(u);
        a.authenticated = true;
        return a;
      }
      ApiKey k;
      if (api_keys_.find_by_secret(token, &k) && k.enabled) {
        const long long nowms = static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        if (k.expires_at_ms == 0 || nowms < k.expires_at_ms) {
          a.username = "apikey:" + k.name;
          a.role = "api_key";
          a.permissions = k.permissions;
          a.authenticated = true;
          a.is_api_key = true;
          a.api_key_name = k.name;
          a.allowed_connections = k.allowed_connections;
          a.allowed_schemas = k.allowed_schemas;
          return a;
        }
      }
    }
    if (!token.empty()) {
      const SecurityConfig cfg = security_.config();
      {
        std::lock_guard<std::mutex> lk(local_login_tokens_mu_);
        if (local_login_tokens_.count(token)) {
          if (cfg.local_login_enabled) {
            a.username = "local";
            a.role = "admin";
            a.permissions = SecurityStore::default_permissions("admin");
            a.authenticated = true;
            return a;
          }
          a.invalid_token = true;
          return a;
        }
      }
      a.invalid_token = true;
      return a;
    }
    return a;
  }

  static std::string strip_ws_lower(std::string s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    s = s.substr(b, e - b);
    for (size_t i = 0; i < s.size(); ++i)
      if (s[i] >= 'A' && s[i] <= 'Z') s[i] = static_cast<char>(s[i] - 'A' + 'a');
    return s;
  }

  static bool is_loopback_ip(std::string ip) {
    ip = strip_ws_lower(ip);
    if (!ip.empty() && ip.front() == '[' && ip.back() == ']')
      ip = ip.substr(1, ip.size() - 2);
    const size_t zone = ip.find('%');
    if (zone != std::string::npos) ip = ip.substr(0, zone);
    if (ip == "localhost" || ip == "::1" || ip == "127.0.0.1" ||
        ip == "::ffff:127.0.0.1" || ip == "0:0:0:0:0:0:0:1") return true;
    return false;
  }

  /// 真实对端地址是否为本机回环（不读取 X-Forwarded-For 等可伪造头）
  static bool is_local_request(const uvcpp_web_request& req) {
    return is_loopback_ip(req.peer_ip());
  }

  bool perms_have_security_manage(const std::vector<std::string>& perms) const {
    for (size_t i = 0; i < perms.size(); ++i)
      if (perms[i] == "security:manage") return true;
    return false;
  }

  bool user_is_admin_capable(const UvcatUser& u) const {
    if (!u.enabled) return false;
    if (u.role == "admin") return true;
    return perms_have_security_manage(security_.effective_permissions(u));
  }

  bool has_enabled_admin_capable() const {
    const std::vector<UvcatUser> users = security_.list_users();
    for (size_t i = 0; i < users.size(); ++i)
      if (user_is_admin_capable(users[i])) return true;
    return false;
  }

  /// 用候选用户替换同名用户（replacement 为空表示删除）后是否仍有启用管理员
  bool has_admin_capable_after_user(const std::string& username,
                                    const UvcatUser* replacement) const {
    const std::vector<UvcatUser> users = security_.list_users();
    for (size_t i = 0; i < users.size(); ++i) {
      if (users[i].username == username) continue;
      if (user_is_admin_capable(users[i])) return true;
    }
    if (replacement && replacement->username == username &&
        user_is_admin_capable(*replacement))
      return true;
    return false;
  }

  /// 按候选角色权限（不落盘）模拟：是否仍有启用管理员
  bool has_admin_capable_after_role(const std::string& role_name,
                                    const std::vector<std::string>& role_perms) const {
    const std::vector<UvcatUser> users = security_.list_users();
    for (size_t i = 0; i < users.size(); ++i) {
      const UvcatUser& u = users[i];
      if (!u.enabled) continue;
      if (u.role == "admin") return true;
      std::vector<std::string> perms;
      if (u.custom_permissions) perms = u.permissions;
      else if (u.role == role_name) perms = role_perms;
      else perms = security_.effective_permissions(u);
      if (perms_have_security_manage(perms)) return true;
    }
    return false;
  }

  static const char* kLockoutMsg() {
    return "关闭本地 local 登录前，请先添加至少一个启用且具有管理权限（如 admin/security:manage）的用户";
  }

  static bool auth_has_perm(const AuthInfo& a, const char* perm) {
    if (!a.authenticated) return false;
    if (a.role == "admin") return true;
    if (a.role == "masked") {
      const std::string p(perm);
      if (p == "data:real" || p == "data:edit" || p.rfind("ddl:", 0) == 0)
        return false;
    }
    for (size_t i = 0; i < a.permissions.size(); ++i)
      if (a.permissions[i] == perm) return true;
    return false;
  }

  static bool sql_is_read_only(const std::string& sql) {
    // 去注释/字符串后按 ; 切语句，检查首关键词 + 全语句禁用写关键词
    std::vector<std::string> words;
    std::vector<std::string> stmts;
    std::string cur;
    size_t i = 0;
    const size_t n = sql.size();
    while (i < n) {
      const char c = sql[i];
      if (c == '\'' || c == '"' || c == '`') {
        const char q = c; ++i;
        while (i < n) {
          if (sql[i] == '\\' && i + 1 < n) { i += 2; continue; }
          if (sql[i] == q) {
            if (i + 1 < n && sql[i + 1] == q) { i += 2; continue; }
            ++i; break;
          }
          ++i;
        }
        cur.push_back(' ');
        continue;
      }
      if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
        while (i < n && sql[i] != '\n') ++i;
        continue;
      }
      if (c == '#') {
        while (i < n && sql[i] != '\n') ++i;
        continue;
      }
      if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
        // MySQL 可执行注释 /*! ... */：不能当普通注释跳过，按不可判定为只读处理
        if (i + 2 < n && sql[i + 2] == '!') return false;
        i += 2;
        while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
        i = (i + 1 < n) ? i + 2 : n;
        continue;
      }
      if (c == ';') { stmts.push_back(cur); cur.clear(); ++i; continue; }
      if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$') {
        size_t j = i;
        while (j < n && (std::isalnum(static_cast<unsigned char>(sql[j])) ||
                         sql[j] == '_' || sql[j] == '$')) ++j;
        cur += lower_str(sql.substr(i, j - i));
        cur.push_back(' ');
        i = j;
        continue;
      }
      if (c == '[' || c == ']') { cur.push_back(' '); ++i; continue; }
      ++i;
    }
    if (!trim_ws2(cur).empty()) stmts.push_back(cur);
    static const std::set<std::string> allowed_first = {
        "select", "show", "describe", "desc", "explain", "with", "values",
        "table", "pragma"};
    static const std::set<std::string> forbidden = {
        "insert", "update", "delete", "replace", "merge", "upsert", "create",
        "alter", "drop", "truncate", "rename", "grant", "revoke", "call",
        "exec", "execute", "load", "attach", "detach", "vacuum", "reindex",
        "optimize", "repair", "analyze", "set", "begin", "start", "commit",
        "rollback", "savepoint", "release", "lock", "unlock", "into",
        "outfile", "dumpfile", "copy", "handler", "do"};
    bool any = false;
    for (size_t si = 0; si < stmts.size(); ++si) {
      std::istringstream iss(stmts[si]);
      std::string w;
      std::vector<std::string> ws;
      while (iss >> w) ws.push_back(w);
      if (ws.empty()) continue;
      any = true;
      if (!allowed_first.count(ws[0])) return false;
      if (ws[0] == "pragma" && sql.find('=') != std::string::npos) return false;
      for (size_t k = 0; k < ws.size(); ++k)
        if (forbidden.count(ws[k])) return false;
    }
    return any;
  }

  static std::vector<std::string> sql_words(const std::string& sql) {
    std::vector<std::string> words;
    size_t i = 0;
    const size_t n = sql.size();
    while (i < n) {
      const char c = sql[i];
      if (c == '\'' || c == '"' || c == '`') {
        const char q = c; ++i;
        while (i < n) {
          if (sql[i] == '\\' && i + 1 < n) { i += 2; continue; }
          if (sql[i] == q) {
            if (i + 1 < n && sql[i + 1] == q) { i += 2; continue; }
            ++i; break;
          }
          ++i;
        }
        continue;
      }
      if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
        while (i < n && sql[i] != '\n') ++i;
        continue;
      }
      if (c == '#') { while (i < n && sql[i] != '\n') ++i; continue; }
      if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
        if (i + 2 < n && sql[i + 2] == '!') {
          // MySQL 可执行注释 /*!50000 ... */：内容按 SQL 词法继续解析，防止跳过 DDL 关键字
          i += 3;
          while (i < n && std::isdigit(static_cast<unsigned char>(sql[i]))) ++i;
          continue;
        }
        i += 2;
        while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
        i = (i + 1 < n) ? i + 2 : n;
        continue;
      }
      if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$') {
        size_t j = i;
        while (j < n && (std::isalnum(static_cast<unsigned char>(sql[j])) ||
                         sql[j] == '_' || sql[j] == '$')) ++j;
        words.push_back(lower_str(sql.substr(i, j - i)));
        i = j;
        continue;
      }
      ++i;
    }
    return words;
  }

  /// 非只读 SQL 的权限检查：DML→data:edit，DDL→ddl:*；返回 false 时填 code/msg
  static bool sql_permissions_ok(const AuthInfo& a, const std::string& sql,
                                 std::string* code, std::string* msg) {
    if (sql_is_read_only(sql)) return true;
    const std::vector<std::string> words = sql_words(sql);
    bool need_edit = false, need_create = false, need_alter = false;
    bool need_drop = false, need_maint = false, need_admin = false;
    bool recognized = false;
    for (size_t i = 0; i < words.size(); ++i) {
      const std::string& w = words[i];
      if (w == "insert" || w == "update" || w == "delete" || w == "replace" ||
          w == "merge" || w == "upsert") { need_edit = true; recognized = true; }
      if (w == "create") { need_create = true; recognized = true; }
      if (w == "alter") { need_alter = true; recognized = true; }
      if (w == "grant" || w == "revoke") { need_admin = true; recognized = true; }
      if (w == "drop" || w == "truncate" || w == "rename") { need_drop = true; recognized = true; }
      if (w == "analyze" || w == "optimize" || w == "vacuum" ||
          w == "reindex" || w == "repair") { need_maint = true; recognized = true; }
      if (w == "call" || w == "exec" || w == "execute") {
        need_edit = true; need_alter = true; recognized = true;
      }
      if (w == "use") recognized = true;
    }
    if (!recognized) {
      // SET / LOAD DATA / LOCK / HANDLER / DO / INTO OUTFILE 等未归类语句：仅管理员可执行
      need_admin = true;
    }
    if (need_edit && !auth_has_perm(a, "data:edit")) {
      if (code) *code = "read_only";
      if (msg) *msg = "当前用户没有 data:edit 权限，只允许执行只读查询";
      return false;
    }
    if (need_admin && !auth_has_perm(a, "security:manage")) {
      if (code) *code = "forbidden";
      if (msg) *msg = "该 SQL 语句需要 security:manage 权限";
      return false;
    }
    struct Req { bool on; const char* perm; };
    const Req reqs[] = {{need_create, "ddl:create"},
                        {need_alter, "ddl:alter"},
                        {need_drop, "ddl:drop"},
                        {need_maint, "ddl:maintenance"}};
    for (size_t i = 0; i < sizeof(reqs) / sizeof(reqs[0]); ++i) {
      if (reqs[i].on && !auth_has_perm(a, reqs[i].perm)) {
        if (code) *code = "forbidden";
        if (msg) *msg = std::string("当前用户没有 ") + reqs[i].perm + " 权限";
        return false;
      }
    }
    return true;
  }

  static bool masked_path_allowed(const std::string& path,
                                  uvcpp::http_method method) {
    const bool is_get = (method == uvcpp::http_method::HTTP_GET ||
                         method == uvcpp::http_method::HTTP_HEAD);
    if (path == "/api/health" || path == "/api/backends" ||
        path == "/api/security/status" || path == "/api/privacy" ||
        path == "/api/mask/templates" || path == "/api/connections" ||
        path == "/api/search" || path == "/api/complete" ||
        path == "/api/quick_search")
      return is_get;
    if (path.rfind("/api/meta/", 0) == 0) return is_get;
    if (path == "/api/ping" || path == "/api/connect" || path == "/api/disconnect" ||
        path == "/api/connections/open" || path == "/api/terminal/exec" ||
        path == "/api/query" || path == "/api/query/page" ||
        path == "/api/query/build" || path == "/api/export" ||
        path == "/api/export/xlsx" || path == "/api/backup/dump_sql" ||
        path == "/api/backup/uvb/write" || path == "/api/backup/nb3/write" ||
        path == "/api/backup/schema" || path == "/api/format/sql" ||
        path == "/api/dictionary")
      return true;
    return false;
  }

  static bool path_requires_edit(const std::string& p) {
    static const char* prefixes[] = {
        "/api/edit/",
        "/api/import/", "/api/sync/", "/api/transfer", "/api/tx/",
        "/api/user/alter", "/api/admin/kill_process",
        "/api/redis/key/write", "/api/mongo/insert", "/api/mongo/update",
        "/api/mongo/delete", "/api/mongo/collection", "/api/mongo/index",
        "/api/mask/table", "/api/mask/transfer", "/api/mask/database",
        "/api/backup/restore", "/api/backup/native", "/api/backup/delete",
        "/api/backup/uvb/restore", "/api/backup/job/start",
        "/api/backup/job/pause", "/api/backup/job/resume",
        "/api/backup/job/stop", "/api/backup/compress",
        "/api/routine/execute", "/api/redis/publish",
        "/api/schedule/add", "/api/schedule/remove", "/api/schedule/enable",
        "/api/schedule/run_now", nullptr};
    for (int i = 0; prefixes[i]; ++i)
      if (p.rfind(prefixes[i], 0) == 0) return true;
    return false;
  }

  bool resolve_mask_runtime(const AuthInfo& auth,
                            const std::string& requested_template,
                            bool request_masked, bool apply_global_privacy,
                            MaskRuntime* rt, std::string* tname,
                            bool* should_mask, std::string* code,
                            std::string* err) const {
    const SecurityConfig cfg = security_.config();
    const bool no_real_perm =
        auth.authenticated && !auth_has_perm(auth, "data:real");
    const bool forced = no_real_perm ||
                        (apply_global_privacy && cfg.privacy_mode);
    const bool want = forced || request_masked || !requested_template.empty();
    if (should_mask) *should_mask = want;
    if (!want) return true;
    const std::string name =
        !requested_template.empty() ? requested_template : cfg.active_template;
    if (name.empty()) {
      if (code) *code = "no_mask_template";
      if (err) *err = "未配置脱敏模板（请先扫描生成模板并启用隐私模式）";
      return false;
    }
    nlohmann::json spec;
    if (!templates_.get(name, &spec)) {
      if (code) *code = "template_not_found";
      if (err) *err = "脱敏模板不存在: " + name;
      return false;
    }
    std::string lerr;
    if (!rt->load(spec, &lerr)) {
      if (code) *code = "template_invalid";
      if (err) *err = "脱敏模板无效: " + lerr;
      return false;
    }
    if (tname) *tname = name;
    return true;
  }

  static GuardConfig guard_config_of(const SecurityConfig& c) {
    GuardConfig g;
    g.enabled = c.guard_enabled;
    g.block_drop_database = c.guard_block_drop_database;
    g.block_delete_without_where = c.guard_block_delete_without_where;
    g.block_update_without_where = c.guard_block_update_without_where;
    g.block_truncate = c.guard_block_truncate;
    g.block_system_settings = c.guard_block_system_settings;
    return g;
  }

  bool api_key_conn_allowed(const AuthInfo& a, const std::string& cid) {
    if (!a.is_api_key) return true;
    if (a.allowed_connections.empty()) return true;
    const std::string saved = sessions_.saved_name_of(cid);
    for (size_t i = 0; i < a.allowed_connections.size(); ++i) {
      if (a.allowed_connections[i] == cid ||
          (!saved.empty() && a.allowed_connections[i] == saved))
        return true;
    }
    return false;
  }
  bool api_key_schema_allowed(const AuthInfo& a, const std::string& schema) const {
    if (!a.is_api_key) return true;
    if (a.allowed_schemas.empty() || schema.empty()) return true;
    for (size_t i = 0; i < a.allowed_schemas.size(); ++i)
      if (a.allowed_schemas[i] == schema) return true;
    return false;
  }
  /// 提取 SQL 中引用的 Schema/数据库限定名（FROM/JOIN/UPDATE/INTO/TABLE/USE/
  /// 限定函数调用等），用于 API Key 的 allowed_schemas 精细范围校验。
  /// 返回空串表示无越界；否则返回第一个越界的 Schema 名。
  static std::string sql_schema_violation(const AuthInfo& a,
                                          const std::string& sql) {
    if (!a.is_api_key || a.allowed_schemas.empty() || sql.empty())
      return std::string();
    struct Tok { bool word; std::string s; };
    std::vector<Tok> t;
    auto low = [](const std::string& x) {
      std::string o = x;
      for (auto& ch : o) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      return o;
    };
    auto allowed = [&](const std::string& x) {
      const std::string lx = low(x);
      for (const auto& v : a.allowed_schemas)
        if (low(v) == lx) return true;
      return false;
    };
    const size_t n = sql.size();
    size_t i = 0;
    while (i < n) {
      const char c = sql[i];
      if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
      if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
        while (i < n && sql[i] != '\n') ++i;
        continue;
      }
      if (c == '#') { while (i < n && sql[i] != '\n') ++i; continue; }
      if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
        if (i + 2 < n && sql[i + 2] == '!') {
          i += 3;
          while (i < n && std::isdigit(static_cast<unsigned char>(sql[i]))) ++i;
          continue;
        }
        i += 2;
        while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
        i = (i + 1 < n) ? i + 2 : n;
        continue;
      }
      if (c == '\'') {
        ++i;
        while (i < n) {
          if (sql[i] == '\\' && i + 1 < n) { i += 2; continue; }
          if (sql[i] == '\'') {
            if (i + 1 < n && sql[i + 1] == '\'') { i += 2; continue; }
            ++i; break;
          }
          ++i;
        }
        continue;
      }
      auto read_quoted = [&](char open, char close, bool double_escape) -> bool {
        if (sql[i] != open) return false;
        ++i; std::string v;
        while (i < n) {
          if (sql[i] == close) {
            if (double_escape && i + 1 < n && sql[i + 1] == close) {
              v.push_back(close); i += 2; continue;
            }
            ++i; break;
          }
          v.push_back(sql[i++]);
        }
        t.push_back({true, low(v)});
        return true;
      };
      if (c == '`') { read_quoted('`', '`', true); continue; }
      if (c == '"') { read_quoted('"', '"', true); continue; }
      if (c == '[') { read_quoted('[', ']', false); continue; }
      if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$') {
        size_t j = i;
        while (j < n && (std::isalnum(static_cast<unsigned char>(sql[j])) ||
                         sql[j] == '_' || sql[j] == '$')) ++j;
        t.push_back({true, low(sql.substr(i, j - i))});
        i = j; continue;
      }
      t.push_back({false, std::string(1, c)});
      ++i;
    }
    const size_t nt = t.size();
    auto is_stop = [](const std::string& w) {
      static const std::set<std::string> st = {
          "where", "group", "order", "having", "limit", "union", "except",
          "intersect", "join", "inner", "left", "right", "full", "cross",
          "natural", "straight_join", "on", "using", "set", "values",
          "returning", "window", "for", "lock", "offset", "fetch", "option",
          "procedure", "into", "select", "update", "delete", "insert",
          "replace", "from"};
      return st.count(w) > 0;
    };
    auto skip_parens = [&](size_t& k) {
      if (k >= nt || t[k].word || t[k].s != "(") return;
      int depth = 1; ++k;
      while (k < nt && depth > 0) {
        if (!t[k].word && t[k].s == "(") ++depth;
        else if (!t[k].word && t[k].s == ")") --depth;
        ++k;
      }
    };
    std::string bad;
    // 解析一个表/对象引用（可带 a.b 或 a.b.c）；越界时写入 bad
    auto consume_ref = [&](size_t& k, bool* has) {
      *has = false;
      if (k >= nt || !t[k].word || is_stop(t[k].s)) return;
      std::vector<std::string> q;
      q.push_back(t[k].s); ++k; *has = true;
      while (k + 1 < nt && !t[k].word && t[k].s == "." && t[k + 1].word) {
        q.push_back(t[k + 1].s); k += 2;
      }
      if (q.size() >= 2) {
        for (size_t z = 0; z + 1 < q.size(); ++z) {
          if (!allowed(q[z])) { if (bad.empty()) bad = q[z]; break; }
        }
      }
    };
    auto scan_ref_list = [&](size_t k, bool allow_comma) {
      while (k < nt && bad.empty()) {
        while (k < nt && t[k].word &&
               (t[k].s == "lateral" || t[k].s == "only" ||
                t[k].s == "if" || t[k].s == "not" || t[k].s == "exists" ||
                t[k].s == "temporary" || t[k].s == "temp" ||
                t[k].s == "unlogged" || t[k].s == "global" ||
                t[k].s == "local")) ++k;
        if (k >= nt) break;
        if (!t[k].word && t[k].s == "(") {
          skip_parens(k);
        } else {
          bool has = false;
          consume_ref(k, &has);
          if (!has) break;
        }
        if (!allow_comma) break;
        bool next = false;
        while (k < nt) {
          if (!t[k].word) {
            if (t[k].s == ",") { ++k; next = true; break; }
            if (t[k].s == "(") { skip_parens(k); continue; }
            break;
          }
          if (is_stop(t[k].s)) break;
          ++k;
        }
        if (!next) break;
      }
    };
    bool stmt_start = true;
    int ignore_depth = 0;
    std::vector<bool> paren_ignore;
    for (size_t idx = 0; idx < nt; ++idx) {
      if (!t[idx].word) {
        const std::string& pc = t[idx].s;
        if (pc == ";") { stmt_start = true; continue; }
        if (pc == "(") {
          bool ign = false;
          if (idx > 0 && t[idx - 1].word) {
            const std::string& pw = t[idx - 1].s;
            if (pw == "extract" || pw == "trim" || pw == "substring" ||
                pw == "substr" || pw == "position" || pw == "overlay")
              ign = true;
          }
          paren_ignore.push_back(ign);
          if (ign) ++ignore_depth;
        } else if (pc == ")") {
          if (!paren_ignore.empty()) {
            if (paren_ignore.back()) --ignore_depth;
            paren_ignore.pop_back();
          }
        }
        stmt_start = false;
        continue;
      }
      const std::string& w = t[idx].s;
      // 限定函数调用 schema.func(...)
      if (idx + 3 < nt && !t[idx + 1].word && t[idx + 1].s == "." &&
          t[idx + 2].word && !t[idx + 3].word && t[idx + 3].s == "(") {
        if (!allowed(w) && bad.empty()) bad = w;
      }
      if (w == "call" || w == "exec" || w == "execute") {
        if (bad.empty()) bad = "<dynamic-sql>";
        stmt_start = false; continue;
      }
      if (w == "from" || w == "join") {
        if (w == "from" && ignore_depth > 0) { stmt_start = false; continue; }
        scan_ref_list(idx + 1, w == "from");
        stmt_start = false; continue;
      }
      if (w == "update" || w == "into" || w == "table" || w == "truncate") {
        size_t k = idx + 1;
        if (w == "truncate" && k < nt && t[k].word && t[k].s == "table") ++k;
        scan_ref_list(k, w == "update" || w == "table");
        stmt_start = false; continue;
      }
      if (w == "insert" || w == "replace") {
        size_t k = idx + 1;
        while (k < nt && t[k].word &&
               (t[k].s == "low_priority" || t[k].s == "delayed" ||
                t[k].s == "high_priority" || t[k].s == "ignore" ||
                t[k].s == "into")) ++k;
        scan_ref_list(k, false);
        stmt_start = false; continue;
      }
      if (w == "delete") {
        size_t k = idx + 1;
        while (k < nt && t[k].word &&
               (t[k].s == "low_priority" || t[k].s == "quick" ||
                t[k].s == "ignore")) ++k;
        if (!(k < nt && t[k].word && t[k].s == "from")) scan_ref_list(k, true);
        stmt_start = false; continue;
      }
      if (w == "use" || w == "database" || w == "schema") {
        bool eligible = false;
        if (w == "use") {
          // 排除 MySQL 索引提示 USE INDEX / USE KEY 及列名为 use 的情况
          eligible = true;
        } else if (idx == 0) {
          eligible = true;
        } else if (idx > 0 && t[idx - 1].word) {
          static const std::set<std::string> obj_kw = {
              "create", "drop", "alter", "show", "refresh", "analyze",
              "optimize", "repair", "check", "truncate"};
          eligible = obj_kw.count(t[idx - 1].s) > 0;
        }
        if (eligible && idx + 1 < nt && t[idx + 1].word &&
            !is_stop(t[idx + 1].s) && t[idx + 1].s != "function" &&
            t[idx + 1].s != "table" && t[idx + 1].s != "name" &&
            t[idx + 1].s != "index" && t[idx + 1].s != "key") {
          const std::string& nm = t[idx + 1].s;
          // DATABASE()/SCHEMA() 函数：word 后紧跟 '('，这里排除
          if (!(idx + 2 < nt && !t[idx + 2].word && t[idx + 2].s == "(")) {
            if (!allowed(nm) && bad.empty()) bad = nm;
          }
        }
        stmt_start = false; continue;
      }
      if (w == "view" || w == "function" || w == "procedure" ||
          w == "event" || w == "index" || w == "trigger") {
        size_t k = idx + 1;
        while (k < nt && t[k].word &&
               (t[k].s == "if" || t[k].s == "not" || t[k].s == "exists" ||
                t[k].s == "or" || t[k].s == "replace" || t[k].s == "concurrently" ||
                t[k].s == "unique" || t[k].s == "fulltext" || t[k].s == "spatial"))
          ++k;
        scan_ref_list(k, false);
        if ((w == "index" || w == "trigger") && bad.empty()) {
          // CREATE INDEX idx ON db.t / CREATE TRIGGER trg ... ON db.t
          for (size_t z = idx + 1; z < nt && z < idx + 16; ++z) {
            if (t[z].word && t[z].s == "on") { scan_ref_list(z + 1, false); break; }
            if (t[z].word && (t[z].s == "select" || t[z].s == "begin")) break;
          }
        }
        stmt_start = false; continue;
      }
      if (stmt_start && (w == "desc" || w == "describe")) {
        scan_ref_list(idx + 1, false);
        stmt_start = false; continue;
      }
      stmt_start = false;
    }
    return bad;
  }
  void audit_event(const AuthInfo& a, const std::string& action,
                   const std::string& cid, const std::string& schema,
                   const std::string& sql, bool ok, const std::string& code,
                   const std::string& error, long long elapsed_ms = 0,
                   const std::string& detail = "") {
    AuditEntry e;
    e.actor = a.username.empty() ? std::string("anonymous") : a.username;
    e.actor_type = a.is_api_key ? "api_key"
                                : (a.username == "local" ? "local" : "user");
    e.action = action;
    e.connection_id = cid;
    e.schema = schema;
    e.sql = sql.size() > 4000 ? sql.substr(0, 4000) : sql;
    e.ok = ok;
    e.code = code;
    e.error = error;
    e.elapsed_ms = elapsed_ms;
    e.detail = detail;
    audit_.record(&e);
    const LogSettings ls = logs_.settings();
    const bool sql_action = (action == "query" || action == "query_multi" ||
                             action == "query_page" || action == "mcp_query" ||
                             action == "approval_execute" || action == "audit_replay");
    auto record_log = [&](const char* category, const std::string& log_sql,
                          const std::string& log_detail) {
      LogEntry le;
      le.category = category;
      le.ok = ok;
      le.sql = log_sql;
      le.error = error;
      le.code = code;
      le.elapsed_ms = elapsed_ms;
      le.connection_id = cid;
      le.schema = schema;
      le.actor = e.actor;
      le.action = action;
      le.detail = log_detail;
      le.source = action;
      logs_.record(&le);
    };
    if (sql_action && !sql.empty()) {
      if (ls.sql_enabled) record_log("sql", sql, detail);
      if ((!ok || !error.empty()) && ls.error_enabled) record_log("error", sql, detail);
    } else if ((!ok || !error.empty()) && ls.error_enabled) {
      record_log("error", sql, detail);
    }
  }

  void log_exception_event(const std::string& source, const std::string& message,
                           const std::string& detail = "") {
    if (!logs_.settings().exception_enabled) return;
    LogEntry le;
    le.category = "exception";
    le.ok = false;
    le.actor = "system";
    le.action = "exception";
    le.error = message;
    le.detail = detail;
    le.source = source;
    logs_.record(&le);
  }

  nlohmann::json run_single_sql(DbSession& sess, const std::string& sql,
                                bool* ok, std::string* err) const {
    nlohmann::json j;
    ResultSet rs = sess.query(sql);
    if (!rs.ok) {
      if (ok) *ok = false;
      if (err) *err = sanitize_error(rs.error);
      return j;
    }
    if (ok) *ok = true;
    j["columns"] = nlohmann::json::array();
    for (size_t i = 0; i < rs.columns.size(); ++i) {
      nlohmann::json c;
      c["name"] = rs.columns[i].name;
      c["type"] = rs.columns[i].type;
      if (!rs.columns[i].type_name.empty()) c["type_name"] = rs.columns[i].type_name;
      j["columns"].push_back(std::move(c));
    }
    j["rows"] = nlohmann::json::array();
    for (size_t r = 0; r < rs.rows.size(); ++r) {
      nlohmann::json row = nlohmann::json::array();
      for (size_t c = 0; c < rs.rows[r].size(); ++c) row.push_back(rs.rows[r][c]);
      j["rows"].push_back(std::move(row));
    }
    j["affected_rows"] = rs.affected_rows;
    j["elapsed_ms"] = rs.elapsed_ms;
    return j;
  }

  bool start() {
    app_.set_host(cfg_.bind);
    app_.set_port(cfg_.port);
    app_.set_max_body_size(cfg_.max_body);

    // 访问白名单/黑名单：所有 HTTP 请求（含静态页、登录页、health）在鉴权前统一检查，
    // 只认真实对端 IP（peer_ip），不读取 X-Forwarded-For 等可伪造请求头。
    app_.use([this](uvcpp_web_request& req, uvcpp_web_response& resp,
                    uvcpp_web_next next) {
      const AccessRules rules = server_settings_.get().access;
      const int verdict = access_check(rules, req.peer_ip());
      if (verdict != 0) {
        const std::string code =
            verdict == 1 ? "ip_blacklisted" : "ip_not_allowed";
        const std::string msg =
            verdict == 1 ? "来源 IP 已被禁止访问" : "来源 IP 不在访问白名单中";
        std::string b = "{\"ok\":false,\"code\":\"" + code +
                        "\",\"error\":\"" + json_escape(msg) + "\"}";
        resp.status(403).json_str(b);
        resp.end();
        return;
      }
      next();
    });

    // 认证 / 角色权限 / 脱敏只读中间件（必须在路由注册之前挂上）
    app_.use([this](uvcpp_web_request& req, uvcpp_web_response& resp,
                    uvcpp_web_next next) {
      const std::string path = req.path();
      if (path.rfind("/api/", 0) != 0) { next(); return; }
      AuthInfo a = auth_for(req);
      auto deny = [&resp](int status, const std::string& code,
                          const std::string& msg) {
        std::string b = "{\"ok\":false";
        if (!code.empty()) b += ",\"code\":\"" + json_escape(code) + "\"";
        b += ",\"error\":\"" + json_escape(msg) + "\"}";
        resp.status(status).json_str(b);
        resp.end();
      };
      if (path == "/api/health" || path == "/api/auth/login" ||
          path == "/api/auth/local-login") { next(); return; }
      const bool is_get_or_head =
          req.method() == uvcpp::http_method::HTTP_GET ||
          req.method() == uvcpp::http_method::HTTP_HEAD;
      if (is_get_or_head &&
          (path == "/api/security/status" || path == "/api/auth/me")) {
        next(); return;
      }
      if (!a.authenticated) {
        if (a.invalid_token) {
          deny(401, "unauthorized", "无效的令牌 / API Key");
          return;
        }
        deny(401, "unauthorized", "需要认证令牌（Authorization: Bearer <token>）");
        return;
      }
      if (path == "/api/security/status" || path == "/api/auth/me") { next(); return; }
      if (a.invalid_token) {
        deny(401, "unauthorized", "无效的令牌 / API Key");
        return;
      }
      // 解析请求体里的 connection_id / schema / sql（用于 API Key 范围与危险 SQL 拦截）
      nlohmann::json reqdoc;
      bool has_reqdoc = false;
      if (req.method() == uvcpp::http_method::HTTP_POST) {
        std::string body(req.body_data(), req.body_size());
        if (!body.empty() && body[0] == '{') {
          try { reqdoc = nlohmann::json::parse(body); has_reqdoc = reqdoc.is_object(); }
          catch (...) {}
        }
      }
      std::string req_cid, req_schema, req_sql;
      if (has_reqdoc) {
        if (reqdoc.contains("connection_id") && reqdoc["connection_id"].is_string())
          req_cid = reqdoc["connection_id"].get<std::string>();
        if (reqdoc.contains("schema") && reqdoc["schema"].is_string())
          req_schema = reqdoc["schema"].get<std::string>();
        if (reqdoc.contains("sql") && reqdoc["sql"].is_string())
          req_sql = reqdoc["sql"].get<std::string>();
      }
      if (req_cid.empty()) {
        const std::string* cp = req.query("connection_id");
        if (cp) req_cid = *cp;
      }
      // 打开已保存连接时，用 name 作为连接标识参与 API Key allowed_connections 校验
      if (req_cid.empty() && has_reqdoc && path == "/api/connections/open" &&
          reqdoc.contains("name") && reqdoc["name"].is_string())
        req_cid = reqdoc["name"].get<std::string>();
      if (req_schema.empty()) {
        const std::string* sp = req.query("schema");
        if (sp) req_schema = *sp;
      }
      std::string req_database;
      if (has_reqdoc && reqdoc.contains("database") && reqdoc["database"].is_string())
        req_database = reqdoc["database"].get<std::string>();
      if (req_database.empty()) {
        const std::string* dp = req.query("database");
        if (dp) req_database = *dp;
      }
      if (a.is_api_key) {
        // API Key 仅用于数据/对象操作，禁止连接管理、传输、备份、安全/审计、终端等管理接口
        static const char* key_denied[] = {
            "/api/connections", "/api/connect", "/api/disconnect",
            "/api/transfer", "/api/sync/", "/api/backup/", "/api/import/",
            "/api/schedule", "/api/tasks/", "/api/admin/", "/api/security",
            "/api/api-keys", "/api/auth/", "/api/skills", "/api/audit",
            "/api/logs", "/api/terminal/", "/api/server", nullptr};
        for (int di = 0; key_denied[di]; ++di) {
          // 允许 API Key 在 allowed_connections 范围内打开已保存连接（范围校验见下方）；
          // 注意 /api/connections 同时命中前缀 /api/connect，需整项放行
          if (path == "/api/connections/open") continue;
          if (path.rfind(key_denied[di], 0) == 0) {
            deny(403, "forbidden", "API Key 不允许访问该管理接口");
            return;
          }
        }
        if (path.rfind("/api/approvals", 0) == 0 &&
            path != "/api/approvals/request") {
          deny(403, "forbidden", "API Key 不允许访问审批管理接口");
          return;
        }
        if (!req_cid.empty() && !api_key_conn_allowed(a, req_cid)) {
          audit_event(a, "api_key_denied", req_cid, req_schema, req_sql, false,
                      "api_key_forbidden", "API Key 无权访问该连接");
          deny(403, "api_key_forbidden", "API Key 无权访问该连接");
          return;
        }
        if (!req_schema.empty() && !api_key_schema_allowed(a, req_schema)) {
          deny(403, "api_key_forbidden", "API Key 无权访问该 Schema");
          return;
        }
        if (!req_database.empty() && !api_key_schema_allowed(a, req_database)) {
          deny(403, "api_key_forbidden", "API Key 无权访问该数据库 / Schema");
          return;
        }
        if (!req_cid.empty()) {
          // 无论请求是否显式传 schema/database，实际执行上下文是会话当前库；
          // 受限 Key 必须对该默认 Schema 也有权限，避免用允许的 schema 参数
          // 掩护默认库上的未限定 SQL。
          DbSession* ks = sessions_.get(req_cid);
          if (ks) {
            const std::string def = ks->backend() == "sqlite"
                                        ? std::string("main")
                                        : ks->database_name();
            if (!api_key_schema_allowed(a, def)) {
              deny(403, "api_key_forbidden", "API Key 无权访问该 Schema");
              return;
            }
          }
        }
        if (has_reqdoc && reqdoc.contains("actions") && reqdoc["actions"].is_array()) {
          for (const auto& act : reqdoc["actions"]) {
            if (!act.is_object()) continue;
            if (act.contains("schema") && act["schema"].is_string()) {
              const std::string as = act["schema"].get<std::string>();
              if (!as.empty() && !api_key_schema_allowed(a, as)) {
                deny(403, "api_key_forbidden", "API Key 无权访问该 Schema");
                return;
              }
            }
            if (act.contains("database") && act["database"].is_string()) {
              const std::string ad = act["database"].get<std::string>();
              if (!ad.empty() && !api_key_schema_allowed(a, ad)) {
                deny(403, "api_key_forbidden", "API Key 无权访问该数据库 / Schema");
                return;
              }
            }
          }
        }
      }
      if (path == "/api/terminal/exec") {
        if (!auth_has_perm(a, "terminal.execute")) {
          audit_event(a, "terminal_exec", "", "", "", false, "forbidden",
                      "需要 终端命令窗口（terminal.execute）权限");
          deny(403, "forbidden",
               "需要 终端命令窗口（terminal.execute）权限");
          return;
        }
      }
      const bool masked_view = a.authenticated && !auth_has_perm(a, "data:real");
      if (masked_view) {
        if (!masked_path_allowed(path, req.method())) {
          deny(403, "read_only", "无真实数据权限的脱敏只读角色，禁止该操作");
          return;
        }
      }
      if (path == "/api/query" || path == "/api/query/page" ||
          path == "/api/explain") {
        std::string body(req.body_data(), req.body_size());
        std::string sql;
        try {
          auto j = nlohmann::json::parse(body);
          if (j.is_object() && j.contains("sql") && j["sql"].is_string())
            sql = j["sql"].get<std::string>();
        } catch (...) {}
        if (!sql.empty()) {
          std::string pcode, pmsg;
          if (!sql_permissions_ok(a, sql, &pcode, &pmsg)) {
            deny(403, pcode, pmsg);
            return;
          }
          if (a.is_api_key) {
            const std::string bads = sql_schema_violation(a, sql);
            if (!bads.empty()) {
              deny(403, "api_key_forbidden",
                   bads == "<dynamic-sql>"
                       ? "API Key 限制了可访问 Schema，禁止执行存储过程/动态 SQL"
                       : "API Key 无权访问 Schema: " + bads);
              return;
            }
          }
          const GuardConfig gcfg = guard_config_of(security_.config());
          GuardVerdict gv = analyze_dangerous_sql(sql, gcfg, true);
          if (gv.blocked) {
            audit_event(a, "guard_blocked", req_cid, req_schema, sql, false,
                        "dangerous_sql", gv.reason, 0, gv.rule);
            deny(403, "dangerous_sql", gv.reason + " [" + gv.rule + "]");
            return;
          }
        }
      }
      if (path == "/api/bi/query" && has_reqdoc &&
          reqdoc.contains("chart") && reqdoc["chart"].is_object() &&
          reqdoc["chart"].contains("sql") && reqdoc["chart"]["sql"].is_string()) {
        const std::string bsql = reqdoc["chart"]["sql"].get<std::string>();
        if (!bsql.empty()) {
          std::string pcode, pmsg;
          if (!sql_permissions_ok(a, bsql, &pcode, &pmsg)) {
            deny(403, pcode, pmsg);
            return;
          }
          if (a.is_api_key) {
            const std::string bads = sql_schema_violation(a, bsql);
            if (!bads.empty()) {
              deny(403, "api_key_forbidden",
                   bads == "<dynamic-sql>"
                       ? "API Key 限制了可访问 Schema，禁止执行存储过程/动态 SQL"
                       : "API Key 无权访问 Schema: " + bads);
              return;
            }
          }
        }
      }
      if (path == "/api/mongo/aggregate" && has_reqdoc &&
          !auth_has_perm(a, "data:edit")) {
        std::function<bool(const nlohmann::json&)> has_write_stage =
            [&has_write_stage](const nlohmann::json& v) -> bool {
          if (v.is_object()) {
            for (auto it = v.begin(); it != v.end(); ++it) {
              if (it.key() == "$out" || it.key() == "$merge") return true;
              if (has_write_stage(it.value())) return true;
            }
          } else if (v.is_array()) {
            for (const auto& x : v) if (has_write_stage(x)) return true;
          }
          return false;
        };
        if (has_write_stage(reqdoc)) {
          deny(403, "read_only", "聚合写入（$out / $merge）需要 data:edit 权限");
          return;
        }
      }
      // DDL 权限（独立于 data:edit，可按用户配置）
      auto require_perm = [&](const char* perm) -> bool {
        if (auth_has_perm(a, perm)) return true;
        deny(403, "forbidden", std::string("需要 ") + perm + " 权限");
        return false;
      };
      if (path.rfind("/api/create/", 0) == 0) {
        if (!require_perm("ddl:create")) return;
      } else if (path.rfind("/api/alter/", 0) == 0) {
        if (!require_perm("ddl:alter")) return;
      } else if (path == "/api/object/op") {
        std::string body(req.body_data(), req.body_size());
        std::string op = json_get(body, "op");
        if (op == "drop" || op == "truncate") {
          if (!require_perm("ddl:drop")) return;
        } else {
          if (!require_perm("ddl:alter")) return;
        }
      } else if (path == "/api/maintenance") {
        if (!require_perm("ddl:maintenance")) return;
      } else if (path == "/api/backup/restore") {
        if (!require_perm("ddl:create")) return;
      } else if (path == "/api/backup/uvb/restore") {
        if (!require_perm("ddl:create")) return;
        if (!require_perm("ddl:drop")) return;
      } else if (path == "/api/sync/structure" || path == "/api/transfer" ||
                 path == "/api/transfer/apply" || path == "/api/transfer/resume" ||
                 path == "/api/sync/smart") {
        if (!require_perm("ddl:create")) return;
        if (!require_perm("ddl:alter")) return;
      }
      if (path == "/api/object/op" || path == "/api/admin/set_variable") {
        const GuardConfig gcfg = guard_config_of(security_.config());
        GuardVerdict gv;
        if (path == "/api/object/op")
          gv = analyze_dangerous_op(json_get(std::string(req.body_data(), req.body_size()), "op"),
                                    json_get(std::string(req.body_data(), req.body_size()), "kind"),
                                    gcfg, true);
        else if (gcfg.enabled && gcfg.block_system_settings) {
          gv.blocked = true; gv.rule = "system_settings";
          gv.reason = "禁止修改数据库系统设置/全局参数";
        }
        if (gv.blocked) {
          audit_event(a, "guard_blocked", req_cid, req_schema, req_sql, false,
                      "dangerous_sql", gv.reason, 0, gv.rule);
          deny(403, "dangerous_sql", gv.reason + " [" + gv.rule + "]");
          return;
        }
      }
      // 角色权限：管理类接口
      if (path.rfind("/api/security/", 0) == 0 &&
          path != "/api/security/password" &&
          !auth_has_perm(a, "security:manage")) {
        deny(403, "forbidden", "需要 security:manage 权限");
        return;
      }
      if (path.rfind("/api/server/", 0) == 0 &&
          !auth_has_perm(a, "security:manage")) {
        deny(403, "forbidden", "需要 security:manage 权限");
        return;
      }
      if (path.rfind("/api/mask/templates", 0) == 0) {
        const bool write = req.method() != uvcpp::http_method::HTTP_GET &&
                           req.method() != uvcpp::http_method::HTTP_HEAD;
        const bool act = path.find("/scan") != std::string::npos ||
                         path.find("/activate") != std::string::npos ||
                         path.find("/delete") != std::string::npos;
        if ((write || act) && !auth_has_perm(a, "mask:manage") &&
            !auth_has_perm(a, "security:manage")) {
          deny(403, "forbidden", "需要 mask:manage 权限");
          return;
        }
      }
      if (path == "/api/privacy" &&
          req.method() != uvcpp::http_method::HTTP_GET &&
          req.method() != uvcpp::http_method::HTTP_HEAD &&
          !auth_has_perm(a, "mask:manage") &&
          !auth_has_perm(a, "security:manage")) {
        deny(403, "forbidden", "需要 mask:manage 权限");
        return;
      }
      if (path.rfind("/api/api-keys", 0) == 0) {
        if (!require_perm("security:manage")) return;
      }
      if (path == "/api/approvals/request") {
        if (!require_perm("approval:request")) return;
      } else if (path.rfind("/api/approvals", 0) == 0) {
        if (!require_perm("security:manage")) return;
      }
      if (path.rfind("/api/audit", 0) == 0) {
        if (!require_perm("security:manage")) return;
      }
      if (path.rfind("/api/logs", 0) == 0) {
        if (!require_perm("security:manage")) return;
      }
      if (path.rfind("/api/skills", 0) == 0) {
        const bool write = req.method() != uvcpp::http_method::HTTP_GET &&
                           req.method() != uvcpp::http_method::HTTP_HEAD;
        if (write && !require_perm("security:manage")) return;
      }
      {
        const bool is_get = req.method() == uvcpp::http_method::HTTP_GET ||
                            req.method() == uvcpp::http_method::HTTP_HEAD;
        if (path.rfind("/api/admin/", 0) == 0) {
          if (!require_perm("security:manage")) return;
        }
        if (path.rfind("/api/connections", 0) == 0 &&
            path != "/api/connections/open" &&
            !(path == "/api/connections" && is_get)) {
          if (!require_perm("security:manage")) return;
        }
        if ((path.rfind("/api/schedule/", 0) == 0 && !is_get) ||
            path == "/api/tasks/runs/clear") {
          if (!require_perm("security:manage")) return;
        }
        if (path == "/api/meta/grant" || path.rfind("/api/user/", 0) == 0) {
          if (!require_perm("security:manage")) return;
        }
      }
      if (path_requires_edit(path) && !auth_has_perm(a, "data:edit")) {
        deny(403, "read_only", "当前用户没有 data:edit 权限");
        return;
      }
      next();
    });

    // 健康检查
    app_.get("/api/health", [](uvcpp_web_request&, uvcpp_web_response& resp,
                               uvcpp_web_next) {
      resp.json_str("{\"ok\":true,\"service\":\"uvcat\"}");
      resp.end();
    });

    // 连通性探测：GET /api/ping?connection_id=c1
    //   - 连接活着 → {"ok":true,"alive":true,"elapsed_ms":N}
    //   - 连接已断 → {"ok":false,"alive":false,"code":"disconnected"}，HTTP 200
    // 连接不存在 / 参数缺失是调用方错误，回 400。驱动 ping 会阻塞（一次服务端
    // 往返），所以放到工作线程。
    app_.get("/api/ping", [this](uvcpp_web_request& req,
                                 uvcpp_web_response& resp,
                                 uvcpp_web_next next) {
      const std::string id = qparam(req, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"unknown_connection\","
            "\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      // SSH 隧道进程已退出时，别让 ping 去打一个没人监听的本地端口。
      std::string terr;
      if (sessions_.tunnel_broken(id, &terr)) {
        resp.json_str(
            "{\"ok\":false,\"alive\":false,\"code\":\"disconnected\","
            "\"error\":\"" + json_escape(terr) + "\"}");
        resp.end();
        return;
      }
      auto* rp = &resp;
      uvcpp_web_next n = next;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [sess, rp](uvcpp_work*) {
            const auto t0 = std::chrono::steady_clock::now();
            const bool alive = sess->ping();
            const uint64_t ms = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0).count());
            if (alive) {
              rp->json_str("{\"ok\":true,\"alive\":true,\"elapsed_ms\":" +
                           std::to_string(ms) + "}");
            } else {
              // 连接已断不是 500：探测的答案就是「不活着」。
              rp->json_str(
                  "{\"ok\":false,\"alive\":false,"
                  "\"code\":\"disconnected\"}");
            }
            rp->end();
          },
          [n, w](uvcpp_work*, int) {
            n();
            delete w;
          });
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
      if (spec.kind == DbKind::SQLite) {
        spec.database = cc_normalize_sqlite_path(spec.database);
        std::string serr;
        if (!cc_prepare_sqlite_file(spec.database, &serr)) {
          resp.status(400).json_str("{\"ok\":false,\"code\":\"sqlite_path\",\"error\":\"" +
                                    json_escape(serr) + "\"}");
          resp.end();
          return;
        }
      }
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
      spec.auto_reconnect = json_get_bool(body, "auto_reconnect", false);

      // 连接字符集：body 里有就用，没有则保持 ConnectionSpec 默认（utf8mb4）。
      // 只做「是否允许」的校验，允许集合从服务器取（MySQL/MariaDB 查
      // information_schema.CHARACTER_SETS，即 /api/meta/charsets 的数据源）；
      // 本机拿不到服务器清单时退回白名单，至少拦住注入式的非法值。
      const std::string charset = json_get(body, "charset");
      if (!charset.empty()) {
        std::vector<std::string> allowed;
        std::string charset_err;
        if (!allowed_charsets_for(spec, &allowed, &charset_err)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"code\":\"charset_invalid\",\"error\":\"" +
              json_escape(charset_err) + "\"}");
          resp.end();
          return;
        }
        if (!charset_allowed(charset, allowed)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"code\":\"charset_invalid\",\"error\":\"" +
              json_escape("不支持的字符集: " + charset) +
              "\",\"allowed\":" + json_string_array(allowed) + "}");
          resp.end();
          return;
        }
        spec.charset = charset;
      }

      // SSH 隧道：`"ssh": {...}` 子对象。缺省 / 为 null 时走直连，行为不变。
      // 字段校验（字符白名单、-o 选项白名单）在 ssh_tunnel.cpp 里统一做，
      // 这里只负责把请求体读成 ConnectionSpec。
      {
        const std::string ssh_obj = json_get_object(body, "ssh");
        if (!ssh_obj.empty()) {
          spec.ssh_host = json_get(ssh_obj, "host");
          const long long sp = json_get_num(ssh_obj, "port", 22);
          spec.ssh_port = (sp > 0 && sp <= 65535) ? (uint16_t)sp : 22;
          spec.ssh_user = json_get(ssh_obj, "user");
          spec.ssh_key = json_get(ssh_obj, "key");
          for (const auto& a : json_get_array(ssh_obj, "extra_args")) {
            spec.ssh_extra_args.push_back(a);
          }
          if (spec.ssh_host.empty()) {
            resp.status(400).json_str(
                "{\"ok\":false,\"code\":\"ssh_invalid\",\"error\":"
                "\"ssh.host 不能为空\"}");
            resp.end();
            return;
          }
        }
      }

      // 代理隧道：`"proxy": {"type":"http|socks5","host":"","port":0,
      //   "user":"","password":""}`。缺省 = 直连。
      {
        const std::string proxy_obj = json_get_object(body, "proxy");
        if (!proxy_obj.empty()) {
          spec.proxy_type = json_get(proxy_obj, "type");
          spec.proxy_host = json_get(proxy_obj, "host");
          const long long pp = json_get_num(proxy_obj, "port", 0);
          if (pp > 0 && pp <= 65535) spec.proxy_port = (uint16_t)pp;
          spec.proxy_user = json_get(proxy_obj, "user");
          spec.proxy_password = json_get(proxy_obj, "password");
          std::string verr;
          if (!validate_proxy_spec(spec, &verr)) {
            resp.status(400).json_str(
                "{\"ok\":false,\"code\":\"proxy_invalid\",\"error\":\"" +
                json_escape(verr) + "\"}");
            resp.end();
            return;
          }
        }
      }

      // 建连超时秒数：请求里的 connect_timeout（兼容 connect_timeout_ms）
      // 覆盖 `--connect-timeout`；0 表示不限。
      int connect_timeout_ms = cfg_.connect_timeout_sec * 1000;
      if (body.find("\"connect_timeout_ms\"") != std::string::npos) {
        const long long v = json_get_num(body, "connect_timeout_ms", -1);
        if (v >= 0) connect_timeout_ms = static_cast<int>(v);
      } else if (body.find("\"connect_timeout\"") != std::string::npos) {
        const long long v = json_get_num(body, "connect_timeout", -1);
        if (v >= 0) connect_timeout_ms = static_cast<int>(v * 1000);
      }
      spec.connect_timeout_sec = static_cast<uint32_t>(
          connect_timeout_ms > 0 ? (connect_timeout_ms + 999) / 1000 : 0);

      auto* rp = &resp;
      auto* reg = &sessions_;
      uvcpp_web_next n = next;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [reg, spec, rp, connect_timeout_ms](uvcpp_work*) {
            // 工作线程：建立连接（阻塞，带期限；走隧道时先起 ssh）
            try {
              std::string id = reg->create(spec, std::string(),
                                           connect_timeout_ms);
              std::ostringstream o;
              o << "{\"ok\":true,\"connection_id\":\"" << id << "\""
                << ",\"auto_reconnect\":" << (spec.auto_reconnect ? "true" : "false");
              const SshTunnelInfo ti = reg->tunnel_info(id);
              if (ti.valid()) {
                o << ",\"tunnel\":{\"local_port\":" << ti.local_port
                  << ",\"ssh_pid\":" << ti.ssh_pid << "}";
              }
              const ProxyTunnelInfo pi = reg->proxy_info(id);
              if (pi.valid()) {
                o << ",\"proxy\":{\"local_port\":" << pi.local_port
                  << ",\"type\":\"" << json_escape(pi.type) << "\"}";
              }
              o << "}";
              rp->json_str(o.str());
            } catch (const std::exception& e) {
              const std::string msg = e.what();
              const char* code = msg.rfind(kSshErrorPrefix, 0) == 0
                                     ? "ssh_failed"
                               : msg.rfind(kProxyErrorPrefix, 0) == 0
                                     ? "proxy_failed"
                               : looks_like_auth_failure(msg) ? "auth_failed"
                               : (msg.find(kConnectTimeoutText) != std::string::npos)
                                     ? "connect_timeout"
                                     : "connect_failed";
              rp->status(400).json_str(
                  "{\"ok\":false,\"code\":\"" + std::string(code) +
                  "\",\"error\":\"" + json_escape(msg) + "\"}");
            }
            rp->end();
          },
          [n, w](uvcpp_work*, int) {
            n();       // 回 loop 线程继续
            delete w;
          });
    });

    // 断开（连带关闭 SSH 隧道；隧道关闭会等子进程收尾，因而投到工作线程）
    app_.post("/api/disconnect", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      auto id = json_get(body, "connection_id");
      if (!sessions_.has(id)) {
        resp.json_str("{\"ok\":false}");
        resp.end();
        return;
      }
      monitor_history_.erase(id);
      auto* rp = &resp;
      auto* reg = &sessions_;
      uvcpp_web_next n = next;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [reg, id, rp](uvcpp_work*) {
            const bool ok = reg->drop(id);
            rp->json_str(std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            rp->end();
          },
          [n, w](uvcpp_work*, int) {
            n();
            delete w;
          });
    });

    // 重建连接（所有后端通用；SSH 隧道失效时重建隧道）
    app_.post("/api/reconnect", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      auto id = json_get(body, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      if (!sessions_.has(id)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      auto* reg = &sessions_;
      run_async_status(resp, next, [reg, id](std::string* out) -> int {
        const uint64_t t0 = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        std::string err;
        bool ok = reg->reconnect(id, &err);
        const uint64_t t1 = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        nlohmann::json j;
        j["ok"] = ok;
        j["connection_id"] = id;
        j["elapsed_ms"] = static_cast<long long>(t1 - t0);
        if (!ok) {
          j["code"] = "reconnect_failed";
          j["error"] = sanitize_error(err);
        }
        *out = j.dump();
        return 200;
      });
    });

    // 执行查询
    app_.post("/api/query", [this](uvcpp_web_request& req,
                                   uvcpp_web_response& resp,
                                   uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      auto id = json_get(body, "connection_id");
      auto sql = json_get(body, "sql");
      auto params = json_get_array(body, "params");
      const AuthInfo auth = auth_for(req);
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (!resolve_mask_runtime(auth, "", false, true, &mask_rt, &mask_tname,
                                &do_mask, &mcode, &merr)) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = mcode;
        e["error"] = merr;
        resp.status(400).json_str(e.dump());
        resp.end();
        return;
      }

      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      {
        // ssh 进程已经退出（被 kill / 网络断）时立刻回明确错误：驱动打到
        // 一个没人监听的本地端口会一直等到它自己的超时，表现为挂死。
        // auto_reconnect=true 时交给 worker 里的重连逻辑重建隧道。
        std::string terr;
        if (sessions_.tunnel_broken(id, &terr) &&
            !sessions_.spec_of(id).auto_reconnect) {
          resp.status(400).json_str(
              "{\"ok\":false,\"code\":\"ssh_tunnel_down\",\"error\":\"" +
              json_escape(terr) + "\"}");
          resp.end();
          return;
        }
      }

      auto* rp = &resp;
      uvcpp_web_next n = next;
      size_t max_rows = cfg_.max_rows;
      QueryHistory* hist = &history_;
      const std::string conn_name = sessions_.saved_name_of(id);
      // 生效的查询超时（毫秒）：请求里的 `timeout_ms` 覆盖全局默认值。
      const EffectiveTimeout qt = effective_timeout(body);
      // `atomic:true` → 多条语句整体包一个事务，任一失败全回滚。
      const bool atomic = json_get_bool(body, "atomic");
      auto* reg = &sessions_;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [this, auth, sess, sql, params, rp, max_rows, hist, id, conn_name, qt,
           atomic, reg, mask_rt, do_mask](uvcpp_work*) mutable {
            // auto_reconnect：查询前探活，失败则重建会话并换用新会话指针
            if (reg->spec_of(id).auto_reconnect) {
              if (!sess->ping()) {
                std::string rerr;
                if (!reg->reconnect(id, &rerr)) {
                  rp->json_str(
                      "{\"ok\":false,\"code\":\"reconnect_failed\","
                      "\"error\":\"" + json_escape(sanitize_error(rerr)) +
                      "\"}");
                  rp->end();
                  return;
                }
                DbSession* ns = reg->get(id);
                if (!ns) {
                  rp->json_str(
                      "{\"ok\":false,\"code\":\"reconnect_failed\","
                      "\"error\":\"重连后会话不可用\"}");
                  rp->end();
                  return;
                }
                sess = ns;
              }
            }
            // 先按方言切分：单条语句走原路径（行为逐字节不变），多条走
            // `query_multi`。切分在请求线程已经做过一次只为判断，这里拿到
            // 会话后按它的 `backend()` 再切一次 —— 两者对同一后端一致。
            // 非 SQL 后端（Redis / Mongo）不切分：它们的「命令文本」里分号
            // 是普通字符（如 SET k "a;b"），按分号切会把命令切坏。
            std::vector<SqlFragment> frags;
            if (has_cap(sess->capabilities(), DbCapability::Sql)) {
              std::string split_err;
              split_sql(sql, dialect_for_backend(sess->backend()), &frags,
                        &split_err);
            }

            // 多语句 + 显式超时：看门狗只包一条语句，语义会变得不能自洽
            // （中断了第 2 条，前面几条已经落库）。如实拒绝。
            if (frags.size() > 1 && qt.ms > 0) {
              rp->json_str(
                  "{\"ok\":false,\"code\":\"multi_statement_timeout\","
                  "\"error\":\"多语句请求不支持 timeout_ms\"}");
              rp->end();
              return;
            }

            if (frags.size() <= 1) {
              // ---- 单条语句：原路径，老客户端不受影响 ----
              TimedQueryResult tq = run_query_with_timeout(
                  *sess, sql, params, qt.ms, qt.explicit_);
              ResultSet rs = std::move(tq.rs);
              const bool truncated = rs.rows.size() > max_rows;
              if (truncated) rs.rows.resize(max_rows);
              if (do_mask) {
                const std::string dbn =
                    sess->backend() == "sqlite" ? std::string("main")
                                                : sess->database_name();
                mask_rt.mask_result(&rs, sql, dbn);
              }
              const char* code = tq.timed_out    ? "query_timeout"
                                 : tq.unsupported ? "unsupported"
                                                  : nullptr;
              record_history(*hist, id, conn_name, sql, rs, "query",
                             sess->backend(), sess->database_name(),
                             code ? code : "", auth.username);
              audit_event(auth, "query", id, sess->database_name(), sql,
                          rs.ok, code ? code : "",
                          rs.ok ? std::string() : sanitize_error(rs.error),
                          rs.elapsed_ms, do_mask ? "masked" : "");
              rp->json_str(result_to_json(rs, code, truncated));
              rp->end();
              return;
            }

            // ---- 多条语句 ----
            DbSession::MultiResult mr =
                sess->query_multi(sql, params, atomic);
            std::ostringstream o;
            o << "{\"ok\":" << (mr.ok ? "true" : "false");
            if (mr.unsupported) o << ",\"code\":\"unsupported\"";
            o << ",\"atomic\":" << (mr.atomic ? "true" : "false");
            o << ",\"total\":" << mr.total;
            o << ",\"elapsed_ms\":" << mr.elapsed_ms;
            if (!mr.ok) {
              if (mr.has_failed_index) {
                o << ",\"failed_index\":" << mr.failed_index;
                // 失败之前已经执行成功的语句条数。atomic=false 时它们**已落库**
                // （不包事务），atomic=true 时它们被回滚了（见 rolled_back）。
                o << ",\"executed\":" << mr.results.size();
              }
              if (mr.atomic)
                o << ",\"rolled_back\":" << (mr.rolled_back ? "true" : "false");
              o << ",\"error\":\""
                << json_escape(sanitize_error(mr.error)) << "\"";
            }
            // 每条成功语句都受 max_rows 约束（与单条一致）。
            bool any_truncated = false;
            std::vector<bool> truncs;
            truncs.reserve(mr.results.size());
            for (size_t i = 0; i < mr.results.size(); ++i) {
              const bool t = mr.results[i].rows.size() > max_rows;
              if (t) mr.results[i].rows.resize(max_rows);
              if (do_mask) {
                const std::string dbn =
                    sess->backend() == "sqlite" ? std::string("main")
                                                : sess->database_name();
                mask_rt.mask_result(&mr.results[i], sql, dbn);
              }
              truncs.push_back(t);
              any_truncated = any_truncated || t;
            }
            o << ",\"truncated\":" << (any_truncated ? "true" : "false");
            o << ",\"results\":[";
            for (size_t i = 0; i < mr.results.size(); ++i) {
              if (i) o << ',';
              o << multi_result_body_json(mr.results[i], truncs[i]);
            }
            o << "]";

            // 兼容字段：columns / rows / affected_rows 等于**第一个**结果集。
            // 一条都没成功时给空数组 / 0，不臆造。
            if (!mr.results.empty()) {
              const ResultSet& first = mr.results[0];
              o << ",\"affected_rows\":" << first.affected_rows;
              o << ",\"columns\":[";
              for (size_t c = 0; c < first.columns.size(); ++c) {
                if (c) o << ',';
                o << "{\"name\":\"" << json_escape(first.columns[c].name)
                  << "\",\"type\":\"" << json_escape(first.columns[c].type)
                  << "\"";
                if (!first.columns[c].type_name.empty()) {
                  o << ",\"type_name\":\""
                    << json_escape(first.columns[c].type_name) << "\"";
                }
                o << "}";
              }
              o << "],\"rows\":[";
              for (size_t r = 0; r < first.rows.size(); ++r) {
                if (r) o << ',';
                o << '[';
                for (size_t c2 = 0; c2 < first.rows[r].size(); ++c2) {
                  if (c2) o << ',';
                  o << '"' << json_escape(first.rows[r][c2]) << '"';
                }
                o << ']';
              }
              o << "]";
            } else {
              o << ",\"affected_rows\":0,\"columns\":[],\"rows\":[]";
            }
            o << "}";

            // 历史：整批记一条（ok 取整批结果，行数取第一个结果集）。
            ResultSet summary;
            summary.ok = mr.ok;
            summary.error = mr.error;
            summary.elapsed_ms = mr.elapsed_ms;
            if (!mr.results.empty()) {
              summary.rows = mr.results[0].rows;
            }
            record_history(*hist, id, conn_name, sql, summary, "query",
                           sess->backend(), sess->database_name(),
                           mr.unsupported ? "unsupported" : "", auth.username);
            audit_event(auth, "query_multi", id, sess->database_name(), sql,
                        mr.ok, mr.unsupported ? "unsupported" : "",
                        mr.ok ? std::string() : sanitize_error(mr.error),
                        mr.elapsed_ms, do_mask ? "masked" : "");
            rp->json_str(o.str());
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
      const AuthInfo auth = auth_for(req);
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (!resolve_mask_runtime(auth, "", false, true, &mask_rt, &mask_tname,
                                &do_mask, &mcode, &merr)) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = mcode;
        e["error"] = merr;
        resp.status(400).json_str(e.dump());
        resp.end();
        return;
      }

      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      {
        std::string terr;
        if (sessions_.tunnel_broken(id, &terr)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"code\":\"ssh_tunnel_down\",\"error\":\"" +
              json_escape(terr) + "\"}");
          resp.end();
          return;
        }
      }
      const DbKind kind = sessions_.kind_of(id);
      const std::string conn_name = sessions_.saved_name_of(id);
      const size_t max_rows = cfg_.max_rows;
      const uint64_t requested = static_cast<uint64_t>(req_limit);
      const uint64_t limit = requested > max_rows ? max_rows : requested;
      const bool truncated = requested > max_rows;
      const uint64_t offset = static_cast<uint64_t>(req_offset);
      // 多取一行判断是否还有下一页；结果里仍然只返回 limit 行。
      const uint64_t fetch = limit + 1;
      const EffectiveTimeout qt = effective_timeout(body);

      run_async(resp, next, [sess, kind, sql, params, offset, fetch, limit,
                             want_count, truncated, this, id,
                             conn_name, qt, mask_rt, do_mask, auth](std::string* out) {
        PagingSql page;
        std::string err;
        auto emit_error = [&](const std::string& msg,
                              const char* code = nullptr) {
          QueryHistoryEntry he;
          he.ts = QueryHistory::now_iso8601_ms();
          he.username = auth.username;
          he.connection_id = id;
          he.connection_name = conn_name;
          he.connection_kind = sess->backend();
          he.database = sess->database_name();
          he.sql = sql;
          he.ok = false;
          he.error = sanitize_error(msg);
          he.error_code = code && *code ? code : "failed";
          he.source = "page";
          history_.record(std::move(he));
          *out = "{\"ok\":false";
          if (code && *code) *out += std::string(",\"code\":\"") + code + "\"";
          *out += ",\"error\":\"" + json_escape(sanitize_error(msg)) + "\"}";
          return true;
        };
        if (!build_page_sql(kind, sql, params, offset, fetch, &page, &err))
          return emit_error(err);

        TimedQueryResult tq =
            run_query_with_timeout(*sess, page.sql, page.params,
                                   qt.ms, qt.explicit_);
        if (!tq.rs.ok) {
          const char* code = tq.timed_out    ? "query_timeout"
                             : tq.unsupported ? "unsupported"
                                              : nullptr;
          return emit_error(tq.rs.error, code);
        }
        ResultSet rs = std::move(tq.rs);
        if (kind == DbKind::Oracle) strip_oracle_page_helper(&rs);
        if (do_mask) {
          const std::string dbn = sess->backend() == "sqlite"
                                      ? std::string("main")
                                      : sess->database_name();
          mask_rt.mask_result(&rs, sql, dbn);
        }

        bool has_more = rs.rows.size() > limit;
        if (rs.rows.size() > limit) rs.rows.resize(limit);

        bool count_ok = false;
        uint64_t total = 0;
        uint64_t count_ms = 0;
        if (want_count) {
          PagingSql count;
          if (build_count_sql(kind, sql, params, &count, &err)) {
            TimedQueryResult ctq =
                run_query_with_timeout(*sess, count.sql, count.params,
                                       qt.ms, qt.explicit_);
            ResultSet& crs = ctq.rs;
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

        // 记录的是用户原始 SQL（不是包了一层 LIMIT/OFFSET 的 page.sql），
        // 耗时与响应里的 elapsed_ms 一致（含 count 查询）。
        {
          QueryHistoryEntry he;
          he.ts = QueryHistory::now_iso8601_ms();
          he.username = auth.username;
          he.connection_id = id;
          he.connection_name = conn_name;
          he.connection_kind = sess->backend();
          he.database = sess->database_name();
          he.sql = sql;
          he.elapsed_ms = rs.elapsed_ms + count_ms;
          he.ok = true;
          he.rows = rs.rows.size();
          he.source = "page";
          history_.record(std::move(he));
        }
        audit_event(auth, "query_page", id, sess->database_name(), sql, true,
                    "", "", static_cast<long long>(rs.elapsed_ms + count_ms),
                    do_mask ? "masked" : "");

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
            << ",\"type\":\"" << json_escape(rs.columns[i].type) << "\"";
          if (!rs.columns[i].type_name.empty()) {
            o << ",\"type_name\":\"" << json_escape(rs.columns[i].type_name) << "\"";
          }
          o << "}";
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

    // XLSX 导出：入参与 `/api/export` 一致（sql 或 schema+table、limit、
    // columns），另外多一个可选的 `columns` 投影。响应是文件本身。
    //
    // 大结果集的处理：查询本身仍由驱动一次性取回（后端接口是同步的，没有
    // 逐行回调），但**生成与压缩是分批的** —— XlsxWriter 按 batch_rows 行
    // 生成 sheet XML，交给 zlib 后立即释放，不把整张表拼成一个字符串。
    // 临时文件经 `resp.send_file()` 分片读出，内存峰值与文件大小无关；发送
    // 结束后在完成回调里删掉临时文件。
    app_.post("/api/export/xlsx", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      const std::string id = json_get(body, "connection_id");
      const std::string sql_in = json_get(body, "sql");
      const std::string schema = json_get(body, "schema");
      const std::string table = json_get(body, "table");
      auto params = json_get_array(body, "params");
      const long long req_limit = json_get_num(body, "limit", -1);
      std::vector<std::string> columns = json_get_array(body, "columns");
      const bool req_masked = json_get_bool(body, "masked", false);
      const std::string req_mask_template = json_get(body, "mask_template");

      auto fail = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (sql_in.empty() && table.empty()) {
        fail("sql 与 schema+table 至少要给一个");
        return;
      }
      if (req_limit == 0 || req_limit < -1) {
        fail("limit 必须大于 0");
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) { fail("unknown connection"); return; }
      {
        std::string terr;
        if (sessions_.tunnel_broken(id, &terr)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"code\":\"ssh_tunnel_down\",\"error\":\"" +
              json_escape(terr) + "\"}");
          resp.end();
          return;
        }
      }

      const AuthInfo auth = auth_for(req);
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (!resolve_mask_runtime(auth, req_mask_template, req_masked, true,
                                &mask_rt, &mask_tname, &do_mask, &mcode, &merr)) {
        nlohmann::json e;
        e["ok"] = false; e["code"] = mcode; e["error"] = merr;
        resp.status(400).json_str(e.dump()); resp.end(); return;
      }
      // 表名模式要按后端方言加引号；拿不到元数据提供者时退回裸标识符。
      const DbKind kind = sessions_.kind_of(id);
      std::string select_sql = sql_in;
      if (select_sql.empty()) {
        std::unique_ptr<MetadataProvider> meta =
            make_metadata_provider(kind, *sess);
        const std::string t = meta ? meta->quote_ident(table) : table;
        if (schema.empty()) {
          select_sql = "SELECT * FROM " + t;
        } else {
          select_sql = "SELECT * FROM " +
                       (meta ? meta->quote_ident(schema) : schema) + "." + t;
        }
        params.clear();  // 表名模式没有占位符
      }

      const size_t max_rows = cfg_.max_rows;
      // 未给 limit 时沿用全局上限；给了就按较小的那个截。
      size_t limit = max_rows;
      if (req_limit > 0 &&
          static_cast<uint64_t>(req_limit) < static_cast<uint64_t>(max_rows)) {
        limit = static_cast<size_t>(req_limit);
      }

      // 导出文件名：<schema>_<table|query>_<时间戳>.xlsx。
      // 时间戳取本地时间、秒级，文件名里不放冒号（Windows 上非法）。
      std::string base = schema.empty() ? std::string() : schema + "_";
      base += table.empty() ? "query" : table;
      {
        const std::time_t now = std::time(nullptr);
        std::tm tm;
#if defined(_WIN32)
        localtime_s(&tm, &now);
#else
        localtime_r(&now, &tm);
#endif
        char ts[32];
        std::strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", &tm);
        base += "_";
        base += ts;
      }
      // 文件名里只保留安全字符（schema/table 可能来自用户输入）。
      for (size_t i = 0; i < base.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(base[i]);
        if (c < 0x80 &&
            !(std::isalnum(c) || c == '_' || c == '-' || c == '.')) {
          base[i] = '_';
        }
      }
      const std::string filename = base + ".xlsx";

      // 工作线程只做「查询 + 生成 xlsx」；响应的组装与 send_file 必须回到
      // loop 线程（after_work 里）做 —— 分片下发要用 loop 提交 uv_fs_*。
      struct XlsxJob {
        std::string path;      // 临时文件
        std::string filename;
        int64_t size = -1;
        std::string error;     // 非空 = 失败
        size_t truncated = 0;
        int status = 200;
      };
      // 把 limit 下推到 SQL：先用分页包裹（`build_page_sql`），后端不支持
      // （SQL Server 缺 ORDER BY、Redis/Mongo 等非 SQL 后端）时退回「取回后
      // 在内存里截断」。下推之后驱动只取 limit 行，大表不会先整表拉进内存。
      std::string query_sql = select_sql;
      std::vector<std::string> query_params = params;
      //
      // 只有给表名（没有可参照的 SQL）时才推送：用户写的 SQL 可能已经带
      // LIMIT/OFFSET，再包一层会让语义变成「前 N 行里的前 N 行」—— 对
      // `SELECT ... ORDER BY ... LIMIT 500` 这种语句仍是对的，但
      // `LIMIT 500 OFFSET 1000` 会丢掉 offset。宁可退回内存截断。
      if (sql_in.empty()) {
        PagingSql paged;
        if (build_page_sql(kind, select_sql, params, 0, limit, &paged, nullptr)) {
          query_sql = paged.sql;
          query_params = paged.params;
        }
      }

      std::vector<std::string> mask_tables = MaskRuntime::extract_tables(select_sql);
      if (mask_tables.empty() && !table.empty()) mask_tables.push_back(table);
      auto* rp = &resp;
      uvcpp_web_next n = next;
      auto* job = new XlsxJob();
      job->filename = filename;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [sess, query_sql, query_params, columns, limit, kind, job,
           mask_rt, mask_tables, do_mask, schema](uvcpp_work*) {
            ResultSet rs = query_params.empty()
                               ? sess->query(query_sql)
                               : sess->query(query_sql, query_params);
            if (!rs.ok) {
              job->status = 400;
              job->error = sanitize_error(rs.error);
              return;
            }
            if (kind == DbKind::Oracle) strip_oracle_page_helper(&rs);
            if (do_mask) mask_rt.mask_result(&rs, query_sql, schema);
            // 列投影：按列名匹配（先精确、再忽略大小写），未知列报错而不是
            // 静默丢弃 —— 交报表时少一列比导出失败更难发现。
            XlsxWriteOptions opt;
            if (!columns.empty()) {
              for (size_t k = 0; k < columns.size(); ++k) {
                size_t found = rs.columns.size();
                for (size_t i = 0; i < rs.columns.size(); ++i) {
                  if (rs.columns[i].name == columns[k]) { found = i; break; }
                }
                if (found == rs.columns.size()) {
                  std::string want = columns[k];
                  for (char& ch : want) {
                    ch = static_cast<char>(
                        std::tolower(static_cast<unsigned char>(ch)));
                  }
                  for (size_t i = 0; i < rs.columns.size(); ++i) {
                    std::string have = rs.columns[i].name;
                    for (char& ch : have) {
                      ch = static_cast<char>(
                          std::tolower(static_cast<unsigned char>(ch)));
                    }
                    if (have == want) { found = i; break; }
                  }
                }
                if (found == rs.columns.size()) {
                  job->status = 400;
                  job->error = std::string("未知的导出列: ") + columns[k];
                  return;
                }
                opt.projection.push_back(found);
              }
            }
            if (rs.rows.size() > limit) rs.rows.resize(limit);

            // 临时文件：与备份/原生备份一致放在 /tmp，发送结束后删除。
            char tmpl[] = "/tmp/uvcat-export-XXXXXX";
            const int fd = mkstemp(tmpl);
            if (fd < 0) {
              job->status = 500;
              job->error = "无法创建临时文件";
              return;
            }
            ::close(fd);
            job->path = tmpl;

            XlsxWriteReport rep;
            if (!XlsxWriter::write_result(rs, job->path, opt, &rep)) {
              job->status = 500;
              job->error = rep.error.empty() ? "导出失败" : rep.error;
              ::unlink(job->path.c_str());
              job->path.clear();
              return;
            }
            job->truncated = rep.truncated_cells;
            for (size_t i = 0; i < rep.warnings.size(); ++i) {
              std::fprintf(stderr, "uvcat: xlsx 导出警告: %s\n",
                           rep.warnings[i].c_str());
            }
            struct stat st;
            if (::stat(job->path.c_str(), &st) == 0) {
              job->size = static_cast<int64_t>(st.st_size);
            }
          },
          [rp, n, job, w](uvcpp_work*, int) {
            if (!job->error.empty()) {
              rp->status(job->status).json_str(
                  "{\"ok\":false,\"error\":\"" +
                  json_escape(job->error) + "\"}");
              rp->end();
              n();
              delete job;
              delete w;
              return;
            }
            rp->set_header(
                "Content-Type",
                "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet");
            rp->set_header("Content-Disposition",
                           "attachment; filename=\"" + job->filename + "\"");
            rp->set_header("X-Uvcat-Truncated-Cells",
                           std::to_string(job->truncated));
            const std::string path = job->path;
            const int64_t size = job->size;
            rp->send_file(path, size,
                          [path](int, uint64_t) { ::unlink(path.c_str()); });
            rp->end();
            n();
            delete job;
            delete w;
          });
    });

    // 结果导出（CSV / JSON / SQL / XML / TXT / DBF）
    //
    // 大结果集不再整表拼成一个字符串：
    //   - 带 output_path：工作线程按分页（`build_page_sql`）逐批读取，走
    //     64 KiB 缓冲的 std::ofstream 逐批 write + flush，峰值内存与表大小无关。
    //   - 不带 output_path：响应走分块（chunked）。为避免超限后才发现而导致
    //     半截响应/半截文件，先流式落到临时文件并施加响应体上限（行/字节），
    //     超限回 413 + 「请用 output_path 落盘导出」，成功后用框架的
    //     `send_file(path, -1)` 以 chunked 分片下发并删除临时文件。
    struct ExportJob {
      ExportJob()
          : status(200), limit_exceeded(false), truncated(false), dbf(false),
            rows(0), bytes(0) {}
      std::string format;
      std::string filename;
      std::string ctype;
      std::string output_path;
      std::string temp_path;
      std::string content;       // DBF 兼容路径（二进制整体编码）
      std::string error;
      int status;
      bool limit_exceeded;
      bool truncated;
      bool dbf;
      size_t rows;
      uint64_t bytes;
    };
    app_.post("/api/export", [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string sql = json_get(body, "sql");
      std::string format = json_get(body, "format");
      std::string schema = json_get(body, "schema");
      std::string table = json_get(body, "table");
      std::string output_path = json_get(body, "output_path");
      bool bom = json_get_bool(body, "bom", true);
      auto params = json_get_array(body, "params");
      const bool req_masked = json_get_bool(body, "masked", false);
      const std::string req_mask_template = json_get(body, "mask_template");
      if (format.empty()) format = "csv";

      // 可选整数参数：batch_rows（默认 1000）、max_rows / limit（0 = 不限）。
      long long req_batch_rows = 1000;
      long long req_max_rows = 0;
      long long req_limit = 0;
      bool has_batch_rows = false, has_max_rows = false, has_limit = false;
      bool ints_ok = true;
      try {
        nlohmann::json doc = nlohmann::json::parse(body);
        if (doc.is_object()) {
          auto read_int = [&doc, &ints_ok](const char* key, bool* present,
                                           long long* out) {
            auto it = doc.find(key);
            if (it == doc.end()) { *present = false; return; }
            *present = true;
            if (it->is_number_integer()) {
              *out = it->get<long long>();
            } else if (it->is_number_unsigned()) {
              *out = static_cast<long long>(it->get<unsigned long long>());
            } else {
              ints_ok = false;
            }
          };
          read_int("batch_rows", &has_batch_rows, &req_batch_rows);
          read_int("max_rows", &has_max_rows, &req_max_rows);
          read_int("limit", &has_limit, &req_limit);
        }
      } catch (...) {
        // 非对象/非法 JSON 沿用下面的字符串解析结果；数字参数用默认值。
      }
      if (!ints_ok || (has_batch_rows && req_batch_rows < 0) ||
          (has_max_rows && req_max_rows < 0) ||
          (has_limit && req_limit < 0)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"batch_rows/max_rows/limit 必须是非负整数\"}");
        resp.end();
        return;
      }

      // TXT / CSV 自定义分隔符（单字节；"\\t" 也接受为 tab）
      std::string delim_s = json_get(body, "delimiter");
      if (delim_s == "\\t") delim_s = "\t";
      bool has_delim = !delim_s.empty();
      char delim = ',';
      if (format == "txt" || format == "tsv") delim = '\t';
      if (has_delim) {
        if (delim_s.size() != 1 || delim_s[0] == '\r' || delim_s[0] == '\n' ||
            delim_s[0] == '"' || delim_s[0] == '\0') {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"delimiter 必须是单个字符（不能是引号/换行）\"}");
          resp.end();
          return;
        }
        delim = delim_s[0];
      }

      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const AuthInfo auth = auth_for(req);
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (!resolve_mask_runtime(auth, req_mask_template, req_masked, true,
                                &mask_rt, &mask_tname, &do_mask, &mcode, &merr)) {
        nlohmann::json e;
        e["ok"] = false; e["code"] = mcode; e["error"] = merr;
        resp.status(400).json_str(e.dump()); resp.end(); return;
      }
      std::vector<std::string> mask_tables = MaskRuntime::extract_tables(sql);
      if (mask_tables.empty() && !table.empty()) mask_tables.push_back(table);
      // SQL 导出必须知道落点：`INSERT INTO schema.table` 不能从查询里猜
      // （SELECT 带子查询 / join 时猜不准）。宁可 400，也不生成不可执行的 SQL。
      if (format == "sql" && (schema.empty() || table.empty())) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"format:sql 需要 schema+table\"}");
        resp.end();
        return;
      }

      const size_t batch_rows =
          (has_batch_rows && req_batch_rows > 0)
              ? static_cast<size_t>(req_batch_rows)
              : 1000;
      // 截断上限：显式 max_rows/limit 优先；落盘导出默认不截断（0 = 不限），
      // 响应体路径沿用 --max-rows（保持既有 X-Uvcat-Truncated 语义）。
      size_t max_rows_cap = 0;
      if (has_max_rows) {
        max_rows_cap = static_cast<size_t>(req_max_rows);
      } else if (has_limit) {
        max_rows_cap = static_cast<size_t>(req_limit);
      } else if (!output_path.empty()) {
        max_rows_cap = 0;
      } else {
        max_rows_cap = cfg_.max_rows;
      }

      const bool is_dbf = (format == "dbf");
      std::string writer_fmt = "csv";
      std::string ctype = "text/csv; charset=utf-8";
      std::string filename = "export";
      if (format == "json") {
        writer_fmt = "json";
        ctype = "application/json; charset=utf-8";
        filename += ".json";
      } else if (format == "sql") {
        writer_fmt = "sql";
        ctype = "text/plain; charset=utf-8";
        filename += ".sql";
      } else if (format == "xml") {
        writer_fmt = "xml";
        ctype = "application/xml; charset=utf-8";
        filename += ".xml";
      } else if (is_dbf) {
        ctype = "application/octet-stream";
        filename += ".dbf";
      } else if (format == "txt" || format == "tsv") {
        writer_fmt = "csv";
        ctype = "text/tab-separated-values; charset=utf-8";
        filename += ".txt";
      } else {
        writer_fmt = "csv";
        ctype = "text/csv; charset=utf-8";
        filename += ".csv";
      }

      // 响应体上限（落盘路径不受此限）：超限回 413，而不是静默截断。
      const size_t kResponseMaxRows = 200000;
      const uint64_t kResponseMaxBytes = 50ull * 1024 * 1024;

      ExportOptions opt;
      opt.csv_bom = bom;
      opt.csv_delimiter = delim;
      opt.batch_rows = batch_rows;

      auto* rp = &resp;
      uvcpp_web_next n = next;
      auto* job = new ExportJob();
      job->format = format;
      job->filename = filename;
      job->ctype = ctype;
      job->output_path = output_path;
      job->dbf = is_dbf;
      const DbKind kind = sessions_.kind_of(id);

      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(app_.loop(),
        [sess, kind, sql, params, writer_fmt, schema, table, opt,
         max_rows_cap, output_path, is_dbf, job, mask_rt, mask_tables, do_mask](uvcpp_work*) {
          if (is_dbf) {
            // DBF 是定长二进制头 + 记录，兼容原有一次性编码路径。
            ResultSet rs = params.empty() ? sess->query(sql)
                                          : sess->query(sql, params);
            if (!rs.ok) {
              job->status = 400;
              job->error = sanitize_error(rs.error);
              return;
            }
            const bool truncated =
                max_rows_cap > 0 && rs.rows.size() > max_rows_cap;
            if (truncated) rs.rows.resize(max_rows_cap);
            if (do_mask) mask_rt.mask_result(&rs, sql, schema);
            const std::string content = dbf_encode(rs);
            job->rows = rs.rows.size();
            job->bytes = content.size();
            job->truncated = truncated;
            if (!output_path.empty()) {
              std::ofstream ofs(output_path.c_str(),
                                std::ios::binary | std::ios::trunc);
              if (!ofs) {
                job->status = 400;
                job->error = "无法写入 " + output_path;
                return;
              }
              ofs.write(content.data(),
                        static_cast<std::streamsize>(content.size()));
              ofs.flush();
              ofs.close();
              if (ofs.fail()) {
                ::unlink(output_path.c_str());
                job->status = 400;
                job->error = "写入失败: " + output_path;
              }
            } else {
              job->content = content;
            }
            return;
          }

          ExportStreamOptions so;
          so.format = writer_fmt;
          so.export_opt = opt;
          so.schema = schema;
          so.table = table;
          so.max_rows = max_rows_cap;
          if (do_mask) {
            MaskRuntime rt = mask_rt;
            std::vector<std::string> tabs = mask_tables;
            std::string sch = schema;
            so.mask_cell = [rt, tabs, sch](size_t, const std::string& col,
                                           const std::string& val) {
              return rt.mask_value_for(sch, tabs, col, val);
            };
          }

          const bool to_file = !output_path.empty();
          std::string target = output_path;
          if (to_file) {
            so.reject_rows = 0;
            so.reject_bytes = 0;
          } else {
            so.reject_rows = kResponseMaxRows;
            so.reject_bytes = kResponseMaxBytes;
            char tmpl[] = "/tmp/uvcat-export-XXXXXX";
            const int fd = mkstemp(tmpl);
            if (fd < 0) {
              job->status = 500;
              job->error = "无法创建临时文件";
              return;
            }
            ::close(fd);
            target = tmpl;
            job->temp_path = target;
          }

          ExportStreamResult r = ResultExporter::export_to_file(
              *sess, kind, sql, params, so, target);
          if (r.limit_exceeded) {
            job->status = 413;
            job->limit_exceeded = true;
            job->error =
                "导出结果超过响应体上限（200000 行或 50 MB），"
                "请用 output_path 落盘导出";
            if (!job->temp_path.empty()) {
              ::unlink(job->temp_path.c_str());
              job->temp_path.clear();
            }
            return;
          }
          if (!r.ok) {
            job->status = 400;
            job->error = sanitize_error(r.error);
            if (!job->temp_path.empty()) {
              ::unlink(job->temp_path.c_str());
              job->temp_path.clear();
            }
            return;
          }
          job->rows = r.rows;
          job->bytes = r.bytes;
          job->truncated = r.truncated;
        },
        [rp, n, job, w](uvcpp_work*, int) {
          auto cleanup_job = [&]() {
            delete job;
            delete w;
          };
          if (job->status != 200) {
            if (!job->temp_path.empty()) {
              ::unlink(job->temp_path.c_str());
              job->temp_path.clear();
            }
            std::ostringstream e;
            e << "{\"ok\":false,\"truncated\":false";
            if (job->limit_exceeded) e << ",\"limit_exceeded\":true";
            e << ",\"error\":\"" << json_escape(job->error) << "\"}";
            rp->status(job->status).json_str(e.str());
            rp->end();
            n();
            cleanup_job();
            return;
          }
          if (!job->output_path.empty()) {
            std::ostringstream o;
            o << "{\"ok\":true,\"output_path\":\""
              << json_escape(job->output_path)
              << "\",\"bytes\":" << job->bytes
              << ",\"rows\":" << job->rows
              << ",\"format\":\"" << json_escape(job->format) << "\""
              << ",\"truncated\":"
              << (job->truncated ? "true" : "false") << "}";
            rp->json_str(o.str());
            rp->end();
            n();
            cleanup_job();
            return;
          }
          if (job->dbf) {
            rp->set_header("Content-Disposition",
                           "attachment; filename=\"" + job->filename + "\"");
            rp->set_header("X-Uvcat-Truncated",
                           job->truncated ? "true" : "false");
            rp->body(job->content, job->ctype.c_str());
            rp->end();
            n();
            cleanup_job();
            return;
          }
          // 响应体路径：分块（chunked）下发，临时文件发完即删。
          rp->set_header("Content-Type", job->ctype);
          rp->set_header("Content-Disposition",
                         "attachment; filename=\"" + job->filename + "\"");
          rp->set_header("X-Uvcat-Truncated",
                         job->truncated ? "true" : "false");
          const std::string path = job->temp_path;
          // 注意：chunked 的 send_file 是自足的，不能先调 end() ——
          // end() 会把 stream_finished_ 置真，随后第一片经 write_chunk
          // 写进来时就会被当成「end() 之后」而丢弃。
          rp->send_file(path, static_cast<int64_t>(-1),
                        [path](int, uint64_t) { ::unlink(path.c_str()); });
          n();
          cleanup_job();
        });
    });

    // 取消查询：走 `DbSession::cancel_running_query()` —— 与查询超时
    // （`src/db/timeout.cpp` 的看门狗）用的是同一条后端路径：内部另开一条
    // 连接执行 KILL QUERY / pg_cancel_backend，不打断被取消连接本身。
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
      std::string err;
      std::string sql;
      const bool ok = sess->cancel_running_query(&err, &sql);
      std::ostringstream o;
      o << "{\"ok\":" << (ok ? "true" : "false")
        << ",\"session_id\":" << sid
        << ",\"sql\":\"" << json_escape(sql) << "\"";
      if (!ok) o << ",\"error\":\"" << json_escape(sanitize_error(err)) << "\"";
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
      // format 缺省 = 原行为（MySQL/PG 回原生 JSON，SQLite 回表格）。
      const std::string fmt = json_get(body, "format");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);

      if (fmt == "tree") {
        run_async(resp, next, [sess, kind, sql](std::string* out) {
          const std::string engine = to_string(kind);
          // 结构化计划只需要会话本身；元数据 provider 只在做警告/对象名
          // 解析时需要，这里没有也能出树。Mongo/Redis 这类非 SQL 后端在
          // ExtrasService 里会落到 UNSUPPORTED。
          auto meta = make_metadata_provider(kind, *sess);
          const auto unsupported = [&](const std::string& why) {
            nlohmann::json r;
            r["ok"] = false;
            r["engine"] = engine;
            r["code"] = "UNSUPPORTED";
            r["error"] = why;
            *out = r.dump();
            return true;
          };
          if (!meta) return unsupported("该后端不支持结构化执行计划: " + engine);

          ExtrasService ex(*sess, *meta);
          ExplainTree t = ex.explain_tree(sql);
          if (!t.ok) {
            nlohmann::json r;
            r["ok"] = false;
            r["engine"] = engine;
            if (!t.code.empty()) r["code"] = t.code;
            r["error"] = sanitize_error(t.error);
            *out = r.dump();
            return true;
          }

          // ExplainNode → JSON：cost/rows 缺省为 null（前端据此判断有没有）。
          std::function<nlohmann::json(const ExplainNode&)> node_json =
              [&](const ExplainNode& n) {
                nlohmann::json j;
                j["node"] = n.node;
                j["cost"] = n.has_cost ? nlohmann::json(n.cost)
                                       : nlohmann::json(nullptr);
                j["rows"] = n.has_rows ? nlohmann::json(n.rows)
                                       : nlohmann::json(nullptr);
                j["detail"] = n.detail;
                j["children"] = nlohmann::json::array();
                for (size_t i = 0; i < n.children.size(); ++i)
                  j["children"].push_back(node_json(n.children[i]));
                return j;
              };
          nlohmann::json r;
          r["ok"] = true;
          r["engine"] = engine;
          r["plan"] = node_json(t.root);
          r["warnings"] = t.warnings;
          *out = r.dump();
          return true;
        });
        return;
      }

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
      std::string database = json_get(body, "database");
      bool cascade = json_get_bool(body, "cascade");

      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind dk = sessions_.kind_of(id);
      run_async(resp, next, [sess, dk, op, kind_s, schema, name, new_name, database, cascade](std::string* out) {
        auto meta = make_metadata_provider(dk, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        meta->set_database(database);
        ObjectService os(*sess, *meta);
        ObjectKind kind = ObjectKind::Table;
        if (kind_s == "view") kind = ObjectKind::View;
        else if (kind_s == "sequence") kind = ObjectKind::Sequence;
        else if (kind_s == "index") kind = ObjectKind::Index;
        else if (kind_s == "procedure") kind = ObjectKind::Procedure;
        else if (kind_s == "function") kind = ObjectKind::Function;
        else if (kind_s == "database") kind = ObjectKind::Database;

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
      const std::string extra_opts = json_get(body, "extra_opts");
      const std::string dump_tool = json_get(body, "dump_tool");
      const std::string restore_tool = json_get(body, "restore_tool");
      if (json_get_bool(body, "masked", false) ||
          !json_get(body, "mask_template").empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"unsupported\",\"error\":"
            "\"官方工具备份不支持脱敏，请使用 /api/backup/dump_sql 或 /api/backup/uvb/write\"}");
        resp.end(); return;
      }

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
                             with_schema, with_data, tables, extra_opts,
                             dump_tool, restore_tool](std::string* out) {
        NativeBackupService svc(*sess, spec);
        NativeResult r;
        if (!restore_from.empty()) {
          r = svc.restore(schema, restore_from, nf, restore_tool);
        } else {
          NativeBackupOptions opt;
          opt.format = nf;
          opt.output = output;
          opt.with_schema = with_schema;
          opt.with_data = with_data;
          opt.tables = tables;
          opt.extra_opts = extra_opts;
          opt.dump_tool = dump_tool;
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
      // `dry_run` 是 `apply` 的反向别名：dry_run=true 只出脚本不落库。
      // 两个字段都给时以 dry_run 为准（它更不容易被误写）。
      if (body.find("\"dry_run\"") != std::string::npos)
        apply = !json_get_bool(body, "dry_run", false);
      bool with_structure = json_get_bool(body, "structure", true);
      bool with_data = json_get_bool(body, "data", true);
      const long long commit_batch2 = json_get_num(body, "commit_batch", 500);
      auto tables = json_get_array(body, "tables");
      const std::string where2 = json_get(body, "where");
      if (where2.find(';') != std::string::npos) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"where 不能包含分号\"}");
        resp.end();
        return;
      }
      std::map<std::string, std::string> column_map2;
      if (body.find("\"column_map\"") != std::string::npos) {
        try {
          nlohmann::json d = nlohmann::json::parse(body);
          auto cm = d.find("column_map");
          if (cm != d.end()) {
            if (!cm->is_object()) {
              resp.status(400).json_str(
                  "{\"ok\":false,\"error\":\"column_map 必须是对象\"}");
              resp.end();
              return;
            }
            for (auto it = cm->begin(); it != cm->end(); ++it) {
              if (!it.value().is_string()) {
                resp.status(400).json_str(
                    "{\"ok\":false,\"error\":\"column_map 的值必须是字符串\"}");
                resp.end();
                return;
              }
              column_map2[it.key()] = it.value().get<std::string>();
            }
          }
        } catch (const std::exception& e) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
              json_escape(e.what()) + "\"}");
          resp.end();
          return;
        }
      }

      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"need src and dst connections\"}");
        resp.end(); return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);
      run_async(resp, next, [s1, s2, k1, k2, src_schema, dst_schema, apply,
                             with_structure, with_data, tables, commit_batch2,
                             where2, column_map2](std::string* out) {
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
          opt.where = where2;
          opt.column_map = column_map2;
          DataSyncReport rep;
          if (!dsvc.diff(src_schema, dst_schema, opt, &rep, &err)) {
            *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
            return true;
          }
          data_script = rep.sql_script;
          inserts = rep.inserts; updates = rep.updates;
          if (apply && !rep.batches.empty()) {
            dsvc.apply_batches(rep.batches, &failures, &err,
                               static_cast<size_t>(commit_batch2));
          } else if (apply && !data_script.empty()) {
            dsvc.apply(data_script, &failures, &err, (size_t)commit_batch2);
          }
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

    // ---- 跨数据库传输模板：预览（表映射/字段自动映射/跨方言 DDL/脱敏规则）----
    app_.post("/api/transfer/template", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      std::string srcid = tf_str(doc, "src_connection_id",
                                 tf_str(doc, "source_connection_id"));
      std::string dstid = tf_str(doc, "dst_connection_id",
                                 tf_str(doc, "target_connection_id"));
      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"need src and dst connections\"}");
        resp.end(); return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);
      TransferPlanOptions opt;
      std::string perr;
      if (!tf_parse_plan_options(doc, &opt, &perr)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(perr) + "\"}");
        resp.end(); return;
      }
      const std::string save_as = tf_str(doc, "save_as",
                                         tf_str(doc, "save_name"));
      const std::string save_desc = tf_str(doc, "description");
      run_async(resp, next, [this, s1, s2, k1, k2, opt, save_as,
                             save_desc](std::string* out) {
        auto m1 = make_metadata_provider(k1, *s1);
        auto m2 = make_metadata_provider(k2, *s2);
        if (!m1 || !m2) { *out = kNoMetaJson; return true; }
        std::string err;
        TransferTemplate tmpl = build_transfer_template(k1, *m1, k2, *m2, opt, &err);
        if (tmpl.tables.empty()) {
          nlohmann::json e;
          e["ok"] = false;
          e["error"] = err.empty() ? "没有可传输的表" : err;
          *out = e.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
          return true;
        }
        nlohmann::json j;
        j["ok"] = true;
        j["template"] = tf_template_to_json(tmpl);
        if (!save_as.empty()) {
          std::string serr;
          if (!transfer_templates_.save(save_as, save_desc,
                                        transfer_template_serialize(tmpl), &serr)) {
            nlohmann::json e;
            e["ok"] = false;
            e["error"] = "保存模板失败: " + serr;
            *out = e.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
            return true;
          }
          j["saved_as"] = save_as;
        }
        size_t create_n = 0, existing_n = 0, col_n = 0, warn_n = 0;
        for (size_t i = 0; i < tmpl.tables.size(); ++i) {
          const TransferTableSpec& t = tmpl.tables[i];
          if (t.target_exists) ++existing_n; else ++create_n;
          col_n += t.columns.size();
          warn_n += t.warnings.size();
        }
        j["summary"] = {{"tables_total", tmpl.tables.size()},
                        {"create_tables", create_n},
                        {"existing_tables", existing_n},
                        {"columns_total", col_n},
                        {"warnings_total", warn_n}};
        *out = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        return true;
      });
    });

    // ---- 传输模板库（持久化 CRUD）----
    app_.get("/api/transfer/templates", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next) {
      std::string name = qparam(req, "name");
      if (!name.empty()) {
        std::string raw, desc;
        uint64_t updated = 0;
        if (!transfer_templates_.get(name, &raw, &desc, &updated)) {
          resp.status(404).json_str(
              "{\"ok\":false,\"code\":\"template_not_found\",\"error\":\"传输模板不存在\"}");
          resp.end(); return;
        }
        nlohmann::json j;
        try {
          j = {{"ok", true}, {"name", name}, {"description", desc},
               {"updated_at_ms", updated}, {"template", nlohmann::json::parse(raw)}};
        } catch (...) {
          j = {{"ok", false}, {"error", "模板文件损坏"}};
        }
        resp.json_str(j.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
        resp.end(); return;
      }
      auto items = transfer_templates_.list();
      nlohmann::json arr = nlohmann::json::array();
      for (size_t i = 0; i < items.size(); ++i) {
        arr.push_back({{"name", items[i].name},
                       {"description", items[i].description},
                       {"updated_at_ms", items[i].updated_at_ms},
                       {"source_schema", items[i].source_schema},
                       {"target_schema", items[i].target_schema},
                       {"source_backend", items[i].source_backend},
                       {"target_backend", items[i].target_backend},
                       {"tables_count", items[i].tables_count},
                       {"mask_enabled", items[i].mask_enabled}});
      }
      nlohmann::json j;
      j["ok"] = true;
      j["count"] = arr.size();
      j["templates"] = std::move(arr);
      j["storage"] = transfer_templates_.path();
      resp.json_str(j.dump(-1, ' ', false,
                           nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    app_.post("/api/transfer/templates", [this](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      const std::string name = tf_str(doc, "name");
      const std::string desc = tf_str(doc, "description");
      auto tit = doc.find("template");
      if (name.empty() || tit == doc.end() || !tit->is_object()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"需要 name 与 template 对象\"}");
        resp.end(); return;
      }
      TransferTemplate tmpl;
      std::string perr;
      if (!tf_template_from_json(*tit, &tmpl, &perr)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"模板内容无效: " +
            json_escape(perr) + "\"}");
        resp.end(); return;
      }
      std::string err;
      if (!transfer_templates_.save(name, desc,
                                    transfer_template_serialize(tmpl), &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json j;
      j["ok"] = true;
      j["name"] = name;
      j["saved"] = true;
      j["storage"] = transfer_templates_.path();
      resp.json_str(j.dump(-1, ' ', false,
                           nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    app_.post("/api/transfer/templates/delete", [this](uvcpp_web_request& req,
                                                       uvcpp_web_response& resp,
                                                       uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (...) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end(); return;
      }
      const std::string name = tf_str(doc, "name");
      if (name.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end(); return;
      }
      bool removed = false;
      std::string err;
      if (!transfer_templates_.remove(name, &removed, &err)) {
        resp.status(500).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json j;
      j["ok"] = true;
      j["name"] = name;
      j["removed"] = removed;
      resp.json_str(j.dump(-1, ' ', false,
                           nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    // ---- 跨数据库传输执行（传入确认/修改后的模板；支持百万行流式搬运）----
    app_.post("/api/transfer/apply", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      std::string srcid = tf_str(doc, "src_connection_id",
                                 tf_str(doc, "source_connection_id"));
      std::string dstid = tf_str(doc, "dst_connection_id",
                                 tf_str(doc, "target_connection_id"));
      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"need src and dst connections\"}");
        resp.end(); return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);
      bool apply = tf_bool(doc, "apply", true);
      if (doc.contains("dry_run") && doc["dry_run"].is_boolean())
        apply = !doc["dry_run"].get<bool>();
      bool has_tpl = doc.contains("template") && doc["template"].is_object();
      TransferTemplate tmpl;
      TransferPlanOptions popt;
      std::string perr;
      if (!has_tpl) {
        const std::string tname = tf_str(doc, "template_name",
                                         tf_str(doc, "saved_template"));
        if (!tname.empty()) {
          std::string raw;
          if (!transfer_templates_.get(tname, &raw)) {
            resp.status(400).json_str(
                "{\"ok\":false,\"code\":\"template_not_found\",\"error\":"
                "\"脱敏模板不存在: " + json_escape(tname) + "\"}");
            resp.end(); return;
          }
          if (!transfer_template_deserialize(raw, &tmpl, &perr)) {
            resp.status(400).json_str(
                "{\"ok\":false,\"code\":\"template_invalid\",\"error\":\"" +
                json_escape(perr) + "\"}");
            resp.end(); return;
          }
          has_tpl = true;
        }
      }
      if (has_tpl) {
        if (doc.contains("template") && doc["template"].is_object() &&
            !tf_template_from_json(doc["template"], &tmpl, &perr)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"" + json_escape(perr) + "\"}");
          resp.end(); return;
        }
        if (tmpl.source_schema.empty())
          tmpl.source_schema = tf_str(doc, "src_schema", tf_str(doc, "source_schema"));
        if (tmpl.target_schema.empty())
          tmpl.target_schema = tf_str(doc, "dst_schema", tf_str(doc, "target_schema"));
        if (doc.contains("truncate") && doc["truncate"].is_boolean())
          tmpl.truncate = doc["truncate"].get<bool>();
        if (doc.contains("where") && doc["where"].is_string()) {
          tmpl.where = doc["where"].get<std::string>();
          if (tmpl.where.find(';') != std::string::npos) {
            resp.status(400).json_str(
                "{\"ok\":false,\"error\":\"where 不能包含分号\"}");
            resp.end(); return;
          }
        }
        if (doc.contains("max_rows") && doc["max_rows"].is_number())
          tmpl.max_rows = static_cast<uint64_t>(std::max<long long>(
              0, tf_num(doc, "max_rows", static_cast<long long>(tmpl.max_rows))));
        if (doc.contains("batch_rows") && doc["batch_rows"].is_number())
          tmpl.batch_rows = static_cast<size_t>(std::max<long long>(
              1, std::min<long long>(10000, tf_num(doc, "batch_rows",
                                                    static_cast<long long>(tmpl.batch_rows)))));
        if (doc.contains("mask_salt") && doc["mask_salt"].is_string())
          tmpl.mask_salt = doc["mask_salt"].get<std::string>();
        if (doc.contains("mask") && doc["mask"].is_object()) {
          auto& m = doc["mask"];
          if (m.contains("salt") && m["salt"].is_string())
            tmpl.mask_salt = m["salt"].get<std::string>();
        }
        if (doc.contains("conflict")) {
          const std::string cf = tf_str(doc, "conflict");
          if (cf != "insert" && cf != "skip" && cf != "upsert" && cf != "replace") {
            resp.status(400).json_str(
                "{\"ok\":false,\"error\":\"conflict 必须是 insert / skip / upsert / replace\"}");
            resp.end(); return;
          }
          tmpl.conflict = cf;
        }
        if (doc.contains("verify_content") && doc["verify_content"].is_boolean())
          tmpl.verify_content = doc["verify_content"].get<bool>();
        if (doc.contains("verify_sample_rows") && doc["verify_sample_rows"].is_number())
          tmpl.verify_sample_rows = static_cast<size_t>(std::max<long long>(
              1, std::min<long long>(10000,
                  tf_num(doc, "verify_sample_rows",
                         static_cast<long long>(tmpl.verify_sample_rows)))));
        if (doc.contains("truncate") && doc["truncate"].is_boolean())
          tmpl.truncate = doc["truncate"].get<bool>();
      } else {
        if (!tf_parse_plan_options(doc, &popt, &perr)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"" + json_escape(perr) + "\"}");
          resp.end(); return;
        }
      }
      bool include_structure = has_tpl
          ? tf_bool(doc, "structure",
                    tf_bool(doc, "include_structure", tmpl.include_structure))
          : tf_bool(doc, "structure",
                    tf_bool(doc, "include_structure", popt.include_structure));
      bool include_data = has_tpl
          ? tf_bool(doc, "data", tf_bool(doc, "include_data", tmpl.include_data))
          : tf_bool(doc, "data", tf_bool(doc, "include_data", popt.include_data));
      const bool continue_on_error = tf_bool(doc, "continue_on_error", false);
      bool verify = tf_bool(doc, "verify", true);
      const bool async_mode = tf_bool(doc, "async",
                                      tf_bool(doc, "background", false));
      const std::string req_job_id = tf_str(doc, "job_id", tf_str(doc, "id"));
      if (async_mode && apply) {
        std::string jerr;
        auto job = transfer_job_create(req_job_id, &jerr);
        if (!job) {
          resp.status(400).json_str(
              "{\"ok\":false,\"code\":\"job_conflict\",\"error\":\"" +
              json_escape(jerr) + "\"}");
          resp.end(); return;
        }
        const std::string jobs_dir = transfer_jobs_path();
        tf_ensure_jobs_dir(jobs_dir);
        if (has_tpl) {
          uint64_t est = 0;
          for (size_t i = 0; i < tmpl.tables.size(); ++i)
            est += tmpl.tables[i].rows_estimate;
          job->set_tables_total(tmpl.tables.size());
          job->set_total_estimate(est);
          tf_save_job_meta(jobs_dir, job->id(), tmpl, include_structure,
                           include_data, continue_on_error, verify, srcid, dstid);
        }
        tf_save_job_state(jobs_dir, job->snapshot(), {});
        start_transfer_job_worker(job, s1, s2, k1, k2, tmpl, has_tpl, popt,
                                  include_structure, include_data,
                                  continue_on_error, verify, {}, srcid, dstid);
        nlohmann::json j;
        j["ok"] = true;
        j["accepted"] = true;
        j["job_id"] = job->id();
        j["state"] = "running";
        resp.json_str(j.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
        resp.end();
        return;
      }
      run_async(resp, next, [s1, s2, k1, k2, has_tpl, tmpl, popt, apply,
                             include_structure, include_data, continue_on_error,
                             verify](std::string* out) {
        auto m1 = make_metadata_provider(k1, *s1);
        auto m2 = make_metadata_provider(k2, *s2);
        if (!m1 || !m2) { *out = kNoMetaJson; return true; }
        TransferTemplate t = tmpl;
        if (!has_tpl) {
          std::string berr;
          t = build_transfer_template(k1, *m1, k2, *m2, popt, &berr);
          if (t.tables.empty()) {
            nlohmann::json e;
            e["ok"] = false;
            e["error"] = berr.empty() ? "没有可传输的表" : berr;
            *out = e.dump();
            return true;
          }
        }
        t.include_structure = include_structure;
        t.include_data = include_data;
        // 后端标识以实际连接为准（避免模板手改后与目标方言不一致）
        t.source_backend = to_string(k1);
        t.target_backend = to_string(k2);
        if (k1 == DbKind::MariaDB) t.source_backend = "mysql";
        if (k2 == DbKind::MariaDB) t.target_backend = "mysql";
        if (!apply) {
          nlohmann::json j;
          j["ok"] = true;
          j["applied"] = false;
          j["dry_run"] = true;
          j["template"] = tf_template_to_json(t);
          *out = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
          return true;
        }
        std::string ddl;
        TransferApplyReport rep = apply_transfer(
            k1, *s1, *m1, k2, *s2, *m2, t, include_structure, include_data,
            continue_on_error, verify, &ddl);
        nlohmann::json j = tf_apply_report_to_json(rep);
        j["structure_ddl"] = sanitize_error(ddl);
        *out = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        return true;
      });
    });

    // ---- 传输后台任务：状态查询 / 取消 / 断点续传 ----

    // GET /api/transfer/status?id=xfN
    app_.get("/api/transfer/status", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      std::string id = qparam(req, "id");
      if (id.empty()) id = qparam(req, "job_id");
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 id\"}");
        resp.end(); return;
      }
      auto job = transfer_job_lookup(id);
      if (!job) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"未知的 job_id\"}");
        resp.end(); return;
      }
      TransferJob::Snapshot sn = job->snapshot();
      nlohmann::json j = tf_job_status_json(sn, nullptr, false);
      resp.json_str(j.dump(-1, ' ', false,
                           nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    // GET /api/transfer/jobs —— 当前进程内任务列表（含最近完成的）
    app_.get("/api/transfer/jobs", [this](uvcpp_web_request&,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next) {
      nlohmann::json arr = nlohmann::json::array();
      {
        std::lock_guard<std::mutex> lk(transfer_jobs_mu_);
        for (auto it = transfer_jobs_.begin(); it != transfer_jobs_.end(); ++it) {
          TransferJob::Snapshot sn = it->second->snapshot();
          nlohmann::json j = tf_job_status_json(sn, nullptr, false);
          // 列表不带完整 result，避免响应过大
          j.erase("result");
          arr.push_back(std::move(j));
        }
      }
      nlohmann::json out;
      out["ok"] = true;
      out["count"] = arr.size();
      out["jobs"] = std::move(arr);
      resp.json_str(out.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    // POST /api/transfer/cancel {"id":"xfN"}
    app_.post("/api/transfer/cancel", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (...) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end(); return;
      }
      std::string id = tf_str(doc, "id", tf_str(doc, "job_id"));
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 id\"}");
        resp.end(); return;
      }
      auto job = transfer_job_lookup(id);
      if (!job) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"未知的 job_id\"}");
        resp.end(); return;
      }
      TransferJob::Snapshot before = job->snapshot();
      if (before.state == "done" || before.state == "failed" ||
          before.state == "cancelled") {
        nlohmann::json j;
        j["ok"] = true;
        j["job_id"] = id;
        j["state"] = before.state;
        j["cancel_requested"] = before.cancel_requested;
        j["already_finished"] = true;
        resp.json_str(j.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
        resp.end(); return;
      }
      job->request_cancel();
      // 立刻落盘 cancel_requested 标记（checkpoint 沿用最近一次状态文件）
      std::map<std::string, TransferTableCheckpoint> cp;
      {
        const std::string dir = transfer_jobs_path();
        std::string raw;
        if (tf_read_file(dir + "/" + id + ".state.json", &raw)) {
          try {
            nlohmann::json st = nlohmann::json::parse(raw);
            if (st.contains("checkpoint"))
              tf_checkpoint_from_json(st["checkpoint"], &cp);
          } catch (...) {}
        }
        tf_save_job_state(dir, job->snapshot(), cp);
      }
      nlohmann::json j;
      j["ok"] = true;
      j["job_id"] = id;
      j["state"] = job->snapshot().state;
      j["cancel_requested"] = true;
      resp.json_str(j.dump(-1, ' ', false,
                           nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    // POST /api/transfer/resume {"id":"xfN", "src_connection_id"?, "dst_connection_id"?}
    app_.post("/api/transfer/resume", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (...) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end(); return;
      }
      std::string id = tf_str(doc, "id", tf_str(doc, "job_id"));
      if (id.empty() || !tf_valid_job_id(id)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少或非法 job_id\"}");
        resp.end(); return;
      }
      {
        std::lock_guard<std::mutex> lk(transfer_jobs_mu_);
        auto it = transfer_jobs_.find(id);
        if (it != transfer_jobs_.end() && it->second->snapshot().state == "running") {
          resp.status(409).json_str(
              "{\"ok\":false,\"code\":\"running\",\"error\":\"任务正在运行，不能重复续传\"}");
          resp.end(); return;
        }
      }
      const std::string dir = transfer_jobs_path();
      std::string meta_raw, state_raw;
      if (!tf_read_file(dir + "/" + id + ".meta.json", &meta_raw) ||
          !tf_read_file(dir + "/" + id + ".state.json", &state_raw)) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"找不到该任务的模板或检查点，无法续传\"}");
        resp.end(); return;
      }
      nlohmann::json meta, st;
      try {
        meta = nlohmann::json::parse(meta_raw);
        st = nlohmann::json::parse(state_raw);
      } catch (...) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"任务模板/检查点文件损坏\"}");
        resp.end(); return;
      }
      const std::string stored_state = tf_str(st, "state", "running");
      if (stored_state == "done") {
        resp.status(409).json_str(
            "{\"ok\":false,\"code\":\"already_done\",\"error\":\"任务已完成，无需续传\"}");
        resp.end(); return;
      }
      TransferTemplate tmpl;
      std::string perr;
      auto tit = meta.find("template");
      if (tit == meta.end() || !tf_template_from_json(*tit, &tmpl, &perr)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"任务模板无效: " +
            json_escape(perr) + "\"}");
        resp.end(); return;
      }
      std::map<std::string, TransferTableCheckpoint> cp;
      if (st.contains("checkpoint")) tf_checkpoint_from_json(st["checkpoint"], &cp);
      bool include_structure = tf_bool(meta, "include_structure", tmpl.include_structure);
      bool include_data = tf_bool(meta, "include_data", tmpl.include_data);
      bool continue_on_error = tf_bool(meta, "continue_on_error", false);
      bool verify = tf_bool(meta, "verify", true);

      std::string srcid = tf_str(doc, "src_connection_id",
                                 tf_str(doc, "source_connection_id",
                                        tf_str(meta, "src_connection_id")));
      std::string dstid = tf_str(doc, "dst_connection_id",
                                 tf_str(doc, "target_connection_id",
                                        tf_str(meta, "dst_connection_id")));
      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"需要提供有效的 src_connection_id 与 dst_connection_id"
            "（服务重启后请重新连接源/目标库再续传）\"}");
        resp.end(); return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);
      // 后端需与模板一致（MariaDB 归一为 mysql）
      auto norm_be = [](DbKind k) {
        std::string b = to_string(k);
        return b == "mariadb" ? std::string("mysql") : b;
      };
      if (!tmpl.source_backend.empty() && tmpl.source_backend != norm_be(k1)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"源连接后端与任务模板不一致\"}");
        resp.end(); return;
      }
      if (!tmpl.target_backend.empty() && tmpl.target_backend != norm_be(k2)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"目标连接后端与任务模板不一致\"}");
        resp.end(); return;
      }

      // 重建任务进度（从 checkpoint 汇总已完成/已写入行数）
      size_t done_tables = 0;
      uint64_t sum_rr = 0, sum_rw = 0, total_est = 0;
      for (size_t i = 0; i < tmpl.tables.size(); ++i) {
        total_est += tmpl.tables[i].rows_estimate;
        auto cit = cp.find(tmpl.tables[i].source_table);
        if (cit != cp.end()) {
          sum_rr += cit->second.rows_read;
          sum_rw += cit->second.rows_written;
          if (cit->second.done) ++done_tables;
        }
      }
      auto job = std::make_shared<TransferJob>(id);
      job->restore_elapsed_and_state("running", "", 0, tmpl.tables.size(),
                                     done_tables, sum_rr, sum_rw, total_est,
                                     0, 0, 0, "", {});
      {
        std::lock_guard<std::mutex> lk(transfer_jobs_mu_);
        transfer_jobs_[id] = job;
      }
      tf_save_job_meta(dir, id, tmpl, include_structure, include_data,
                       continue_on_error, verify, srcid, dstid);
      tf_save_job_state(dir, job->snapshot(), cp);
      start_transfer_job_worker(job, s1, s2, k1, k2, tmpl, true,
                                TransferPlanOptions(), include_structure,
                                include_data, continue_on_error, verify, cp,
                                srcid, dstid);
      nlohmann::json j;
      j["ok"] = true;
      j["accepted"] = true;
      j["resumed"] = true;
      j["job_id"] = id;
      j["state"] = "running";
      j["tables_done"] = done_tables;
      j["rows_read"] = sum_rr;
      j["rows_written"] = sum_rw;
      resp.json_str(j.dump(-1, ' ', false,
                           nlohmann::json::error_handler_t::replace));
      resp.end();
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
      const bool streaming = json_get_bool(body, "streaming", true);
      const long long stream_chunk_rows =
          json_get_num(body, "stream_chunk_rows", 2000);
      auto tables = json_get_array(body, "tables");
      const std::string conflict = json_get(body, "conflict");   // "" | "delete_insert"
      const long long commit_batch = json_get_num(body, "commit_batch", 500);
      const std::string where = json_get(body, "where");
      if (where.find(';') != std::string::npos) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"where 不能包含分号\"}");
        resp.end();
        return;
      }
      std::map<std::string, std::string> column_map;
      std::map<std::string, std::string> table_map;
      bool auto_column_map = false;
      if (body.find("\"column_map\"") != std::string::npos ||
          body.find("\"table_map\"") != std::string::npos ||
          body.find("\"auto_column_map\"") != std::string::npos) {
        try {
          nlohmann::json d = nlohmann::json::parse(body);
          auto cm = d.find("column_map");
          if (cm != d.end()) {
            if (!cm->is_object()) {
              resp.status(400).json_str(
                  "{\"ok\":false,\"error\":\"column_map 必须是对象\"}");
              resp.end();
              return;
            }
            for (auto it = cm->begin(); it != cm->end(); ++it) {
              if (!it.value().is_string()) {
                resp.status(400).json_str(
                    "{\"ok\":false,\"error\":\"column_map 的值必须是字符串\"}");
                resp.end();
                return;
              }
              column_map[it.key()] = it.value().get<std::string>();
            }
          }
          auto tmit = d.find("table_map");
          if (tmit != d.end() && tmit->is_object()) {
            for (auto it = tmit->begin(); it != tmit->end(); ++it) {
              if (!it.value().is_string()) {
                resp.status(400).json_str(
                    "{\"ok\":false,\"error\":\"table_map 的值必须是字符串\"}");
                resp.end();
                return;
              }
              table_map[it.key()] = it.value().get<std::string>();
            }
          }
          auto amit = d.find("auto_column_map");
          if (amit != d.end() && amit->is_boolean())
            auto_column_map = amit->get<bool>();
        } catch (const std::exception& e) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
              json_escape(e.what()) + "\"}");
          resp.end();
          return;
        }
      }

      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"need src and dst connections\"}");
        resp.end(); return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);
      run_async(resp, next, [s1, s2, k1, k2, src_schema, dst_schema, apply,
                             include_deletes, tables, conflict, commit_batch,
                             where, column_map, table_map,
                             auto_column_map, streaming,
                             stream_chunk_rows](std::string* out) {
        auto m1 = make_metadata_provider(k1, *s1);
        auto m2 = make_metadata_provider(k2, *s2);
        if (!m1 || !m2) { *out = kNoMetaJson; return true; }
        DataSyncService svc(*s1, *m1, *s2, *m2);
        DataSyncOptions opt;
        opt.tables = tables;
        opt.include_deletes = include_deletes;
        opt.where = where;
        opt.column_map = column_map;
        opt.table_map = table_map;
        opt.auto_column_map = auto_column_map;
        if (conflict == "delete_insert") opt.conflict = ConflictMode::DeleteInsert;
        opt.streaming = streaming;
        if (stream_chunk_rows > 0)
          opt.stream_chunk_rows = static_cast<size_t>(stream_chunk_rows);
        std::vector<std::string> failures;
        std::string batch_err;
        bool streamed_applied = false;
        if (apply && opt.streaming && opt.conflict == ConflictMode::Update) {
          opt.on_batches = [&svc, &failures, &batch_err, &streamed_applied,
                            commit_batch](const std::vector<DataSyncBatch>& bs) -> bool {
            std::string e;
            bool ok = svc.apply_batches(bs, &failures, &e,
                                        static_cast<size_t>(commit_batch));
            if (!ok && batch_err.empty()) batch_err = e;
            streamed_applied = true;
            return failures.empty() && ok;
          };
        }
        DataSyncReport rep;
        std::string err;
        if (!svc.diff(src_schema, dst_schema, opt, &rep, &err)) {
          if (err.empty()) err = batch_err;
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return true;
        }
        if (apply && !rep.batches.empty()) {
          svc.apply_batches(rep.batches, &failures, &err,
                            static_cast<size_t>(commit_batch));
        } else if (apply && !streamed_applied && !rep.sql_script.empty()) {
          svc.apply(rep.sql_script, &failures, &err, (size_t)commit_batch);
        }

        std::ostringstream o;
        o << "{\"ok\":" << ((!apply || failures.empty()) ? "true" : "false")
          << ",\"rows_compared\":" << rep.rows_compared
          << ",\"inserts\":" << rep.inserts
          << ",\"updates\":" << rep.updates
          << ",\"deletes\":" << rep.deletes
          << ",\"streaming\":" << (streaming ? "true" : "false")
          << ",\"script_truncated\":" << (rep.script_truncated ? "true" : "false")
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

    // ---- 智能同步（结构 + 数据自动同步，自适应限速/暂停/并发，完成后二次差异比对）----
    app_.post("/api/sync/smart", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string srcid = json_get(body, "src_connection_id");
      std::string dstid = json_get(body, "dst_connection_id");
      if (srcid.empty()) srcid = json_get(body, "source_connection_id");
      if (dstid.empty()) dstid = json_get(body, "target_connection_id");
      auto* s1 = sessions_.get(srcid);
      auto* s2 = sessions_.get(dstid);
      if (!s1 || !s2) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"need src and dst connections\"}");
        resp.end();
        return;
      }
      const DbKind k1 = sessions_.kind_of(srcid);
      const DbKind k2 = sessions_.kind_of(dstid);

      SmartSyncOptions opt;
      opt.source_schema = json_get(body, "src_schema");
      opt.target_schema = json_get(body, "dst_schema");
      opt.tables = json_get_array(body, "tables");
      opt.include_structure = json_get_bool(
          body, "structure",
          json_get_bool(body, "include_structure", true));
      opt.include_data =
          json_get_bool(body, "data", json_get_bool(body, "include_data", true));
      opt.include_deletes = json_get_bool(body, "include_deletes", false);
      opt.include_drops = json_get_bool(body, "include_drops", false);
      opt.apply = json_get_bool(body, "apply", false);
      if (body.find("\"dry_run\"") != std::string::npos)
        opt.apply = !json_get_bool(body, "dry_run", false);
      opt.verify_after = json_get_bool(body, "verify_after", true);
      opt.continue_on_error = json_get_bool(body, "continue_on_error", false);
      opt.adaptive = json_get_bool(body, "adaptive", true);
      opt.where = json_get(body, "where");
      if (opt.where.find(';') != std::string::npos) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"where 不能包含分号\"}");
        resp.end();
        return;
      }

      nlohmann::json jb;
      bool jb_ok = true;
      try {
        jb = nlohmann::json::parse(body);
      } catch (...) {
        jb_ok = false;
      }
      if (jb_ok && jb.is_object()) {
        auto cm = jb.find("column_map");
        if (cm != jb.end()) {
          if (!cm->is_object()) {
            resp.status(400).json_str(
                "{\"ok\":false,\"error\":\"column_map 必须是对象\"}");
            resp.end();
            return;
          }
          for (auto it = cm->begin(); it != cm->end(); ++it) {
            if (!it.value().is_string()) {
              resp.status(400).json_str(
                  "{\"ok\":false,\"error\":\"column_map 的值必须是字符串\"}");
              resp.end();
              return;
            }
            opt.column_map[it.key()] = it.value().get<std::string>();
          }
        }
        auto tmit = jb.find("table_map");
        if (tmit != jb.end() && tmit->is_object()) {
          for (auto it = tmit->begin(); it != tmit->end(); ++it)
            if (it.value().is_string())
              opt.table_map[it.key()] = it.value().get<std::string>();
        }
        if (jb.contains("auto_column_map") && jb["auto_column_map"].is_boolean())
          opt.auto_column_map = jb["auto_column_map"].get<bool>();
      }
      auto jnum = [&](const char* key, double def) -> double {
        if (!jb_ok || !jb.is_object()) return def;
        auto it = jb.find(key);
        if (it == jb.end() || !it->is_number()) return def;
        return it->get<double>();
      };
      opt.max_rows_per_table = static_cast<size_t>(
          std::max<long long>(1, json_get_num(body, "max_rows_per_table",
                                              json_get_num(body, "max_rows", 1000000))));
      opt.commit_batch = static_cast<size_t>(
          std::max<long long>(0, json_get_num(body, "commit_batch", 500)));
      opt.max_cpu_percent = jnum("max_cpu_percent", opt.max_cpu_percent);
      opt.min_free_mem_mb = jnum("min_free_mem_mb", opt.min_free_mem_mb);
      opt.max_io_util_percent =
          jnum("max_io_util_percent", opt.max_io_util_percent);
      opt.min_batch_size = static_cast<size_t>(
          std::max<long long>(1, json_get_num(body, "min_batch_size",
                                              static_cast<long long>(opt.min_batch_size))));
      opt.max_batch_size = static_cast<size_t>(
          std::max<long long>(1, json_get_num(body, "max_batch_size",
                                              static_cast<long long>(opt.max_batch_size))));
      opt.initial_batch_size = static_cast<size_t>(
          std::max<long long>(0, json_get_num(body, "initial_batch_size",
                                              static_cast<long long>(opt.initial_batch_size))));
      opt.min_concurrency = static_cast<size_t>(
          std::max<long long>(1, json_get_num(body, "min_concurrency",
                                              static_cast<long long>(opt.min_concurrency))));
      opt.max_concurrency = static_cast<size_t>(
          std::max<long long>(1, json_get_num(body, "max_concurrency",
                                              static_cast<long long>(opt.max_concurrency))));
      opt.initial_concurrency = static_cast<size_t>(
          std::max<long long>(0, json_get_num(body, "initial_concurrency",
                                              static_cast<long long>(opt.initial_concurrency))));
      if (opt.initial_concurrency == 0) opt.initial_concurrency = 1;
      opt.latency_slow_factor =
          jnum("latency_slow_factor", opt.latency_slow_factor);
      opt.latency_fast_factor =
          jnum("latency_fast_factor", opt.latency_fast_factor);
      opt.slow_threshold_ms_per_row =
          jnum("slow_threshold_ms_per_row", opt.slow_threshold_ms_per_row);
      opt.pause_ms = static_cast<size_t>(
          std::max<long long>(0, json_get_num(body, "pause_ms",
                                              static_cast<long long>(opt.pause_ms))));
      opt.max_pause_ms_total = static_cast<uint64_t>(
          std::max<long long>(0, json_get_num(body, "max_pause_ms_total",
                                              static_cast<long long>(opt.max_pause_ms_total))));

      auto is_local_host = [](const std::string& host, DbKind kind) {
        if (kind == DbKind::SQLite) return true;
        return host.empty() || host == "127.0.0.1" || host == "localhost" ||
               host == "::1" || host == "0.0.0.0";
      };
      const ConnectionSpec sspec = sessions_.spec_of(srcid);
      const ConnectionSpec dspec = sessions_.spec_of(dstid);
      opt.source_local = body.find("\"source_local\"") != std::string::npos
                             ? json_get_bool(body, "source_local", false)
                             : is_local_host(sspec.host, k1);
      opt.target_local = body.find("\"target_local\"") != std::string::npos
                             ? json_get_bool(body, "target_local", false)
                             : is_local_host(dspec.host, k2);

      if (opt.adaptive && opt.max_concurrency > 1) {
        opt.open_target_extra = [this, dstid]() -> std::unique_ptr<DbSession> {
          const ConnectionSpec spec = sessions_.effective_spec_of(dstid);
          auto sess = make_session(spec.kind);
          if (!sess) return nullptr;
          const int timeout_ms = std::max(
              1000, static_cast<int>(spec.connect_timeout_sec) * 1000);
          OpenSessionResult rr =
              open_session_with_timeout(std::move(sess), spec, timeout_ms);
          if (!rr.ok || !rr.session) return nullptr;
          return std::move(rr.session);
        };
      }

      run_async(resp, next, [s1, s2, k1, k2, opt](std::string* out) {
        auto unsupported_kind = [](DbKind k) {
          return k == DbKind::Redis || k == DbKind::MongoDB ||
                 k == DbKind::Snowflake;
        };
        if (unsupported_kind(k1) || unsupported_kind(k2)) {
          *out = "{\"ok\":false,\"code\":\"unsupported\","
                 "\"error\":\"智能同步不支持 Redis / MongoDB / Snowflake 后端\"}";
          return true;
        }
        auto m1 = make_metadata_provider(k1, *s1);
        auto m2 = make_metadata_provider(k2, *s2);
        if (!m1 || !m2) {
          *out = kNoMetaJson;
          return true;
        }
        SmartSyncReport r =
            run_smart_sync(k1, *s1, *m1, k2, *s2, *m2, opt);
        std::ostringstream o;
        o << "{\"ok\":" << (r.ok ? "true" : "false")
          << ",\"code\":\"" << json_escape(r.code) << "\""
          << ",\"error\":\"" << json_escape(r.error) << "\""
          << ",\"applied\":" << (r.applied ? "true" : "false")
          << ",\"dry_run\":" << (r.dry_run ? "true" : "false")
          << ",\"source_schema\":\"" << json_escape(r.source_schema) << "\""
          << ",\"target_schema\":\"" << json_escape(r.target_schema) << "\""
          << ",\"structure_changes\":" << r.structure_changes
          << ",\"structure_applied\":" << (r.structure_applied ? "true" : "false")
          << ",\"structure_script\":\"" << json_escape(r.structure_script) << "\""
          << ",\"verify_structure_changes\":" << r.verify_structure_changes
          << ",\"verify_structure_ok\":"
          << (r.verify_structure_ok ? "true" : "false")
          << ",\"verify_skipped\":" << (r.verify_skipped ? "true" : "false")
          << ",\"verify_ok\":" << (r.verify_ok ? "true" : "false")
          << ",\"verify_rows_compared\":" << r.verify_rows_compared
          << ",\"verify_mismatches\":" << r.verify_mismatches
          << ",\"tables_total\":" << r.tables_total
          << ",\"tables_synced\":" << r.tables_synced
          << ",\"rows_compared\":" << r.rows_compared
          << ",\"rows_written\":" << r.rows_written
          << ",\"rows_failed\":" << r.rows_failed
          << ",\"inserts\":" << r.inserts
          << ",\"updates\":" << r.updates
          << ",\"deletes\":" << r.deletes
          << ",\"elapsed_ms\":" << r.elapsed_ms
          << ",\"adaptive\":{\"enabled\":"
          << (r.adaptive.enabled ? "true" : "false")
          << ",\"source_local\":"
          << (r.adaptive.source_local ? "true" : "false")
          << ",\"target_local\":"
          << (r.adaptive.target_local ? "true" : "false")
          << ",\"initial_batch_size\":" << r.adaptive.initial_batch_size
          << ",\"final_batch_size\":" << r.adaptive.final_batch_size
          << ",\"initial_concurrency\":" << r.adaptive.initial_concurrency
          << ",\"final_concurrency\":" << r.adaptive.final_concurrency
          << ",\"batches\":" << r.adaptive.batches
          << ",\"pauses\":" << r.adaptive.pauses
          << ",\"total_pause_ms\":" << r.adaptive.total_pause_ms
          << ",\"throttles\":" << r.adaptive.throttles
          << ",\"avg_latency_ms_per_row\":"
          << r.adaptive.avg_latency_ms_per_row
          << ",\"max_latency_ms\":" << r.adaptive.max_latency_ms
          << ",\"last_per_row_ms\":" << r.adaptive.last_per_row_ms
          << ",\"last_cpu_percent\":" << r.adaptive.last_cpu_percent
          << ",\"last_mem_available_mb\":" << r.adaptive.last_mem_available_mb
          << ",\"last_io_util_percent\":" << r.adaptive.last_io_util_percent
          << ",\"last_load1\":" << r.adaptive.last_load1
          << ",\"metrics_valid\":"
          << (r.adaptive.metrics_valid ? "true" : "false")
          << ",\"throttle_reason\":\""
          << json_escape(r.adaptive.throttle_reason) << "\"}"
          << ",\"tables\":[";
        for (size_t i = 0; i < r.tables.size(); ++i) {
          if (i) o << ',';
          const SmartTableResult& tr = r.tables[i];
          o << "{\"table\":\"" << json_escape(tr.table) << "\""
            << ",\"ok\":" << (tr.ok ? "true" : "false")
            << ",\"error\":\"" << json_escape(tr.error) << "\""
            << ",\"rows_compared\":" << tr.rows_compared
            << ",\"inserts\":" << tr.inserts
            << ",\"updates\":" << tr.updates
            << ",\"deletes\":" << tr.deletes
            << ",\"rows_written\":" << tr.rows_written
            << ",\"verify_mismatches\":" << tr.verify_mismatches
            << ",\"elapsed_ms\":" << tr.elapsed_ms << "}";
        }
        o << "],\"warnings\":[";
        for (size_t i = 0; i < r.warnings.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(r.warnings[i]) << '"';
        }
        o << "],\"failures\":[";
        for (size_t i = 0; i < r.failures.size(); ++i) {
          if (i) o << ',';
          o << '"' << json_escape(r.failures[i]) << '"';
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
                                : (dk == DbKind::SQLite)
                                  ? ObjectCreator::Dialect::SQLite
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
          q.database = json_get(body, "database");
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
          // 结构化列对象（设计表新建页使用）：支持默认值 / 注释 / 自增 / 主键
          nlohmann::json jbody = nlohmann::json::parse(body, nullptr, false);
          bool structured_cols = false;
          if (!jbody.is_discarded() && jbody.find("columns") != jbody.end() && jbody["columns"].is_array()) {
            for (const auto& sp : jbody["columns"]) if (sp.is_object()) { structured_cols = true; break; }
          }
          if (structured_cols) {
            for (const auto& sp : jbody["columns"]) {
              if (!sp.is_object()) continue;
              auto sval = [&sp](const char* key) -> std::string {
                auto it = sp.find(key);
                return (it != sp.end() && it->is_string()) ? it->get<std::string>() : std::string();
              };
              auto bval = [&sp](const char* key, bool def) -> bool {
                auto it = sp.find(key);
                return (it != sp.end() && it->is_boolean()) ? it->get<bool>() : def;
              };
              CreateTableColumn c;
              c.name = sval("name");
              c.type = sval("type");
              c.not_null = bval("not_null", false);
              c.auto_increment = bval("auto_increment", false);
              c.default_value = sval("default_value");
              if (c.default_value.empty()) c.default_value = sval("default");
              c.comment = sval("comment");
              c.primary_key = bval("primary_key", false);
              if (!c.name.empty()) q.columns.push_back(std::move(c));
            }
          } else {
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
          }
          if (preview) { r.ok = true; r.sql = ObjectCreator::build_create_table(q, dialect); }
          else r = oc.create_table(q);
        } else if (kind == "view") {
          CreateViewRequest q;
          q.database = json_get(body, "database");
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
          const std::string ts_name = json_get(body, "name");
          const std::string ts_path = json_get(body, "path");
          if (preview) {
            if (ts_name.empty() || ts_path.empty()) {
              r = {false, "", "表空间名和路径不能为空"};
            } else if (dialect == ObjectCreator::Dialect::MySQL) {
              r.ok = true;
              r.sql = ObjectCreator::build_create_tablespace_mysql(
                  ts_name, ts_path);
            } else if (dialect == ObjectCreator::Dialect::Oracle) {
              r.ok = true;
              r.sql = ObjectCreator::build_create_tablespace_oracle(
                  ts_name, ts_path);
            } else if (dialect == ObjectCreator::Dialect::SQLServer) {
              ResultSet db = sess->query("SELECT DB_NAME()");
              if (!db.ok) {
                r = {false, "", db.error};
              } else {
                std::string db_name;
                if (!db.rows.empty() && !db.rows[0].empty())
                  db_name = db.rows[0][0] == "\\N" ? "" : db.rows[0][0];
                if (db_name.empty()) {
                  r = {false, "", "无法获取 SQL Server 当前数据库名"};
                } else {
                  r.ok = true;
                  r.sql = ObjectCreator::build_create_tablespace_mssql(
                      db_name, ts_name, ts_path);
                }
              }
            } else {
              r = {false, "",
                   "当前后端不支持表空间创建（仅支持 MySQL / Oracle / SQL Server）"};
            }
          } else {
            r = oc.create_tablespace(ts_name, ts_path);
          }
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
    register_favorite_routes();
    register_snippet_routes();
    register_profile_routes();
    register_security_routes();
    register_server_routes();
    register_auth_routes();
    register_terminal_routes();
    register_meta_extra_routes();
    register_mask_template_routes();
    register_governance_routes();
    register_mcp_route();
    register_monitor_routes();
    register_maintenance_routes();
    register_routine_routes();
    register_batch_edit_routes();
    register_bi_routes();
    register_model_routes();

    std::string conn_err;
    if (!connections_.load(&conn_err)) {
      std::fprintf(stderr, "uvcat: connections.json 读取失败: %s\n",
                   conn_err.c_str());
    } else if (!conn_err.empty()) {
      std::fprintf(stderr, "uvcat: connections.json: %s\n",
                   conn_err.c_str());
    }

    std::string fav_err;
    if (!favorites_.load(&fav_err)) {
      std::fprintf(stderr, "uvcat: favorites.json 读取失败: %s\n",
                   fav_err.c_str());
    } else if (!fav_err.empty()) {
      std::fprintf(stderr, "uvcat: favorites.json: %s\n", fav_err.c_str());
    }

    std::string snip_err;
    if (!snippets_.load(&snip_err)) {
      std::fprintf(stderr, "uvcat: snippets.json 读取失败: %s\n",
                   snip_err.c_str());
    } else if (!snip_err.empty()) {
      std::fprintf(stderr, "uvcat: snippets.json: %s\n", snip_err.c_str());
    }

    std::string prof_err;
    if (!profiles_.load(&prof_err)) {
      std::fprintf(stderr, "uvcat: profiles.json 读取失败: %s\n",
                   prof_err.c_str());
    }
    std::string tmpl_err;
    if (!templates_.load(&tmpl_err)) {
      std::fprintf(stderr, "uvcat: mask_templates.json 读取失败: %s\n",
                   tmpl_err.c_str());
    }
    std::string sec_err;
    if (!security_.load(&sec_err)) {
      std::fprintf(stderr, "uvcat: security.json 读取失败: %s\n",
                   sec_err.c_str());
    }
    std::string ak_err;
    if (!api_keys_.load(&ak_err))
      std::fprintf(stderr, "uvcat: api_keys.json 读取失败: %s\n", ak_err.c_str());
    std::string ap_err;
    if (!approvals_.load(&ap_err))
      std::fprintf(stderr, "uvcat: approvals.json 读取失败: %s\n", ap_err.c_str());
    std::string au_err;
    if (!audit_.load(&au_err))
      std::fprintf(stderr, "uvcat: audit.jsonl 读取失败: %s\n", au_err.c_str());
    std::string log_err;
    if (!logs_.load(&log_err))
      std::fprintf(stderr, "uvcat: logs.jsonl 读取失败: %s\n", log_err.c_str());
    std::string sk_err;
    if (!skills_.load(&sk_err))
      std::fprintf(stderr, "uvcat: skills.json 读取失败: %s\n", sk_err.c_str());
    std::string bi_err;
    if (!bi_.load(&bi_err)) {
      std::fprintf(stderr, "uvcat: bi.json 读取失败: %s\n", bi_err.c_str());
    }
    std::string model_err;
    if (!models_.load(&model_err)) {
      std::fprintf(stderr, "uvcat: models.json 读取失败: %s\n",
                   model_err.c_str());
    }

    // ---- 元数据 API（对象树）----
    // 统一形式：GET /api/meta/<what>?connection_id=c1&schema=...&table=...
    register_metadata_routes();
    register_search_routes();
    register_quick_search_routes();
    register_edit_routes();
    register_alter_routes();
    register_alter_object_routes();
    register_complete_routes();
    register_backup_routes();
    register_table_export_sql_route();
    register_schedule_routes();
    register_import_routes();
    register_tx_routes();
    register_history_routes();
    register_admin_routes();

    // 历史在读回时只保留最后 capacity 条；坏行只提示，不阻塞启动。
    std::string hist_warn;
    if (!history_.load(&hist_warn)) {
      std::fprintf(stderr, "uvcat: history.jsonl 读取失败\n");
    } else if (!hist_warn.empty()) {
      std::fprintf(stderr, "uvcat: %s\n", hist_warn.c_str());
    }

    std::string sched_err;
    if (!schedule_.load(&sched_err)) {
      std::fprintf(stderr, "uvcat: schedules.json 读取失败: %s\n",
                   sched_err.c_str());
    }

    // 任务运行历史：只从文件尾部倒读，坏行只提示。
    std::string runs_warn;
    if (!task_runs_.load(&runs_warn)) {
      std::fprintf(stderr, "uvcat: task_runs.jsonl 读取失败\n");
    } else if (!runs_warn.empty()) {
      std::fprintf(stderr, "uvcat: %s\n", runs_warn.c_str());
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
  // ---------------- 传输后台任务注册表 / 工作线程 ----------------

  std::string transfer_jobs_path() const {
    return tf_jobs_dir(cfg_.data_dir);
  }

  std::shared_ptr<TransferJob> transfer_job_lookup(const std::string& id) {
    if (!tf_valid_job_id(id)) return nullptr;
    {
      std::lock_guard<std::mutex> lk(transfer_jobs_mu_);
      auto it = transfer_jobs_.find(id);
      if (it != transfer_jobs_.end()) return it->second;
    }
    const std::string dir = transfer_jobs_path();
    std::string raw;
    if (!tf_read_file(dir + "/" + id + ".state.json", &raw)) return nullptr;
    nlohmann::json j;
    try { j = nlohmann::json::parse(raw); }
    catch (...) { return nullptr; }
    if (!j.is_object()) return nullptr;
    auto job = std::make_shared<TransferJob>(id);
    std::vector<std::string> failures;
    if (j.contains("failures") && j["failures"].is_array())
      for (auto& x : j["failures"])
        if (x.is_string()) failures.push_back(x.get<std::string>());
    job->restore_elapsed_and_state(
        tf_str(j, "state", "failed"), tf_str(j, "current_table"),
        static_cast<size_t>(std::max<long long>(0, tf_num(j, "table_index", 0))),
        static_cast<size_t>(std::max<long long>(0, tf_num(j, "tables_total", 0))),
        static_cast<size_t>(std::max<long long>(0, tf_num(j, "tables_done", 0))),
        static_cast<uint64_t>(std::max<long long>(0, tf_num(j, "rows_read", 0))),
        static_cast<uint64_t>(std::max<long long>(0, tf_num(j, "rows_written", 0))),
        static_cast<uint64_t>(std::max<long long>(0, tf_num(j, "rows_total_estimate", 0))),
        j.contains("elapsed_ms") && j["elapsed_ms"].is_number()
            ? j["elapsed_ms"].get<double>() : 0.0,
        static_cast<uint64_t>(std::max<long long>(0, tf_num(j, "started_at_ms", 0))),
        static_cast<uint64_t>(std::max<long long>(0, tf_num(j, "finished_at_ms", 0))),
        tf_str(j, "error"), failures);
    std::string res;
    if (tf_read_file(dir + "/" + id + ".result.json", &res)) job->set_result_json(res);
    std::lock_guard<std::mutex> lk(transfer_jobs_mu_);
    transfer_jobs_[id] = job;
    return job;
  }

  std::shared_ptr<TransferJob> transfer_job_create(const std::string& requested,
                                                    std::string* err) {
    const std::string dir = transfer_jobs_path();
    tf_ensure_jobs_dir(dir);
    std::string id = requested;
    if (!id.empty()) {
      if (!tf_valid_job_id(id)) {
        if (err) *err = "非法 job_id（只允许字母/数字/_/-，长度 <= 80）";
        return nullptr;
      }
    } else {
      for (;;) {
        id = "xf" + std::to_string(++transfer_job_seq_);
        std::string dummy;
        if (!tf_read_file(dir + "/" + id + ".state.json", &dummy)) break;
      }
    }
    std::lock_guard<std::mutex> lk(transfer_jobs_mu_);
    if (transfer_jobs_.count(id) > 0) {
      auto sn = transfer_jobs_[id]->snapshot();
      if (sn.state == "running") {
        if (err) *err = "job_id 正在运行中: " + id;
        return nullptr;
      }
    }
    // 已存在同 id 的持久化记录时也拒绝（避免误覆盖历史结果）
    std::string old;
    if (!requested.empty() && tf_read_file(dir + "/" + id + ".state.json", &old)) {
      if (err) *err = "job_id 已存在: " + id;
      return nullptr;
    }
    auto job = std::make_shared<TransferJob>(id);
    transfer_jobs_[id] = job;
    return job;
  }

  void start_transfer_job_worker(std::shared_ptr<TransferJob> job,
                                 DbSession* s1, DbSession* s2, DbKind k1,
                                 DbKind k2, TransferTemplate tmpl, bool has_tpl,
                                 TransferPlanOptions popt, bool include_structure,
                                 bool include_data, bool continue_on_error,
                                 bool verify,
                                 std::map<std::string, TransferTableCheckpoint> ckpt_in,
                                 const std::string& srcid,
                                 const std::string& dstid) {
    const std::string jobs_dir = transfer_jobs_path();
    tf_ensure_jobs_dir(jobs_dir);
    auto* w = new uvcpp_work();
    w->init();
    w->queue_work(
        app_.loop(),
        [job, s1, s2, k1, k2, tmpl, has_tpl, popt, include_structure,
         include_data, continue_on_error, verify, ckpt_in, jobs_dir, srcid,
         dstid](uvcpp::uvcpp_work*) {
          if (job->cancel_requested()) {
            TransferApplyReport crep;
            crep.cancelled = true;
            crep.ok = false;
            crep.code = "cancelled";
            crep.error = "传输任务已取消，可调用 /api/transfer/resume 断点续传";
            job->finish(crep, std::string());
            tf_save_job_state(jobs_dir, job->snapshot(), ckpt_in);
            return;
          }
          auto m1 = make_metadata_provider(k1, *s1);
          auto m2 = make_metadata_provider(k2, *s2);
          if (!m1 || !m2) {
            job->fail("该后端暂不支持元数据/传输");
            tf_save_job_state(jobs_dir, job->snapshot(), ckpt_in);
            return;
          }
          TransferTemplate t = tmpl;
          if (!has_tpl) {
            std::string berr;
            t = build_transfer_template(k1, *m1, k2, *m2, popt, &berr);
            if (t.tables.empty()) {
              job->fail(berr.empty() ? "没有可传输的表" : berr);
              tf_save_job_state(jobs_dir, job->snapshot(), ckpt_in);
              return;
            }
            tf_save_job_meta(jobs_dir, job->id(), t, include_structure,
                             include_data, continue_on_error, verify, srcid,
                             dstid);
          }
          t.include_structure = include_structure;
          t.include_data = include_data;
          t.source_backend = to_string(k1);
          t.target_backend = to_string(k2);
          if (k1 == DbKind::MariaDB) t.source_backend = "mysql";
          if (k2 == DbKind::MariaDB) t.target_backend = "mysql";
          uint64_t total_est = 0;
          for (size_t i = 0; i < t.tables.size(); ++i)
            total_est += t.tables[i].rows_estimate;
          job->set_tables_total(t.tables.size());
          job->set_total_estimate(total_est);

          TransferRunControl ctrl;
          ctrl.checkpoint_in = ckpt_in;
          ctrl.is_cancelled = [job]() { return job->cancel_requested(); };
          ctrl.on_progress = [job, &ctrl, jobs_dir](
                                 const std::string& cur, size_t idx,
                                 size_t done, uint64_t rr, uint64_t rw,
                                 uint64_t, bool table_done) {
            job->update_progress(cur, idx, done, rr, rw, table_done);
            tf_save_job_state(jobs_dir, job->snapshot(), ctrl.checkpoint_out);
          };
          std::string ddl;
          TransferApplyReport rep = apply_transfer(
              k1, *s1, *m1, k2, *s2, *m2, t, include_structure, include_data,
              continue_on_error, verify, &ddl, &ctrl);
          nlohmann::json rj = tf_apply_report_to_json(rep);
          rj["structure_ddl"] = sanitize_error(ddl);
          const std::string result_json =
              rj.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
          tf_save_job_result(jobs_dir, job->id(), result_json);
          job->finish(rep, result_json);
          tf_save_job_state(jobs_dir, job->snapshot(), ctrl.checkpoint_out);
        },
        [w](uvcpp::uvcpp_work*, int) { delete w; });
  }

  /// 把一个元数据任务投到工作线程执行
  template <typename Fn>
  void run_async(uvcpp_web_response& resp, uvcpp_web_next next, Fn fn) {
    auto* rp = &resp;
    uvcpp_web_next n = next;
    auto* w = new uvcpp_work();
    w->init();
    w->queue_work(
        app_.loop(),
        [this, fn, rp](uvcpp_work*) {
          std::string json;
          try {
            bool ok = fn(&json);
            if (!ok) {
              rp->status(500).json_str(json);
            } else {
              rp->json_str(json);
            }
          } catch (const std::exception& ex) {
            const std::string msg = ex.what();
            log_exception_event("async_task", msg, json);
            rp->status(500).json_str("{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
          } catch (...) {
            log_exception_event("async_task", "unknown exception", json);
            rp->status(500).json_str("{\"ok\":false,\"error\":\"internal exception\"}");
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
        [this, fn, rp](uvcpp_work*) {
          std::string json;
          int status = 1;
          try {
            status = fn(&json);
            if (status <= 0) status = 500;
            rp->status(status).json_str(json);
          } catch (const std::exception& ex) {
            const std::string msg = ex.what();
            log_exception_event("async_task", msg, json);
            rp->status(500).json_str("{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
          } catch (...) {
            log_exception_event("async_task", "unknown exception", json);
            rp->status(500).json_str("{\"ok\":false,\"error\":\"internal exception\"}");
          }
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
        << ",\"line_no\":" << rep.errors[i].line
        << ",\"reason\":\"" << json_escape(sanitize_error(rep.errors[i].reason))
        << "\"}";
    }
    o << "],\"rows_read\":" << rep.rows_read
      << ",\"bytes_read\":" << rep.bytes_read
      << ",\"total_bytes\":" << rep.total_bytes
      << ",\"cancelled\":" << (rep.cancelled ? "true" : "false");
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

  /// 导入结果 -> JSON，多带 `import_id`（客户端据此轮询进度）。
  static std::string import_report_json_with_id(const ImportReport& rep,
                                                const std::string& import_id) {
    std::string body = import_report_json(rep);
    if (body.size() > 1 && body[body.size() - 1] == '}') {
      body.insert(body.size() - 1,
                  ",\"import_id\":\"" + json_escape(import_id) + "\"");
    }
    return body;
  }

  /// 导入任务注册表：`import_id` -> 任务进度。
  ///
  /// 进度对象必须活到工作线程结束；结束后的记录保留一小段时间，让调用方还能
  /// 读到最终状态（`done` / `failed` / `cancelled`），定期清理。
  class ImportJobs {
   public:
    std::string create() {
      std::string id = "imp" + std::to_string(++next_);
      std::shared_ptr<ImportJob> job = std::make_shared<ImportJob>(id);
      std::lock_guard<std::mutex> lk(mu_);
      prune_locked();
      jobs_[id] = job;
      return id;
    }
    /// 用调用方给的 id 登记任务（同 id 覆盖旧记录）。
    std::shared_ptr<ImportJob> createNamed(const std::string& id) {
      std::shared_ptr<ImportJob> job = std::make_shared<ImportJob>(id);
      std::lock_guard<std::mutex> lk(mu_);
      jobs_[id] = job;
      return job;
    }
    std::shared_ptr<ImportJob> get(const std::string& id) {
      std::lock_guard<std::mutex> lk(mu_);
      auto it = jobs_.find(id);
      return it == jobs_.end() ? nullptr : it->second;
    }
    void erase(const std::string& id) {
      std::lock_guard<std::mutex> lk(mu_);
      jobs_.erase(id);
    }

   private:
    /// 已结束超过 10 分钟的记录可以清掉；最多保留 256 条。
    void prune_locked() {
      const uint64_t now = ImportJob_now_ms();
      for (auto it = jobs_.begin(); it != jobs_.end();) {
        ImportJob::Snapshot sn = it->second->snapshot();
        if (sn.finished_at_ms > 0 && now > sn.finished_at_ms + 600000) {
          it = jobs_.erase(it);
        } else {
          ++it;
        }
      }
      while (jobs_.size() > 256) jobs_.erase(jobs_.begin());
    }
    static uint64_t ImportJob_now_ms() {
      return static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    std::mutex mu_;
    std::unordered_map<std::string, std::shared_ptr<ImportJob>> jobs_;
    std::atomic<uint64_t> next_{0};
  };

  /// 导入请求里服务端可见文件路径的校验。
  ///
  /// `file` 让调用方把大文件留在磁盘上由服务端按块读，而不是把整包塞进请求
  /// 体。这只在本地服务的语境下成立（默认只监听 127.0.0.1），但仍然拒绝
  /// 非普通文件（目录、FIFO、设备），避免「读 /dev/zero 永远不结束」这类误用。
  static bool validate_import_file(const std::string& path, std::string* err) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) {
      *err = "文件不存在或不可访问：" + path;
      return false;
    }
    if (!S_ISREG(st.st_mode)) {
      *err = "不是普通文件：" + path;
      return false;
    }
    return true;
  }

  /// 流式接收中的临时文件：一边收体一边写盘，结束后由导入器按块读。
  ///
  /// 用在 `text/plain` 导入上 —— 大文件直接落盘，内存里不留整包。析构时
  /// 自动删除（导入完成后由工作线程调用 `keep()` 之后的清理由调用方负责：
  /// 这里选择「析构即删除」，工作线程只读路径，不负责生命周期）。
  class ImportTempFile {
   public:
    ImportTempFile() = default;
    ~ImportTempFile() { remove(); }
    ImportTempFile(const ImportTempFile&) = delete;
    ImportTempFile& operator=(const ImportTempFile&) = delete;

    /// 打开一个临时文件（`ext` 形如 ".csv"）；失败返回 false 并写 `err`。
    bool open(const char* ext, std::string* err) {
      char tmpl[] = "/tmp/uvcat-import-XXXXXX";
      fd_ = ::mkstemp(tmpl);
      if (fd_ < 0) {
        *err = std::string("创建临时文件失败: ") + std::strerror(errno);
        return false;
      }
      path_ = std::string(tmpl) + ext;
      if (std::rename(tmpl, path_.c_str()) != 0) {
        ::close(fd_);
        fd_ = -1;
        ::unlink(tmpl);
        *err = "临时文件改名失败";
        return false;
      }
      return true;
    }

    bool write(const char* d, size_t n) {
      size_t off = 0;
      while (off < n) {
        const ssize_t w = ::write(fd_, d + off, n - off);
        if (w <= 0) return false;
        off += static_cast<size_t>(w);
      }
      return true;
    }

    void close() {
      if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    }
    void remove() {
      close();
      if (!path_.empty()) { ::unlink(path_.c_str()); path_.clear(); }
    }
    /// 交出路径，析构时不再删除（工作线程读完自己删 —— 见 dispatch 的 cleanup）。
    std::string release() {
      close();
      std::string p = path_;
      path_.clear();
      return p;
    }
    const std::string& path() const { return path_; }

   private:
    int fd_ = -1;
    std::string path_;
  };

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
    std::string text;       ///< csv / sql / json（内联文本）
    std::string file;       ///< 服务端可见的文件路径（与 text 二选一）
    std::vector<std::string> columns;  ///< JSON 导入的列顺序（可选）
    std::string import_id;  ///< 调用方指定；缺省时服务端生成
    bool async = false;     ///< true = 立刻回 import_id，后台继续（大文件）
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
    q.file = str_of("file");
    q.import_id = str_of("import_id");
    auto bool_of = [&doc](const char* key, bool fallback) {
      auto it = doc.find(key);
      return (it != doc.end() && it->is_boolean()) ? it->get<bool>() : fallback;
    };
    q.opt.has_header = bool_of("has_header", true);
    q.opt.stop_on_error = bool_of("stop_on_error", true);
    q.opt.dry_run = bool_of("dry_run", false);
    q.opt.null_as_empty = bool_of("null_as_empty", false);
    q.opt.strict = bool_of("strict", false);
    q.async = bool_of("async", false);
    q.opt.commit_batch = json_size(doc, "commit_batch", 500);
    q.opt.batch_rows = json_size(doc, "batch_rows", 1000);
    q.opt.chunk_bytes = json_size(doc, "chunk_bytes", 1024 * 1024);
    q.opt.max_rows = json_size(doc, "max_rows", 100000);
    return q;
  }

  /// 取 query 参数，缺失返回空串
  static std::string qparam(uvcpp_web_request& req, const char* name) {
    const std::string* v = req.query(name);
    return v ? *v : std::string();
  }

  /// 本次查询的生效超时（毫秒）与它是否来自请求体：
  ///   - 请求体里有 `timeout_ms` → 用它（0 = 不限），`explicit = true`；
  ///   - 否则用 `--query-timeout`（默认 0 = 不限），`explicit = false`。
  struct EffectiveTimeout {
    int ms = 0;
    bool explicit_ = false;
  };
  EffectiveTimeout effective_timeout(const std::string& body) const {
    EffectiveTimeout t;
    if (body.find("\"timeout_ms\"") != std::string::npos) {
      const long long v = json_get_num(body, "timeout_ms", -1);
      if (v >= 0) t.ms = static_cast<int>(std::min<long long>(v, 0x7fffffffLL));
      t.explicit_ = true;
      return t;
    }
    t.ms = cfg_.query_timeout_sec * 1000;
    return t;
  }

  /// `["a","b"]` —— 给 400 响应里的 allowed 列表用。
  static std::string json_string_array(const std::vector<std::string>& v) {
    std::ostringstream o;
    o << '[';
    for (size_t i = 0; i < v.size(); ++i) {
      if (i) o << ',';
      o << '"' << json_escape(v[i]) << '"';
    }
    o << ']';
    return o.str();
  }

  /// 连接字符集非法时的兜底白名单：MySQL/MariaDB 的常用字符集。
  /// 服务器清单拿不到（库还没建、权限不足、临时连接超时）时用它，
  /// 目的不是穷举，而是拦住 "utf8mb4; DROP TABLE" 这类值。
  static const std::vector<std::string>& fallback_charsets() {
    static const std::vector<std::string> v = {
        "utf8mb4", "utf8", "utf8mb3", "latin1", "ascii", "binary",
        "gbk", "gb2312", "gb18030", "big5", "ujis", "euckr",
        "latin2", "latin5", "latin7", "cp1250", "cp1251", "cp1256",
        "cp1257", "koi8r", "koi8u", "sjis", "tis620", "hebrew",
        "greek", "swe7", "armscii8", "keybcs2", "macce", "macroman",
        "cp850", "cp852", "cp866", "dec8", "hp8", "geostd8",
        "utf16", "utf16le", "utf32", "ucs2",
    };
    return v;
  }

  /// 查服务器的字符集清单。只对 MySQL/MariaDB 有意义；其它后端没有
  /// 「连接字符集」这个概念，返回 false 让路由回 400。
  static bool fetch_server_charsets(const ConnectionSpec& spec,
                                    std::vector<std::string>* out,
                                    std::string* err) {
    if (spec.kind != DbKind::MySQL && spec.kind != DbKind::MariaDB) {
      if (err) *err = "该后端不支持连接字符集设置";
      return false;
    }
    // 用一条独立连接去取清单：此刻还没有正式会话，也不能为了校验把
    // 用户将来要用的那条连接先占掉。
    auto sess = make_session(spec.kind);
    if (!sess) {
      if (err) *err = "backend not available";
      return false;
    }
    OpenSessionResult r = open_session_with_timeout(
        std::move(sess), spec, std::max(1000, static_cast<int>(
                                            spec.connect_timeout_sec) * 1000));
    if (!r.ok || !r.session) {
      if (err) *err = "无法读取服务器字符集清单：" + r.error;
      return false;
    }
    // `DbSession` 的析构**不会** close()；校验用的这条连接必须显式关掉，
    // 否则每带一次 charset 的 /api/connect 就在服务器上漏一条连接。
    struct Closer {
      DbSession* s;
      ~Closer() { if (s) s->close(); }
    } closer{r.session.get()};
    auto meta = make_metadata_provider(spec.kind, *r.session);
    if (!meta) {
      if (err) *err = "无法读取服务器字符集清单";
      return false;
    }
    ExtrasService ex(*r.session, *meta);
    std::vector<CharsetInfo> list;
    std::string lerr;
    if (!ex.list_charsets(&list, &lerr)) {
      if (err) *err = "无法读取服务器字符集清单：" + lerr;
      return false;
    }
    out->clear();
    for (const auto& c : list) out->push_back(c.charset);
    return true;
  }

  /// 校验用的允许集合：优先服务器清单，失败时退回兜底白名单。
  /// 返回 false 表示连兜底都不能用（非 MySQL 后端），*err 说明原因。
  static bool allowed_charsets_for(const ConnectionSpec& spec,
                                   std::vector<std::string>* out,
                                   std::string* err) {
    std::string ferr;
    if (fetch_server_charsets(spec, out, &ferr) && !out->empty()) return true;
    if (spec.kind != DbKind::MySQL && spec.kind != DbKind::MariaDB) {
      if (err) *err = ferr.empty() ? "该后端不支持连接字符集设置" : ferr;
      return false;
    }
    *out = fallback_charsets();
    return true;
  }

  /// 大小写不敏感地判断 `charset` 是否在允许集合里。字符集名只允许
  /// [A-Za-z0-9_]，这条也顺带挡掉了带空格 / 分号 / 引号的值。
  static bool charset_allowed(const std::string& charset,
                              const std::vector<std::string>& allowed) {
    if (charset.empty()) return false;
    for (unsigned char c : charset) {
      if (!std::isalnum(c) && c != '_') return false;
    }
    auto lower = [](std::string s) {
      for (auto& c : s)
        c = static_cast<char>(
            std::tolower(static_cast<unsigned char>(c)));
      return s;
    };
    const std::string want = lower(charset);
    for (const auto& a : allowed) {
      if (lower(a) == want) return true;
    }
    return false;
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
      << ",\"auto_reconnect\":" << (c.auto_reconnect ? "true" : "false")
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
    if (spec.kind == DbKind::SQLite) spec.database = cc_normalize_sqlite_path(spec.database);
    spec.ssl_mode = str("ssl_mode");
    spec.ssl_ca = str("ssl_ca");
    spec.ssl_cert = str("ssl_cert");
    spec.ssl_key = str("ssl_key");
    spec.save_password = boolean("save_password", false);
    spec.auto_reconnect = boolean("auto_reconnect", false);
    spec.proxy_type = str("proxy_type");
    spec.proxy_host = str("proxy_host");
    spec.proxy_port = 0;
    auto ppt = doc.find("proxy_port");
    if (ppt != doc.end()) {
      if (ppt->is_number_integer()) {
        const long long n = ppt->get<long long>();
        if (n > 0 && n <= 65535) spec.proxy_port = static_cast<uint16_t>(n);
      } else if (ppt->is_string()) {
        try {
          const unsigned long n = std::stoul(ppt->get<std::string>());
          if (n > 0 && n <= 65535) spec.proxy_port = static_cast<uint16_t>(n);
        } catch (...) {}
      }
    }
    spec.proxy_user = str("proxy_user");
    spec.proxy_password = str("proxy_password");
    auto proxit = doc.find("proxy");
    if (proxit != doc.end() && proxit->is_object()) {
      auto raw_proxy = str("proxy");
      // 嵌套对象用 doc["proxy"] 里的字段覆盖右侧同名字段
      nlohmann::json pj = *proxit;
      auto obj_str = [&pj](const char* key, std::string* out) {
        auto it = pj.find(key);
        if (it != pj.end() && it->is_string()) *out = it->get<std::string>();
      };
      obj_str("type", &spec.proxy_type);
      obj_str("host", &spec.proxy_host);
      obj_str("user", &spec.proxy_user);
      obj_str("password", &spec.proxy_password);
      auto p = pj.find("port");
      if (p != pj.end()) {
        long long n = 0;
        if (p->is_number_integer()) n = p->get<long long>();
        else if (p->is_number_unsigned())
          n = static_cast<long long>(p->get<unsigned long long>());
        else if (p->is_string()) {
          try { n = std::stoll(p->get<std::string>()); } catch (...) { n = 0; }
        }
        if (n > 0 && n <= 65535) spec.proxy_port = static_cast<uint16_t>(n);
      }
    }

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
      std::string req_database;
      try {
        const auto doc = nlohmann::json::parse(body);
        if (doc.is_object()) {
          auto it = doc.find("name");
          if (it != doc.end() && it->is_string())
            name = it->get<std::string>();
          auto pit = doc.find("password");
          if (pit != doc.end() && pit->is_string())
            req_password = pit->get<std::string>();
          auto dit = doc.find("database");
          if (dit != doc.end() && dit->is_string())
            req_database = dit->get<std::string>();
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
      if (spec.kind == DbKind::SQLite) {
        spec.database = cc_normalize_sqlite_path(spec.database);
        std::string serr;
        if (!cc_prepare_sqlite_file(spec.database, &serr)) {
          resp.status(400).json_str("{\"ok\":false,\"code\":\"sqlite_path\",\"error\":\"" +
                                    json_escape(serr) + "\"}");
          resp.end();
          return;
        }
      }
      // MongoDB 会话可以在打开时指定目标数据库（mongosh 式命令窗口的
      // `use <db>` / `show dbs` 需要 admin 库会话）；只影响本次会话，不改
      // 已保存的连接配置。其他后端忽略该字段，避免误改 SQLite 文件路径等。
      if (spec.kind == DbKind::MongoDB && !req_database.empty()) {
        spec.database = req_database;
      }

      // 建连超时：请求里的 connect_timeout（秒）覆盖 `--connect-timeout`。
      int connect_timeout_ms = cfg_.connect_timeout_sec * 1000;
      if (body.find("\"connect_timeout_ms\"") != std::string::npos) {
        const long long v = json_get_num(body, "connect_timeout_ms", -1);
        if (v >= 0) connect_timeout_ms = static_cast<int>(v);
      } else if (body.find("\"connect_timeout\"") != std::string::npos) {
        const long long v = json_get_num(body, "connect_timeout", -1);
        if (v >= 0) connect_timeout_ms = static_cast<int>(v * 1000);
      }
      spec.connect_timeout_sec = static_cast<uint32_t>(
          connect_timeout_ms > 0 ? (connect_timeout_ms + 999) / 1000 : 0);

      auto* rp = &resp;
      auto* reg = &sessions_;
      uvcpp_web_next n = next;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [reg, spec, name, rp, connect_timeout_ms](uvcpp_work*) {
            try {
              std::string id = reg->create(spec, name, connect_timeout_ms);
              rp->json_str("{\"ok\":true,\"connection_id\":\"" + id +
                           "\",\"name\":\"" + json_escape(name) + "\"}");
            } catch (const std::exception& e) {
              const std::string msg = e.what();
              const char* code = looks_like_auth_failure(msg) ? "auth_failed"
                               : (msg.find(kConnectTimeoutText) != std::string::npos)
                                     ? "connect_timeout"
                                     : "connect_failed";
              rp->status(400).json_str(
                  "{\"ok\":false,\"code\":\"" + std::string(code) +
                  "\",\"error\":\"" + json_escape(msg) + "\"}");
            }
            rp->end();
          },
          [n, w](uvcpp_work*, int) {
            n();
            delete w;
          });
    });

    // 连接配置导出：GET 直接回内容；POST 带 output_path 时写盘并回路径。
    //
    // 默认**不含口令** —— 导出的是一份可以发给同事的配置清单。只有显式
    // `include_passwords=true` 才把已保存的口令带出来；那种情况响应里带
    // `passwords_included:true`，提醒调用方这份内容不能外流。
    auto connection_export = [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    const std::string& body, bool to_file) {
      bool include_passwords = false;
      std::string out_path;
      if (to_file) {
        try {
          const auto doc = nlohmann::json::parse(body);
          if (doc.is_object()) {
            auto it = doc.find("include_passwords");
            if (it != doc.end() && it->is_boolean())
              include_passwords = it->get<bool>();
            auto pit = doc.find("output_path");
            if (pit != doc.end() && pit->is_string())
              out_path = pit->get<std::string>();
          }
        } catch (const std::exception& e) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
              json_escape(e.what()) + "\"}");
          resp.end();
          return;
        }
      } else {
        const std::string* v = req.query("include_passwords");
        include_passwords = v && (*v == "1" || *v == "true");
      }

      std::string err;
      const std::string text = connections_.export_json(include_passwords, &err);
      if (!err.empty()) {
        resp.status(500).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }

      if (!to_file || out_path.empty()) {
        resp.set_header("Content-Type", "application/json; charset=utf-8");
        resp.set_header("Content-Disposition",
                        "attachment; filename=\"connections.json\"");
        resp.text(text);
        resp.end();
        return;
      }

      // 写盘统一 0600：即使本次没带口令，配置里也有内网地址与用户名。
      const int fd =
          ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (fd < 0) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"无法写入 " + json_escape(out_path) +
            ": " + json_escape(std::strerror(errno)) + "\"}");
        resp.end();
        return;
      }
      size_t off = 0;
      bool wok = true;
      while (off < text.size()) {
        const ssize_t n = ::write(fd, text.data() + off, text.size() - off);
        if (n <= 0) { wok = false; break; }
        off += static_cast<size_t>(n);
      }
      if (::close(fd) != 0) wok = false;
      if (!wok) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"写入失败: " + json_escape(out_path) +
            "\"}");
        resp.end();
        return;
      }
      std::ostringstream o;
      o << "{\"ok\":true,\"output_path\":\"" << json_escape(out_path)
        << "\",\"bytes\":" << text.size()
        << ",\"connections\":" << connections_.list().size()
        << ",\"passwords_included\":" << (include_passwords ? "true" : "false")
        << "}";
      resp.json_str(o.str());
      resp.end();
    };

    app_.get("/api/connections/export",
             [connection_export](uvcpp_web_request& req,
                                 uvcpp_web_response& resp,
                                 uvcpp_web_next) {
               connection_export(req, resp, std::string(), false);
             });

    app_.post("/api/connections/export",
              [connection_export](uvcpp_web_request& req,
                                  uvcpp_web_response& resp,
                                  uvcpp_web_next) {
                std::string body(req.body_data(), req.body_size());
                connection_export(req, resp, body, true);
              });

    // 连接配置导入：body 里给 `data`（导出文件的对象或其字符串）或 `path`。
    //   mode = merge（默认）/ skip / replace
    // 整批原子：任何一条非法就整体失败，本地配置保持原样。
    app_.post("/api/connections/import", [this](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next) {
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
      std::string mode = "merge";
      auto mit = doc.find("mode");
      if (mit != doc.end() && mit->is_string()) mode = mit->get<std::string>();
      if (mode != "merge" && mode != "skip" && mode != "replace") {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"mode 只能是 merge / skip / replace\"}");
        resp.end();
        return;
      }

      std::string text;
      auto dit = doc.find("data");
      if (dit != doc.end()) {
        if (dit->is_string()) {
          text = dit->get<std::string>();
        } else if (dit->is_object()) {
          text = dit->dump();
        } else {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"data 必须是对象或字符串\"}");
          resp.end();
          return;
        }
      } else {
        std::string path;
        auto pit = doc.find("path");
        if (pit != doc.end() && pit->is_string())
          path = pit->get<std::string>();
        if (path.empty()) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"缺少 data（或 path）\"}");
          resp.end();
          return;
        }
        std::string ferr;
        if (!validate_import_file(path, &ferr)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"" + json_escape(ferr) + "\"}");
          resp.end();
          return;
        }
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"无法打开文件: " +
              json_escape(path) + "\"}");
          resp.end();
          return;
        }
        char buf[64 * 1024];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
          text.append(buf, n);
        std::fclose(f);
      }

      ConnectionStore::ImportReport rep;
      std::string err;
      if (!connections_.import_json(text, mode, &rep, &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      std::ostringstream o;
      o << "{\"ok\":true,\"mode\":\"" << json_escape(mode) << "\""
        << ",\"added\":" << rep.added
        << ",\"overwritten\":" << rep.overwritten
        << ",\"skipped\":" << rep.skipped
        << ",\"passwords_imported\":" << rep.passwords_imported
        << ",\"count\":" << connections_.list().size() << "}";
      resp.json_str(o.str());
      resp.end();
    });
  }

  /// 收藏夹 —— 只存连接参数，**不存口令**。
  ///   GET    /api/favorites               列表
  ///   POST   /api/favorites {name,kind,host,port,user,database,tags[]}
  ///   DELETE /api/favorites?id=f1         删除
  /// 文件在 <data-dir>/favorites.json（0600），与 schedules.json 同目录。
  static std::string favorite_json(const Favorite& f) {
    std::ostringstream o;
    o << "{\"id\":\"" << json_escape(f.id) << "\""
      << ",\"name\":\"" << json_escape(f.name) << "\""
      << ",\"kind\":\"" << json_escape(f.kind) << "\""
      << ",\"host\":\"" << json_escape(f.host) << "\""
      << ",\"port\":" << f.port
      << ",\"user\":\"" << json_escape(f.user) << "\""
      << ",\"database\":\"" << json_escape(f.database) << "\""
      << ",\"tags\":[";
    for (size_t i = 0; i < f.tags.size(); ++i) {
      if (i) o << ',';
      o << '"' << json_escape(f.tags[i]) << '"';
    }
    o << "]}";
    return o.str();
  }

  void register_favorite_routes() {
    app_.get("/api/favorites", [this](uvcpp_web_request&,
                                      uvcpp_web_response& resp,
                                      uvcpp_web_next) {
      auto items = favorites_.list();
      std::ostringstream o;
      o << "{\"ok\":true,\"count\":" << items.size() << ",\"favorites\":[";
      for (size_t i = 0; i < items.size(); ++i) {
        if (i) o << ',';
        o << favorite_json(items[i]);
      }
      o << "]}";
      resp.json_str(o.str());
      resp.end();
    });

    app_.post("/api/favorites", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next) {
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
      auto str = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };
      Favorite fav;
      fav.name = str("name");
      fav.kind = str("kind");
      if (fav.kind.empty()) fav.kind = "mysql";
      fav.host = str("host");
      fav.user = str("user");
      fav.database = str("database");
      auto pit = doc.find("port");
      if (pit != doc.end()) {
        if (pit->is_number_integer()) {
          const long long n = pit->get<long long>();
          if (n > 0 && n <= 65535) fav.port = static_cast<unsigned>(n);
        } else if (pit->is_string()) {
          try {
            const unsigned long n = std::stoul(pit->get<std::string>());
            if (n > 0 && n <= 65535) fav.port = static_cast<unsigned>(n);
          } catch (...) {}
        }
      }
      auto tit = doc.find("tags");
      if (tit != doc.end() && tit->is_array()) {
        for (const auto& t : *tit) {
          if (t.is_string()) fav.tags.push_back(t.get<std::string>());
        }
      }
      std::string err;
      const std::string id = favorites_.add(fav, &err);
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      fav.id = id;
      resp.json_str("{\"ok\":true,\"id\":\"" + json_escape(id) +
                    "\",\"favorite\":" + favorite_json(fav) + "}");
      resp.end();
    });

    // DELETE ?id=f1；也接受 body 里的 {"id":"f1"}
    app_.del("/api/favorites", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next) {
      std::string id = qparam(req, "id");
      if (id.empty()) {
        std::string body(req.body_data(), req.body_size());
        try {
          const auto doc = nlohmann::json::parse(body);
          if (doc.is_object()) {
            auto it = doc.find("id");
            if (it != doc.end() && it->is_string())
              id = it->get<std::string>();
          }
        } catch (const std::exception&) {
          // 非法 JSON 归入下面的 id 为空错误
        }
      }
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 id\"}");
        resp.end();
        return;
      }
      if (!favorites_.remove(id)) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"收藏不存在\"}");
        resp.end();
        return;
      }
      resp.json_str("{\"ok\":true,\"id\":\"" + json_escape(id) + "\"}");
      resp.end();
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
      << ",\"mode\":\"" << json_escape(t.mode) << "\""
      << ",\"interval_value\":" << t.interval_value
      << ",\"interval_unit\":\"" << json_escape(t.interval_unit) << "\""
      << ",\"max_runs\":" << t.max_runs
      << ",\"runs_done\":" << t.runs_done;
    o << ",\"weekdays\":[";
    for (size_t i = 0; i < t.weekdays.size(); ++i) {
      if (i) o << ',';
      o << t.weekdays[i];
    }
    const bool completed = t.max_runs > 0 && t.runs_done >= t.max_runs;
    o << "]"
      << ",\"time\":\"" << json_escape(t.time) << "\""
      << ",\"date\":\"" << json_escape(t.date) << "\""
      << ",\"completed\":" << (completed ? "true" : "false")
      << ",\"remaining_runs\":";
    if (t.max_runs > 0)
      o << std::max(0, t.max_runs - t.runs_done);
    else
      o << "null";
    o << ",\"next_run\":";
    if (t.enabled && !completed && t.next_due > 0)
      o << "\"" << iso8601_utc(t.next_due) << "\"";
    else
      o << "null";
    o << ",\"enabled\":" << (t.enabled ? "true" : "false")
      << ",\"format\":\"" << json_escape(t.format) << "\""
      << ",\"sql\":\"" << json_escape(t.sql) << "\""
      << ",\"table\":\"" << json_escape(t.table) << "\""
      << ",\"file\":\"" << json_escape(t.file) << "\""
      << ",\"target_schema\":\"" << json_escape(t.target_schema) << "\""
      << ",\"template_name\":\"" << json_escape(t.template_name) << "\""
      << ",\"has_target\":" << (t.has_target ? "true" : "false")
      << ",\"include_deletes\":" << (t.include_deletes ? "true" : "false")
      << ",\"include_drops\":" << (t.include_drops ? "true" : "false")
      << ",\"has_header\":" << (t.has_header ? "true" : "false")
      << ",\"last_run\":\"" << json_escape(t.last_run) << "\""
      << ",\"last_status\":\"" << json_escape(t.last_status) << "\""
      << ",\"last_error\":\"" << json_escape(t.last_error) << "\"}";
    return o.str();
  }

  /// 查询历史路由：检索 / 清空 / 回放（回放会真正重跑）。
  ///
  /// `GET /api/history` 的过滤参数（都可省略）：
  ///   q=<SQL 子串>  database=<库>  table=<表>  min_ms=<毫秒>
  ///   ok=true|false  limit=<1..500，默认 50>  before_id=<游标>
  ///   offset=<旧接口兼容>  ok_only=<旧接口，等价 ok=true>
  ///
  /// 结果是倒序（id 从大到小）。`next_before_id` 是下一页游标（本页最后
  /// 一条的 id）；`has_more` 表示游标之前还有匹配项。
  ///
  /// 过滤只查内存窗口（文件尾部 capacity 行），不在请求线程重读文件。
  void register_history_routes() {
    app_.get("/api/history", [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next) {
      auto fail = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto qs = [&req](const char* name) -> std::string {
        const std::string* v = req.query(name);
        return v ? *v : std::string();
      };
      auto num_param = [&qs](const char* name, long long fallback,
                             bool* bad) -> long long {
        const std::string v = qs(name);
        if (v.empty()) return fallback;
        try {
          size_t used = 0;
          const long long n = std::stoll(v, &used);
          if (used != v.size()) { *bad = true; return fallback; }
          return n;
        } catch (...) {
          *bad = true;
          return fallback;
        }
      };
      bool bad = false;
      const long long limit = num_param("limit", 50, &bad);
      if (bad) { fail("limit 必须是整数"); return; }
      if (limit < 0) { fail("limit 不能为负数"); return; }
      const long long offset = num_param("offset", 0, &bad);
      if (bad) { fail("offset 必须是整数"); return; }
      if (offset < 0) { fail("offset 不能为负数"); return; }

      QueryHistoryFilter f;
      f.q = qs("q");
      f.database = qs("database");
      f.table = qs("table");
      f.offset = static_cast<size_t>(offset);

      const std::string min_ms_s = qs("min_ms");
      if (!min_ms_s.empty()) {
        bool bad_min = false;
        const long long v = num_param("min_ms", 0, &bad_min);
        if (bad_min) { fail("min_ms 必须是整数"); return; }
        if (v < 0) { fail("min_ms 不能为负数"); return; }
        f.has_min_ms = true;
        f.min_ms = static_cast<uint64_t>(v);
      }

      const std::string before_s = qs("before_id");
      if (!before_s.empty()) {
        bool bad_before = false;
        const long long v = num_param("before_id", 0, &bad_before);
        if (bad_before) { fail("before_id 必须是整数"); return; }
        if (v <= 0) { fail("before_id 必须大于 0"); return; }
        f.has_before_id = true;
        f.before_id = static_cast<uint64_t>(v);
      }

      // ok：新参数；ok_only 是旧接口的别名。
      const std::string ok_s = qs("ok");
      if (!ok_s.empty()) {
        if (ok_s == "true" || ok_s == "1") f.ok = 1;
        else if (ok_s == "false" || ok_s == "0") f.ok = 0;
        else { fail("ok 必须是 true / false"); return; }
      } else {
        const std::string ok_only_s = qs("ok_only");
        if (!ok_only_s.empty()) {
          if (ok_only_s == "true" || ok_only_s == "1") f.ok = 1;
          else if (ok_only_s != "false" && ok_only_s != "0") {
            fail("ok_only 必须是 true / false");
            return;
          }
        }
      }

      constexpr size_t kMaxLimit = 500;
      size_t lim = static_cast<size_t>(limit);
      bool limited = false;
      if (lim > kMaxLimit) { lim = kMaxLimit; limited = true; }
      if (lim == 0) lim = 50;  // 0 没有意义；按默认值给一页
      f.limit = lim;

      size_t total = 0;
      auto items = history_.list(f, &total);

      // 游标取本页最后一条（倒序里 id 最小）的 id；`has_more` 表示去掉
      // 本页后还有满足条件的记录。`total` 是过滤 + 游标约束后的总条数。
      uint64_t next_before = 0;
      if (!items.empty()) next_before = items.back().entry.id;
      const bool more =
          total > static_cast<size_t>(offset) + items.size() && next_before > 0;

      std::ostringstream o;
      o << "{\"ok\":true,\"total\":" << total
        << ",\"limit\":" << lim
        << ",\"offset\":" << offset
        << ",\"truncated\":" << (limited ? "true" : "false")
        << ",\"has_more\":" << (more ? "true" : "false")
        << ",\"next_before_id\":" << next_before
        << ",\"capacity\":" << history_.capacity()
        << ",\"count\":" << items.size()
        << ",\"items\":[";
      for (size_t i = 0; i < items.size(); ++i) {
        if (i) o << ',';
        const QueryHistoryRow& row = items[i];
        const QueryHistoryEntry& e = row.entry;
        o << "{\"index\":" << row.index
          << ",\"id\":" << e.id
          << ",\"ts\":\"" << json_escape(e.ts) << "\""
          << ",\"connection_id\":\"" << json_escape(e.connection_id) << "\"";
        if (!e.connection_name.empty()) {
          o << ",\"connection_name\":\"" << json_escape(e.connection_name) << "\"";
        }
        o << ",\"connection_kind\":\"" << json_escape(e.connection_kind) << "\""
          << ",\"database\":\"" << json_escape(e.database) << "\""
          << ",\"sql\":\"" << json_escape(e.sql) << "\""
          << ",\"elapsed_ms\":" << e.elapsed_ms
          << ",\"ok\":" << (e.ok ? "true" : "false");
        if (!e.error.empty()) {
          o << ",\"error\":\"" << json_escape(e.error) << "\"";
        }
        o << ",\"error_code\":\"" << json_escape(e.error_code) << "\""
          << ",\"rows\":" << e.rows
          << ",\"source\":\"" << json_escape(e.source) << "\""
          << ",\"truncated\":" << (e.truncated ? "true" : "false")
          << ",\"tables\":[";
        for (size_t k = 0; k < e.tables.size(); ++k) {
          if (k) o << ',';
          o << '"' << json_escape(e.tables[k]) << '"';
        }
        o << "]}";
      }
      o << "]}";
      resp.json_str(o.str());
      resp.end();
    });

    // 清空内存与文件
    app_.post("/api/history/clear",
              [this](uvcpp_web_request&, uvcpp_web_response& resp,
                     uvcpp_web_next) {
        const size_t removed = history_.clear();
        resp.json_str("{\"ok\":true,\"removed\":" + std::to_string(removed) +
                      ",\"count\":0}");
        resp.end();
      });

    // 回放：用**当前**会话重跑那条 SQL 并返回新结果集。
    //
    // 请求体：{id}（优先）或 {index}（旧接口：最新为 0 的倒序下标）。
    // 连接已不存在时回 404 + code:"connection_gone" —— 不静默换成别的连接。
    // 回放本身也记一条历史（source="replay"），与普通查询同一套记录点。
    app_.post("/api/history/replay", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      const std::string body(req.body_data(), req.body_size());
      auto fail = [&resp](int status, const std::string& code,
                          const std::string& msg) {
        std::string b = "{\"ok\":false";
        if (!code.empty()) b += ",\"code\":\"" + json_escape(code) + "\"";
        b += ",\"error\":\"" + json_escape(msg) + "\"}";
        resp.status(status).json_str(b);
        resp.end();
      };
      uint64_t want_id = 0;
      bool has_id = false;
      long long index = -1;
      try {
        const auto doc = nlohmann::json::parse(body);
        if (!doc.is_object()) { fail(400, "", "请求体必须是 JSON 对象"); return; }
        auto parse_uint = [](const nlohmann::json& it, uint64_t* out) -> bool {
          if (it.is_number_unsigned()) {
            *out = it.get<unsigned long long>();
            return true;
          }
          if (it.is_number_integer()) {
            const long long v = it.get<long long>();
            if (v < 0) return false;
            *out = static_cast<uint64_t>(v);
            return true;
          }
          if (it.is_string()) {
            const std::string s = it.get<std::string>();
            size_t used = 0;
            long long v = 0;
            try { v = std::stoll(s, &used); } catch (...) { return false; }
            if (used != s.size() || v < 0) return false;
            *out = static_cast<uint64_t>(v);
            return true;
          }
          return false;
        };
        auto idit = doc.find("id");
        if (idit != doc.end()) {
          if (!parse_uint(*idit, &want_id)) { fail(400, "", "id 必须是整数"); return; }
          has_id = true;
        } else {
          auto it = doc.find("index");
          if (it == doc.end()) { fail(400, "", "缺少 id（或旧接口的 index）"); return; }
          if (!it->is_number_integer() && !it->is_number_unsigned() &&
              !it->is_string()) {
            fail(400, "", "index 必须是整数");
            return;
          }
          if (it->is_string()) {
            const std::string s = it->get<std::string>();
            size_t used = 0;
            try { index = std::stoll(s, &used); } catch (...) { index = -1; }
            if (used != s.size()) { fail(400, "", "index 必须是整数"); return; }
          } else {
            index = it->is_number_unsigned()
                        ? static_cast<long long>(it->get<unsigned long long>())
                        : it->get<long long>();
          }
        }
      } catch (const std::exception& e) {
        fail(400, "", std::string("请求体解析失败: ") + e.what());
        return;
      }

      QueryHistoryEntry e;
      if (has_id) {
        if (!history_.find_by_id(want_id, &e)) {
          fail(404, "not_found",
               "id 不在当前历史窗口内（保留 " +
                   std::to_string(history_.capacity()) + " 条）");
          return;
        }
      } else {
        if (index < 0) { fail(400, "", "index 不能为负数"); return; }
        if (!history_.at(static_cast<size_t>(index), &e)) {
          fail(404, "not_found",
               "index 超出范围（总共 " + std::to_string(history_.size()) +
                   " 条）");
          return;
        }
      }

      // 连接必须**当前**还在；否则明确回 connection_gone。
      auto* sess = sessions_.get(e.connection_id);
      if (!sess) {
        fail(404, "connection_gone",
             "连接已不存在（" + e.connection_id +
                 "），不会改用其它连接；请重新连接后再回放");
        return;
      }
      {
        std::string terr;
        if (sessions_.tunnel_broken(e.connection_id, &terr)) {
          fail(404, "connection_gone", terr);
          return;
        }
      }

      const std::string sql = e.sql;
      const std::string conn_name = sessions_.saved_name_of(e.connection_id);
      const size_t max_rows = cfg_.max_rows;
      const EffectiveTimeout qt = effective_timeout(body);
      const std::string conn_id = e.connection_id;
      const uint64_t hist_id = e.id;
      QueryHistory* hist = &history_;
      const AuthInfo auth = auth_for(req);

      run_async(resp, next, [sess, sql, conn_id, conn_name, hist_id, hist,
                             max_rows, qt, auth](std::string* out) {
        TimedQueryResult tq = run_query_with_timeout(
            *sess, sql, std::vector<std::string>(), qt.ms, qt.explicit_);
        ResultSet rs = std::move(tq.rs);
        const bool truncated = rs.rows.size() > max_rows;
        if (truncated) rs.rows.resize(max_rows);
        const char* code = tq.timed_out    ? "query_timeout"
                           : tq.unsupported ? "unsupported"
                                            : nullptr;
        record_history(*hist, conn_id, conn_name, sql, rs, "replay",
                       sess->backend(), sess->database_name(),
                       code ? code : "", auth.username);
        std::ostringstream o;
        o << "{\"ok\":" << (rs.ok ? "true" : "false")
          << ",\"replay_of\":" << hist_id
          << ",\"executed\":true"
          << ",\"connection_id\":\"" << json_escape(conn_id) << "\"";
        if (!conn_name.empty()) {
          o << ",\"connection_name\":\"" << json_escape(conn_name) << "\"";
        }
        o << ",\"sql\":\"" << json_escape(sql) << "\"";
        if (!rs.ok) {
          if (code && *code) o << ",\"code\":\"" << code << "\"";
          o << ",\"error\":\"" << json_escape(sanitize_error(rs.error)) << "\"";
        }
        o << ",\"truncated\":" << (truncated ? "true" : "false")
          << ",\"elapsed_ms\":" << rs.elapsed_ms
          << ",\"affected_rows\":" << rs.affected_rows
          << ",\"columns\":[";
        for (size_t i = 0; i < rs.columns.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(rs.columns[i].name)
            << "\",\"type\":\"" << json_escape(rs.columns[i].type) << "\"";
          if (!rs.columns[i].type_name.empty()) {
            o << ",\"type_name\":\""
              << json_escape(rs.columns[i].type_name) << "\"";
          }
          o << "}";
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
        *out = o.str();
        return true;
      });
    });
  }

  /// 运维：慢查询 Top-N（数据来自数据库自己的语句统计，不是 uvcat 历史）
  ///
  /// `GET /api/admin/slow_queries?connection_id=&limit=10`
  ///
  /// - MySQL / MariaDB：`performance_schema.events_statements_summary_by_digest`
  /// - PostgreSQL：`pg_stat_statements`，扩展没装时回 `unsupported` 并写清
  ///   开启方法
  /// - SQLite / ODBC / Redis / MongoDB：没有可接入的统计，回 `unsupported`
  ///
  /// 「查不到记录」与「查不了」严格区分：查询失败回 `ok:false` + `failed`，
  /// 只有拿到结果集才回 `ok:true`（`statements` 允许为空）。
  /// MongoDB 路由公共前置：解析 JSON、校验 connection_id 与后端类型。
  bool mongo_post_ctx(uvcpp_web_request& req, uvcpp_web_response& resp,
                      nlohmann::json* doc, std::string* id, DbKind* kind) {
    try {
      *doc = nlohmann::json::parse(std::string(req.body_data(),
                                               req.body_size()));
    } catch (const std::exception& e) {
      resp.status(400).json_str(
          "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
          json_escape(e.what()) + "\"}");
      resp.end();
      return false;
    }
    if (!doc->is_object()) {
      resp.status(400).json_str(
          "{\"ok\":false,\"error\":\"请求体必须是 JSON 对象\"}");
      resp.end();
      return false;
    }
    auto it = doc->find("connection_id");
    if (it == doc->end() || !it->is_string() ||
        it->get<std::string>().empty()) {
      resp.status(400).json_str(
          "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
      resp.end();
      return false;
    }
    *id = it->get<std::string>();
    auto* sess = sessions_.get(*id);
    if (!sess) {
      resp.status(400).json_str(
          "{\"ok\":false,\"error\":\"unknown connection\"}");
      resp.end();
      return false;
    }
    *kind = sessions_.kind_of(*id);
    if (*kind != DbKind::MongoDB) {
      nlohmann::json e;
      e["ok"] = false;
      e["code"] = "unsupported";
      e["error"] = "该接口仅支持 MongoDB 连接";
      resp.status(400).json_str(e.dump());
      resp.end();
      return false;
    }
    return true;
  }

  bool mongo_get_ctx(uvcpp_web_request& req, uvcpp_web_response& resp,
                     std::string* id, DbKind* kind) {
    *id = qparam(req, "connection_id");
    if (id->empty()) {
      resp.status(400).json_str(
          "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
      resp.end();
      return false;
    }
    auto* sess = sessions_.get(*id);
    if (!sess) {
      resp.status(400).json_str(
          "{\"ok\":false,\"error\":\"unknown connection\"}");
      resp.end();
      return false;
    }
    *kind = sessions_.kind_of(*id);
    if (*kind != DbKind::MongoDB) {
      nlohmann::json e;
      e["ok"] = false;
      e["code"] = "unsupported";
      e["error"] = "该接口仅支持 MongoDB 连接";
      resp.status(400).json_str(e.dump());
      resp.end();
      return false;
    }
    return true;
  }

  static std::string mongo_result_json(const MongoOpResult& r, int* status) {
    nlohmann::json j;
    if (!r.ok) {
      j["ok"] = false;
      if (!r.code.empty()) j["code"] = r.code;
      j["error"] = sanitize_error(r.error);
      if (status) *status = (r.code == "bad_request") ? 400 : 200;
      return j.dump();
    }
    j = r.data;
    j["ok"] = true;
    if (status) *status = 200;
    return j.dump();
  }

  void register_admin_routes() {
    app_.get("/api/admin/slow_queries", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next next) {
      auto fail = [&resp](int status, const std::string& code,
                          const std::string& msg) {
        std::string body = "{\"ok\":false";
        if (!code.empty()) body += ",\"code\":\"" + json_escape(code) + "\"";
        body += ",\"error\":\"" + json_escape(msg) + "\"}";
        resp.status(status).json_str(body);
        resp.end();
      };

      const std::string id = qparam(req, "connection_id");
      if (id.empty()) { fail(400, "", "缺少 connection_id"); return; }
      auto* sess = sessions_.get(id);
      if (!sess) { fail(400, "", "unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);

      constexpr size_t kDefaultLimit = 10;
      constexpr size_t kMaxLimit = 100;
      size_t limit = kDefaultLimit;
      const std::string* limit_s = req.query("limit");
      if (limit_s && !limit_s->empty()) {
        // 只接受纯十进制：空的、带符号的、带小数的都按 400 拒绝，
        // 不静默回落到默认值。
        std::string v = *limit_s;
        bool digits_only = v.size() <= 6;
        for (char c : v) {
          if (c < '0' || c > '9') digits_only = false;
        }
        if (!digits_only) { fail(400, "", "limit 必须是 1~100 的整数"); return; }
        const size_t n = static_cast<size_t>(std::stoul(v));
        if (n == 0 || n > kMaxLimit) {
          fail(400, "", "limit 必须是 1~100 的整数");
          return;
        }
        limit = n;
      }

      run_async(resp, next, [sess, kind, limit](std::string* out) {
        SlowQueryResult r = list_slow_queries(kind, *sess, limit);
        if (r.status != SlowQueryStatus::Ok) {
          const char* code = r.status == SlowQueryStatus::Unsupported
                                 ? "unsupported" : "failed";
          *out = std::string("{\"ok\":false,\"backend\":\"") +
                 json_escape(r.backend) + "\",\"code\":\"" + code +
                 "\",\"error\":\"" + json_escape(sanitize_error(r.error)) + "\"}";
          return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"backend\":\"" << json_escape(r.backend)
          << "\",\"limit\":" << limit << ",\"statements\":[";
        for (size_t i = 0; i < r.statements.size(); ++i) {
          if (i) o << ',';
          const SlowStatement& st = r.statements[i];
          o << "{\"digest\":\"" << json_escape(st.digest) << "\""
            << ",\"total_ms\":" << format_ms(st.total_ms)
            << ",\"calls\":" << st.calls
            << ",\"mean_ms\":" << format_ms(st.mean_ms)
            << ",\"query_sample\":\"" << json_escape(st.query_sample) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    // ---- 服务器进程列表 ----
    // GET /api/admin/processes?connection_id=&limit=
    //   MySQL/MariaDB 走 information_schema.PROCESSLIST，PG 走 pg_stat_activity，
    //   SQL Server 走 dm_exec_sessions，Oracle 走 v$session；SQLite/Redis/Mongo
    //   如实回 unsupported（不是 SQL 服务器，没有这个概念）。
    app_.get("/api/admin/processes", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      const std::string id = qparam(req, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);
      constexpr size_t kDefaultLimit = 200;
      constexpr size_t kMaxLimit = 2000;
      size_t limit = kDefaultLimit;
      const std::string* ls = req.query("limit");
      if (ls && !ls->empty()) {
        std::string v = *ls;
        bool digits_only = !v.empty() && v.size() <= 6;
        for (char c : v) {
          if (c < '0' || c > '9') digits_only = false;
        }
        if (!digits_only) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"limit 必须是正整数\"}");
          resp.end();
          return;
        }
        limit = static_cast<size_t>(std::stoull(v));
        if (limit > kMaxLimit) limit = kMaxLimit;
      }

      run_async(resp, next, [sess, kind, limit](std::string* out) {
        ServerProcessList r = list_processes(kind, *sess, limit);
        if (!r.ok) {
          nlohmann::json j;
          j["ok"] = false;
          j["backend"] = r.backend;
          j["code"] = r.code;
          j["error"] = sanitize_error(r.error);
          *out = j.dump();
          return true;
        }
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& p : r.processes) {
          nlohmann::json o;
          o["id"] = p.id;
          o["user"] = p.user;
          o["host"] = p.host;
          o["database"] = p.database;
          o["command"] = p.command;
          o["state"] = p.state;
          o["sql"] = p.sql;
          o["time_sec"] = p.time_sec;
          o["started_at"] = p.started_at;
          o["is_self"] = p.is_self;
          arr.push_back(std::move(o));
        }
        nlohmann::json j;
        j["ok"] = true;
        j["backend"] = r.backend;
        j["limit"] = limit;
        j["count"] = r.processes.size();
        j["truncated"] = r.truncated;
        j["processes"] = std::move(arr);
        *out = j.dump();
        return true;
      });
    });

    // ---- 结束一条服务器会话 ----
    // POST /api/admin/kill_process {"connection_id":"c1","id":"123"}
    //   id 只能是纯数字；结束自己那条连接直接拒绝（会让当前请求的会话消失）。
    app_.post("/api/admin/kill_process", [this](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      const std::string id = json_get(body, "connection_id");
      std::string sid = json_get(body, "id");
      if (sid.empty()) sid = json_get(body, "process_id");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      if (sid.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 id\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);
      if (!backend_has_process_list(kind)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"unsupported\",\"error\":\"该后端没有服务器会话可结束\"}");
        resp.end();
        return;
      }
      // 自己在视图里的 id：MySQL/PG 的 server_session_id() 就是它。
      // SQL Server / Oracle 没覆写这个方法（ODBC 层拿不到），先查一次进程列表
      // 用 is_self 判断。不能靠数据库自己拒绝 —— SQL Server 报
      // "Cannot use KILL to kill your own process"、Oracle 报 ORA-00027，
      // 那样返回的 code 就不是我们能保证的 "self"。
      std::string self_id;
      const uint64_t sid_num = sess->server_session_id();
      if (sid_num != 0) {
        self_id = std::to_string(sid_num);
      } else {
        ServerProcessList pl = list_processes(kind, *sess, 0);
        for (const auto& p : pl.processes) {
          if (p.is_self) { self_id = p.id; break; }
        }
      }
      run_async(resp, next, [sess, kind, sid, self_id](std::string* out) {
        KillProcessResult r = kill_process(kind, *sess, sid, self_id);
        nlohmann::json j;
        j["ok"] = r.ok;
        j["id"] = sid;
        j["sql"] = r.sql;
        if (!r.ok) {
          if (!r.code.empty()) j["code"] = r.code;
          j["error"] = sanitize_error(r.error);
        }
        *out = j.dump();
        return true;
      });
    });

    // ---- 服务器变量 / 状态（Server Monitor → Variables / Status）----
    //
    // GET /api/admin/variables?connection_id=&q=&limit=
    // GET /api/admin/status?connection_id=&q=&limit=
    //   MySQL 600+ 个变量，`q` 做大小写不敏感子串过滤；`limit` 默认 200、
    //   上限 2000，超了置 truncated（不静默截断）。
    auto server_vars_handler = [this](ServerVarKind want) {
      return [this, want](uvcpp_web_request& req, uvcpp_web_response& resp,
                          uvcpp_web_next next) {
        const std::string id = qparam(req, "connection_id");
        if (id.empty()) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
          resp.end();
          return;
        }
        auto* sess = sessions_.get(id);
        if (!sess) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"unknown connection\"}");
          resp.end();
          return;
        }
        const DbKind kind = sessions_.kind_of(id);
        const std::string q = qparam(req, "q");
        // 默认返回全部（MySQL 有 600+ 个变量，截到 200 会把 max_connections
        // 这类常用项挤掉，用户还以为没有）。显式给 limit 才截断，上限 2000。
        size_t limit = 0;
        const std::string* ls = req.query("limit");
        if (ls && !ls->empty()) {
          std::string v = *ls;
          bool digits = !v.empty() && v.size() <= 6;
          for (char c : v) {
            if (c < '0' || c > '9') digits = false;
          }
          if (!digits) {
            resp.status(400).json_str(
                "{\"ok\":false,\"error\":\"limit 必须是正整数\"}");
            resp.end();
            return;
          }
          limit = static_cast<size_t>(std::stoull(v));
          if (limit > 2000) limit = 2000;
        }
        run_async(resp, next, [sess, kind, want, q, limit](std::string* out) {
          ServerVariableList r = list_server_vars(kind, *sess, want, q, limit);
          if (!r.ok) {
            nlohmann::json j;
            j["ok"] = false;
            j["backend"] = r.backend;
            j["code"] = r.code;
            j["error"] = sanitize_error(r.error);
            *out = j.dump();
            return true;
          }
          nlohmann::json arr = nlohmann::json::array();
          for (const auto& v : r.items) {
            nlohmann::json o;
            o["name"] = v.name;
            o["value"] = v.value;
            if (!v.scope.empty()) o["scope"] = v.scope;
            arr.push_back(std::move(o));
          }
          nlohmann::json j;
          j["ok"] = true;
          j["backend"] = r.backend;
          j["count"] = r.items.size();
          j["total"] = r.total;
          j["truncated"] = r.truncated;
          j["items"] = std::move(arr);
          *out = j.dump();
          return true;
        });
      };
    };
    app_.get("/api/admin/variables", server_vars_handler(ServerVarKind::Variables));
    app_.get("/api/admin/status", server_vars_handler(ServerVarKind::Status));

    // POST /api/admin/set_variable {"connection_id":"c1","name":"x","value":"y"}
    //   变量名 / 值都做白名单校验，拒绝引号、分号、注释符。各后端的生效范围
    //   不同，响应里的 note 说明（PG 要 reload 或重启，Oracle 只改会话）。
    app_.post("/api/admin/set_variable", [this](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      const std::string id = json_get(body, "connection_id");
      const std::string name = json_get(body, "name");
      const std::string value = json_get(body, "value");
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      if (name.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);
      if (!backend_has_server_vars(kind)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"unsupported\",\"error\":\"该后端没有服务器变量\"}");
        resp.end();
        return;
      }
      run_async(resp, next, [sess, kind, name, value](std::string* out) {
        SetVariableResult r = set_server_variable(kind, *sess, name, value);
        nlohmann::json j;
        j["ok"] = r.ok;
        j["name"] = name;
        j["value"] = value;
        j["sql"] = r.sql;
        if (!r.note.empty()) j["note"] = r.note;
        if (!r.ok) {
          if (!r.code.empty()) j["code"] = r.code;
          j["error"] = sanitize_error(r.error);
        }
        *out = j.dump();
        return true;
      });
    });

    // ---- SQL 美化 ----
    // POST /api/format/sql {"sql":"...","dialect":"mysql","indent":2}
    //   纯文本处理，不连库。`dialect` 省略时按 Generic（认反引号与方括号，
    //   但不认 # 注释与美元引用 —— 那两种必须显式给方言）。
    app_.post("/api/format/sql", [](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      const std::string sql = json_get(body, "sql");
      if (sql.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 sql\"}");
        resp.end();
        return;
      }
      FormatSqlOptions opt;
      const std::string dialect = json_get(body, "dialect");
      if (!dialect.empty()) {
        if (dialect == "mysql" || dialect == "mariadb")
          opt.dialect = SqlDialect::MySQL;
        else if (dialect == "postgres" || dialect == "postgresql")
          opt.dialect = SqlDialect::PostgreSQL;
        else if (dialect == "sqlite")
          opt.dialect = SqlDialect::SQLite;
        else if (dialect == "oracle")
          opt.dialect = SqlDialect::Oracle;
        else if (dialect == "sqlserver" || dialect == "mssql")
          opt.dialect = SqlDialect::SqlServer;
        else if (dialect == "generic")
          opt.dialect = SqlDialect::Generic;
        else {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"dialect 只能是 mysql / postgres / "
              "sqlite / oracle / sqlserver / generic\"}");
          resp.end();
          return;
        }
      }
      const long long indent = json_get_num(body, "indent", 2);
      if (indent < 0 || indent > 8) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"indent 必须在 0..8 之间\"}");
        resp.end();
        return;
      }
      opt.indent = static_cast<int>(indent);
      opt.uppercase_keywords = json_get_bool(body, "uppercase_keywords", true);
      opt.break_after_comma = json_get_bool(body, "break_after_comma", true);
      opt.break_boolean_operators =
          json_get_bool(body, "break_boolean_operators", true);

      std::string out;
      std::string err;
      if (!format_sql(sql, opt, &out, &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"unparsable\",\"error\":\"" +
            json_escape(err) + "\"}");
        resp.end();
        return;
      }
      nlohmann::json j;
      j["ok"] = true;
      j["sql"] = out;
      j["in_bytes"] = sql.size();
      j["out_bytes"] = out.size();
      resp.json_str(j.dump());
      resp.end();
    });

    // ---- 数据剖析（Data Profiling）----
    //
    // POST /api/profile/table
    //   {"connection_id":"c1","schema":"uvcat_test","table":"users",
    //    "columns":["id","name"],"where":"id > 10","sample_limit":1000,
    //    "top_n":10}
    //
    // 逐列返回：non_null / nulls / empty（文本列）/ distinct / unique /
    // min / max / top-N 高频值。全部用标准 SQL 聚合，SQL 后端通用；
    // 非 SQL 后端如实回 unsupported。
    app_.post("/api/profile/table", [this](uvcpp_web_request& req,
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
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };
      const std::string id = str_of("connection_id");
      std::string schema = str_of("schema");
      std::string table = str_of("table");
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      if (table.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 schema 或 table\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);
      if (schema.empty()) schema = sess->database_name();

      ProfileOptions opt;
      auto cit = doc.find("columns");
      if (cit != doc.end()) {
        if (!cit->is_array()) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"columns 必须是字符串数组\"}");
          resp.end();
          return;
        }
        for (const auto& c : *cit) {
          if (!c.is_string()) {
            resp.status(400).json_str(
                "{\"ok\":false,\"error\":\"columns 必须是字符串数组\"}");
            resp.end();
            return;
          }
          opt.columns.push_back(c.get<std::string>());
        }
      }
      opt.where = str_of("where");
      auto num_field = [&doc](const char* key, long long fallback) -> long long {
        auto it = doc.find(key);
        if (it == doc.end()) return fallback;
        if (it->is_number_integer()) return it->get<long long>();
        if (it->is_string()) {
          try { return std::stoll(it->get<std::string>()); } catch (...) {
            return -1;
          }
        }
        return -1;
      };
      const long long sample = num_field("sample_limit", 0);
      if (sample < 0) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"sample_limit 必须是非负整数\"}");
        resp.end();
        return;
      }
      const long long top_n = num_field("top_n", 200);
      if (top_n < 0 || top_n > 1000) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"top_n 必须在 0..1000 之间\"}");
        resp.end();
        return;
      }
      opt.sample_limit = static_cast<uint64_t>(sample);
      opt.top_n = static_cast<size_t>(top_n);

      run_async(resp, next, [sess, kind, schema, table, opt](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "unsupported";
          r["error"] = "该后端没有可供剖析的关系表（不是 SQL 服务器）";
          *out = r.dump();
          return true;
        }
        ProfileResult pr = profile_table(kind, *sess, *meta, schema, table, opt);
        if (!pr.ok) {
          nlohmann::json r;
          r["ok"] = false;
          if (!pr.code.empty()) r["code"] = pr.code;
          r["error"] = sanitize_error(pr.error);
          r["elapsed_ms"] = pr.elapsed_ms;
          *out = r.dump();
          return true;
        }
        nlohmann::json cols = nlohmann::json::array();
        for (const auto& cp : pr.columns) {
          nlohmann::json c;
          c["name"] = cp.name;
          c["data_type"] = cp.data_type;
          c["is_text"] = cp.is_text;
          c["non_null"] = cp.non_null;
          c["nulls"] = cp.nulls;
          c["empty"] = cp.empty;
          c["distinct"] = cp.distinct;
          c["unique"] = cp.unique;
          c["has_min"] = cp.has_min;
          c["has_max"] = cp.has_max;
          if (cp.has_min) c["min"] = sanitize_error(cp.min_value);
          if (cp.has_max) c["max"] = sanitize_error(cp.max_value);
          nlohmann::json top = nlohmann::json::array();
          for (const auto& vc : cp.top) {
            nlohmann::json v;
            v["value"] = sanitize_error(vc.value);
            v["count"] = vc.count;
            top.push_back(std::move(v));
          }
          c["top"] = std::move(top);
          if (!cp.error.empty()) c["error"] = sanitize_error(cp.error);
          cols.push_back(std::move(c));
        }
        nlohmann::json r;
        r["ok"] = true;
        r["schema"] = schema;
        r["table"] = table;
        r["rows"] = pr.rows;
        r["elapsed_ms"] = pr.elapsed_ms;
        r["columns"] = std::move(cols);
        *out = r.dump();
        return true;
      });
    });

    // POST /api/dictionary
    //   {"connection_id":"c1","schema":"uvcat_test","format":"markdown",
    //    "tables":["users"],"include_views":true,"include_routines":true,
    //    "include_triggers":true,"include_indexes":true,
    //    "include_foreign_keys":true,"output_file":"/tmp/dict.md"}
    //
    // 把整个 schema 的结构导出为 Markdown 或自包含 HTML 数据字典：
    // 表（列/索引/外键）、视图、存储过程/函数、触发器。所有后端都从
    // MetadataProvider 读取，非关系型后端如实回 unsupported。
    app_.post("/api/dictionary", [this](uvcpp_web_request& req,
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
      auto fail400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };
      const std::string id = str_of("connection_id");
      if (id.empty()) { fail400("缺少 connection_id"); return; }
      auto* sess = sessions_.get(id);
      if (!sess) { fail400("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);

      DictionaryOptions opt;
      opt.schema = str_of("schema");
      opt.format = str_of("format");
      if (opt.format.empty()) opt.format = "markdown";
      if (opt.format != "markdown" && opt.format != "md" &&
          opt.format != "html" && opt.format != "json" &&
          opt.format != "csv") {
        fail400("format 只支持 markdown / html / json / csv");
        return;
      }
      auto bool_field = [&doc](const char* key, bool fallback,
                               bool* ok) -> bool {
        auto it = doc.find(key);
        if (it == doc.end()) return fallback;
        if (!it->is_boolean()) { *ok = false; return fallback; }
        return it->get<bool>();
      };
      bool bools_ok = true;
      opt.include_views = bool_field("include_views", true, &bools_ok);
      opt.include_routines = bool_field("include_routines", true, &bools_ok);
      opt.include_triggers = bool_field("include_triggers", true, &bools_ok);
      opt.include_indexes = bool_field("include_indexes", true, &bools_ok);
      opt.include_foreign_keys =
          bool_field("include_foreign_keys", true, &bools_ok);
      if (!bools_ok) { fail400("include_* 字段必须是布尔值"); return; }
      auto tit = doc.find("tables");
      if (tit != doc.end()) {
        if (!tit->is_array()) { fail400("tables 必须是字符串数组"); return; }
        for (const auto& t : *tit) {
          if (!t.is_string()) { fail400("tables 必须是字符串数组"); return; }
          opt.tables.push_back(t.get<std::string>());
        }
      }
      std::string out_file;
      auto oit = doc.find("output_file");
      if (oit != doc.end()) {
        if (!oit->is_string()) { fail400("output_file 必须是字符串"); return; }
        out_file = oit->get<std::string>();
      }
      if (opt.schema.empty()) opt.schema = sess->database_name();

      run_async(resp, next,
                [sess, kind, opt, out_file](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "unsupported";
          r["error"] = "该后端没有关系型元数据，无法生成数据字典";
          *out = r.dump();
          return true;
        }
        DictionaryResult dr = build_dictionary(kind, *sess, *meta, opt);
        nlohmann::json r;
        r["format"] = dr.format;
        r["schema"] = dr.schema;
        if (!dr.ok) {
          r["ok"] = false;
          if (!dr.code.empty()) r["code"] = dr.code;
          r["error"] = sanitize_error(dr.error);
          r["elapsed_ms"] = dr.elapsed_ms;
          *out = r.dump();
          return true;
        }
        r["ok"] = true;
        r["tables"] = dr.tables;
        r["views"] = dr.views;
        r["routines"] = dr.routines;
        r["triggers"] = dr.triggers;
        r["columns"] = dr.columns;
        r["indexes"] = dr.indexes;
        r["foreign_keys"] = dr.foreign_keys;
        r["bytes"] = dr.bytes;
        r["elapsed_ms"] = dr.elapsed_ms;
        if (!out_file.empty()) {
          std::FILE* f = std::fopen(out_file.c_str(), "wb");
          bool wrote = false;
          if (f) {
            const size_t n = std::fwrite(dr.content.data(), 1,
                                         dr.content.size(), f);
            wrote = (n == dr.content.size());
            if (std::fclose(f) != 0) wrote = false;
            ::chmod(out_file.c_str(), 0600);
          }
          if (!wrote) {
            r["ok"] = false;
            r["code"] = "write_failed";
            r["error"] = "写入文件失败: " + out_file;
          } else {
            r["output_file"] = out_file;
          }
        } else {
          r["content"] = dr.content;
        }
        *out = r.dump();
        return true;
      });
    });

    // POST /api/mask/table
    //   {"connection_id":"c1","schema":"uvcat_test","table":"users",
    //    "columns":[{"name":"email","technique":"substitution",
    //                "category":"string","preserve_first_chars":1,
    //                "mask_char":"*"},
    //               {"name":"salary","technique":"variance","percent":10},
    //               {"name":"note","technique":"lookup","mapping":[...]},
    //               {"name":"id_no","technique":"hashing","algorithm":"md5"},
    //               {"name":"secret","technique":"nulling"},
    //               {"name":"name","technique":"shuffling"}],
    //    "where":"id > 10","dry_run":true,"use_transaction":true,
    //    "continue_on_error":false,"max_rows":100000,"sample_limit":10}
    //
    // 原地脱敏：按主键/唯一索引定位行，逐列执行替换/乱序/哈希/置空/变差/
    // 映射，全部参数化。dry_run 只回样本与计数。非 SQL 后端回 unsupported。
    app_.post("/api/mask/table", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto apply_profile = [this, &doc, &resp, &bad400](const char* kind) -> bool {
        auto pit = doc.find("profile");
        if (pit == doc.end()) return true;
        if (!pit->is_string() || pit->get<std::string>().empty()) {
          bad400("profile 必须是字符串");
          return false;
        }
        const std::string pname = pit->get<std::string>();
        nlohmann::json spec;
        if (!profiles_.get(kind, pname, &spec)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "profile_not_found";
          e["error"] = std::string("profile 不存在: ") + pname;
          resp.status(404).json_str(e.dump());
          resp.end();
          return false;
        }
        nlohmann::json merged = spec.is_object() ? spec : nlohmann::json::object();
        for (auto it = doc.begin(); it != doc.end(); ++it)
          if (it.key() != "profile") merged[it.key()] = it.value();
        doc = merged;
        return true;
      };
      auto get_str = [&bad400](const nlohmann::json& j, const char* key,
                               const std::string& def, bool required,
                               const std::string& where,
                               std::string* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) {
          if (required) {
            bad400(where + "缺少 " + key);
            return false;
          }
          *out = def;
          return true;
        }
        if (!it->is_string()) {
          bad400(where + key + " 必须是字符串");
          return false;
        }
        *out = it->get<std::string>();
        return true;
      };
      auto get_bool = [&bad400](const nlohmann::json& j, const char* key,
                                bool def, const std::string& where,
                                bool* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) { *out = def; return true; }
        if (!it->is_boolean()) {
          bad400(where + key + " 必须是布尔值");
          return false;
        }
        *out = it->get<bool>();
        return true;
      };
      auto get_int = [&bad400](const nlohmann::json& j, const char* key,
                               long long def, const std::string& where,
                               long long* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) { *out = def; return true; }
        if (it->is_number_integer()) {
          *out = it->get<long long>();
          return true;
        }
        if (it->is_number_unsigned()) {
          *out = static_cast<long long>(it->get<unsigned long long>());
          return true;
        }
        bad400(where + key + " 必须是整数");
        return false;
      };
      auto get_num = [&bad400](const nlohmann::json& j, const char* key,
                               double def, const std::string& where,
                               double* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) { *out = def; return true; }
        if (it->is_number()) {
          *out = it->get<double>();
          return true;
        }
        bad400(where + key + " 必须是数字");
        return false;
      };

      if (!apply_profile("mask")) return;
      std::string id;
      if (!get_str(doc, "connection_id", "", true, "", &id)) return;
      if (id.empty()) { bad400("缺少 connection_id"); return; }
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);

      MaskOptions opt;
      if (!get_str(doc, "schema", "", false, "", &opt.schema)) return;
      if (!get_str(doc, "table", "", true, "", &opt.table)) return;
      if (opt.table.empty()) { bad400("缺少 table"); return; }
      if (opt.schema.empty()) opt.schema = sess->database_name();
      if (!get_str(doc, "where", "", false, "", &opt.where)) return;
      if (!get_bool(doc, "dry_run", false, "", &opt.dry_run)) return;
      if (!get_bool(doc, "use_transaction", true, "",
                    &opt.use_transaction)) return;
      if (!get_bool(doc, "continue_on_error", false, "",
                    &opt.continue_on_error)) return;
      long long max_rows = 100000;
      if (!get_int(doc, "max_rows", 100000, "", &max_rows)) return;
      if (max_rows < 1 || max_rows > 1000000) {
        bad400("max_rows 必须在 1..1000000 之间");
        return;
      }
      opt.max_rows = static_cast<uint64_t>(max_rows);
      long long sample_limit = 10;
      if (!get_int(doc, "sample_limit", 10, "", &sample_limit)) return;
      if (sample_limit < 0 || sample_limit > 100) {
        bad400("sample_limit 必须在 0..100 之间");
        return;
      }
      opt.sample_limit = static_cast<size_t>(sample_limit);

      auto cit = doc.find("columns");
      if (cit == doc.end() || !cit->is_array()) {
        bad400("columns 必须是数组");
        return;
      }
      if (cit->empty()) { bad400("columns 不能为空"); return; }
      size_t ci = 0;
      for (const auto& item : *cit) {
        const std::string w = "columns[" + std::to_string(ci++) + "].";
        if (!item.is_object()) {
          bad400(w + "必须是对象");
          return;
        }
        MaskColumnOptions mc;
        if (!get_str(item, "name", "", true, w, &mc.name)) return;
        if (!get_str(item, "technique", "", true, w, &mc.technique)) return;
        if (!get_str(item, "category", "", false, w, &mc.category)) return;
        long long iv = 0;
        if (!get_int(item, "preserve_first_chars", 0, w, &iv)) return;
        mc.preserve_first_chars = static_cast<int>(iv);
        if (!get_int(item, "preserve_last_chars", 0, w, &iv)) return;
        mc.preserve_last_chars = static_cast<int>(iv);
        if (!get_str(item, "mask_char", "*", false, w, &mc.mask_char)) return;
        if (!get_int(item, "mask_length", 0, w, &iv)) return;
        mc.mask_length = static_cast<int>(iv);
        if (!get_num(item, "min", 0, w, &mc.min)) return;
        if (!get_num(item, "max", 100, w, &mc.max)) return;
        if (!get_int(item, "decimals", 0, w, &iv)) return;
        mc.decimals = static_cast<int>(iv);
        if (!get_bool(item, "unique", false, w, &mc.unique)) return;
        if (!get_str(item, "start", "2000-01-01", false, w, &mc.start))
          return;
        if (!get_str(item, "end", "2030-12-31", false, w, &mc.end)) return;
        if (!get_bool(item, "with_time", false, w, &mc.with_time)) return;
        auto vit = item.find("values");
        if (vit != item.end()) {
          if (!vit->is_array()) {
            bad400(w + "values 必须是字符串数组");
            return;
          }
          for (const auto& v : *vit) {
            if (!v.is_string()) {
              bad400(w + "values 必须是字符串数组");
              return;
            }
            mc.values.push_back(v.get<std::string>());
          }
        }
        if (!get_num(item, "percent", 10, w, &mc.percent)) return;
        if (!get_str(item, "algorithm", "sha256", false, w, &mc.algorithm))
          return;
        if (!get_str(item, "salt", "", false, w, &mc.salt)) return;
        if (!get_int(item, "length", 0, w, &iv)) return;
        mc.length = static_cast<int>(iv);
        if (!get_str(item, "null_value", "null", false, w, &mc.null_value))
          return;
        auto mit = item.find("mapping");
        if (mit != item.end()) {
          if (mit->is_array()) {
            for (const auto& rule : *mit) {
              if (!rule.is_object()) {
                bad400(w + "mapping 元素必须是 {from,to} 对象");
                return;
              }
              MaskLookupRule lr;
              if (!get_str(rule, "from", "", true, w + "mapping.", &lr.from))
                return;
              if (!get_str(rule, "to", "", true, w + "mapping.", &lr.to))
                return;
              mc.mapping.push_back(std::move(lr));
            }
          } else if (mit->is_object()) {
            for (auto it = mit->begin(); it != mit->end(); ++it) {
              if (!it.value().is_string()) {
                bad400(w + "mapping 的对象值必须是字符串");
                return;
              }
              MaskLookupRule lr;
              lr.from = it.key();
              lr.to = it.value().get<std::string>();
              mc.mapping.push_back(std::move(lr));
            }
          } else {
            bad400(w + "mapping 必须是数组或对象");
            return;
          }
        }
        if (!get_bool(item, "exact", true, w, &mc.exact)) return;
        if (!get_bool(item, "case_sensitive", true, w, &mc.case_sensitive))
          return;
        if (!get_bool(item, "regex", false, w, &mc.regex)) return;
        opt.columns.push_back(std::move(mc));
      }

      run_async(resp, next, [sess, kind, opt](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "unsupported";
          r["error"] = "该后端没有关系表，无法原地脱敏";
          *out = r.dump();
          return true;
        }
        MaskResult mr = mask_table(kind, *sess, *meta, opt);
        auto cell_json = [](const MaskCell& c) -> nlohmann::json {
          if (c.is_null) return nullptr;
          return c.value;
        };
        nlohmann::json r;
        r["ok"] = mr.ok;
        r["schema"] = mr.schema;
        r["table"] = mr.table;
        r["dry_run"] = mr.dry_run;
        r["elapsed_ms"] = mr.elapsed_ms;
        if (!mr.ok) {
          if (!mr.code.empty()) r["code"] = mr.code;
          r["error"] = sanitize_error(mr.error);
        } else {
          r["rows_scanned"] = mr.rows_scanned;
          r["rows_updated"] = mr.rows_updated;
          r["columns"] = mr.column_names;
        }
        nlohmann::json errs = nlohmann::json::array();
        for (const auto& e : mr.errors) errs.push_back(sanitize_error(e));
        r["errors"] = std::move(errs);
        nlohmann::json sample = nlohmann::json::array();
        for (const auto& sr : mr.sample) {
          nlohmann::json key = nlohmann::json::object();
          for (size_t k = 0; k < sr.key_columns.size() &&
                             k < sr.key_values.size();
               ++k) {
            key[sr.key_columns[k]] = cell_json(sr.key_values[k]);
          }
          nlohmann::json before = nlohmann::json::object();
          nlohmann::json after = nlohmann::json::object();
          for (size_t k = 0; k < sr.columns.size(); ++k) {
            before[sr.columns[k]] =
                k < sr.before.size() ? cell_json(sr.before[k]) : nullptr;
            after[sr.columns[k]] =
                k < sr.after.size() ? cell_json(sr.after[k]) : nullptr;
          }
          nlohmann::json row;
          row["key"] = std::move(key);
          row["before"] = std::move(before);
          row["after"] = std::move(after);
          sample.push_back(std::move(row));
        }
        r["sample"] = std::move(sample);
        *out = r.dump();
        return true;
      });
    });
    // POST /api/mask/database
    //   {"connection_id":"c1","schema":"detection","tables":["s_user","c_vehicle"],
    //    "dry_run":true,"salt":"...","max_rows":100000,"sample_limit":10,
    //    "use_transaction":true,"continue_on_error":false}
    //
    // 整库脱敏：自动识别敏感列（姓名/证件/电话/地址/号牌/VIN/发动机号/
    // 流水号/账号口令/IP/MAC/邮箱/日志与 JSON 内嵌字段等），同盐值下跨表
    // 对同一原值生成一致假名；时间列默认不脱敏。Redis/Mongo 回 unsupported。
    app_.post("/api/mask/database", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto it = doc.find("connection_id");
      if (it == doc.end() || !it->is_string() || it->get<std::string>().empty()) {
        bad400("缺少 connection_id");
        return;
      }
      const std::string id = it->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);
      MaskDatabaseOptions opt;
      opt.schema = (kind == DbKind::SQLite) ? "main" : sess->database_name();
      auto sit = doc.find("schema");
      if (sit != doc.end()) {
        if (!sit->is_string()) { bad400("schema 必须是字符串"); return; }
        const std::string sc = sit->get<std::string>();
        if (!sc.empty()) opt.schema = sc;
      }
      auto bool_field = [&](const char* key, bool def, bool* out) -> bool {
        auto jt = doc.find(key);
        if (jt == doc.end()) { *out = def; return true; }
        if (!jt->is_boolean()) { bad400(std::string(key) + " 必须是布尔值"); return false; }
        *out = jt->get<bool>();
        return true;
      };
      auto int_field = [&](const char* key, long long def, long long lo, long long hi,
                           long long* out) -> bool {
        auto jt = doc.find(key);
        if (jt == doc.end()) { *out = def; return true; }
        if (jt->is_number_integer()) *out = jt->get<long long>();
        else if (jt->is_number_unsigned()) *out = static_cast<long long>(jt->get<unsigned long long>());
        else { bad400(std::string(key) + " 必须是整数"); return false; }
        if (*out < lo || *out > hi) {
          bad400(std::string(key) + " 超出范围"); return false;
        }
        return true;
      };
      if (!bool_field("auto_rules", true, &opt.auto_rules)) return;
      if (!bool_field("dry_run", false, &opt.dry_run)) return;
      if (!bool_field("use_transaction", true, &opt.use_transaction)) return;
      if (!bool_field("continue_on_error", false, &opt.continue_on_error)) return;
      long long iv = 0;
      if (!int_field("max_rows", 100000, 1, 1000000, &iv)) return;
      opt.max_rows = static_cast<uint64_t>(iv);
      if (!int_field("sample_limit", 10, 0, 100, &iv)) return;
      opt.sample_limit = static_cast<size_t>(iv);
      auto saltit = doc.find("salt");
      if (saltit != doc.end()) {
        if (!saltit->is_string()) { bad400("salt 必须是字符串"); return; }
        opt.salt = saltit->get<std::string>();
      }
      auto tit = doc.find("tables");
      if (tit != doc.end()) {
        if (!tit->is_array()) { bad400("tables 必须是字符串数组"); return; }
        for (const auto& tv : *tit) {
          if (!tv.is_string() || tv.get<std::string>().empty()) {
            bad400("tables 必须是字符串数组"); return;
          }
          opt.tables.push_back(tv.get<std::string>());
        }
      }
      run_async(resp, next, [sess, kind, opt](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "unsupported";
          r["error"] = "该后端没有关系表，不支持整库脱敏";
          *out = r.dump();
          return true;
        }
        MaskDatabaseResult dr = mask_database(kind, *sess, *meta, opt);
        nlohmann::json r;
        r["ok"] = dr.ok;
        r["schema"] = dr.schema;
        r["dry_run"] = dr.dry_run;
        r["elapsed_ms"] = dr.elapsed_ms;
        if (!dr.ok) {
          if (!dr.code.empty()) r["code"] = dr.code;
          r["error"] = sanitize_error(dr.error);
        } else {
          r["tables_total"] = dr.tables_total;
          r["tables_masked"] = dr.tables_masked;
          r["tables_skipped"] = dr.tables_skipped;
          r["rows_scanned"] = dr.rows_scanned;
          r["rows_updated"] = dr.rows_updated;
        }
        auto cell_json = [](const MaskCell& c) -> nlohmann::json {
          if (c.is_null) return nullptr;
          return c.value;
        };
        nlohmann::json tables = nlohmann::json::array();
        for (size_t i = 0; i < dr.tables.size(); ++i) {
          const MaskDatabaseTableResult& tr = dr.tables[i];
          nlohmann::json tj;
          tj["table"] = tr.table;
          tj["ok"] = tr.ok;
          if (!tr.code.empty()) tj["code"] = tr.code;
          if (!tr.error.empty()) tj["error"] = sanitize_error(tr.error);
          if (tr.ok) {
            tj["rows_scanned"] = tr.rows_scanned;
            tj["rows_updated"] = tr.rows_updated;
            nlohmann::json cols = nlohmann::json::array();
            for (size_t k = 0; k < tr.columns.size(); ++k) {
              nlohmann::json cj;
              cj["name"] = tr.columns[k].name;
              cj["technique"] = tr.columns[k].technique;
              cj["category"] = tr.columns[k].category;
              cols.push_back(std::move(cj));
            }
            tj["columns"] = std::move(cols);
            nlohmann::json tsample = nlohmann::json::array();
            for (size_t k = 0; k < tr.sample.size(); ++k) {
              const MaskSampleRow& sr = tr.sample[k];
              nlohmann::json key = nlohmann::json::object();
              for (size_t q = 0; q < sr.key_columns.size() && q < sr.key_values.size(); ++q)
                key[sr.key_columns[q]] = cell_json(sr.key_values[q]);
              nlohmann::json before = nlohmann::json::object();
              nlohmann::json after = nlohmann::json::object();
              for (size_t q = 0; q < sr.columns.size(); ++q) {
                before[sr.columns[q]] = q < sr.before.size() ? cell_json(sr.before[q]) : nullptr;
                after[sr.columns[q]] = q < sr.after.size() ? cell_json(sr.after[q]) : nullptr;
              }
              nlohmann::json rowj;
              rowj["key"] = std::move(key);
              rowj["before"] = std::move(before);
              rowj["after"] = std::move(after);
              tsample.push_back(std::move(rowj));
            }
            tj["sample"] = std::move(tsample);
          }
          nlohmann::json errs = nlohmann::json::array();
          for (size_t k = 0; k < tr.errors.size(); ++k) errs.push_back(sanitize_error(tr.errors[k]));
          tj["errors"] = std::move(errs);
          tj["elapsed_ms"] = tr.elapsed_ms;
          tables.push_back(std::move(tj));
        }
        r["tables"] = std::move(tables);
        *out = r.dump();
        return true;
      });
    });

    // POST /api/mask/transfer
    //   {"source":{"connection_id":"c1","schema":"src_db","table":"users"},
    //    "target":{"connection_id":"c2","schema":"dst_db","table":"users_masked"},
    //    "columns":[{"name":"email","technique":"substitution",...}],
    //    "where":"id > 10","truncate":true,"dry_run":false,"seed":0,
    //    "batch_size":200,"sample_limit":10,"use_transaction":true,
    //    "continue_on_error":false,"max_rows":100000}
    //
    // 脱敏传输：读源表全部列 → 对指定列做与 /api/mask/table 相同的脱敏变换
    // → 批量写入目标表（可同库/异库/跨后端）。源表不要求主键；目标表必须包含
    // 源表全部列名。dry_run 只回样本。非 SQL 后端回 unsupported。
    app_.post("/api/mask/transfer", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };

      struct End {
        std::string id;
        std::string schema;
        std::string table;
        DbSession* sess = nullptr;
        DbKind kind = DbKind::MySQL;
      };
      auto parse_end = [&](const nlohmann::json& j, const char* who,
                           End* out) -> bool {
        if (!j.is_object()) {
          bad400(std::string(who) + " 必须是对象");
          return false;
        }
        auto idit = j.find("connection_id");
        if (idit == j.end() || !idit->is_string() ||
            idit->get<std::string>().empty()) {
          bad400(std::string(who) + " 缺少 connection_id");
          return false;
        }
        out->id = idit->get<std::string>();
        auto* sess = sessions_.get(out->id);
        if (!sess) {
          bad400(std::string(who) + " 未知连接: " + out->id);
          return false;
        }
        out->sess = sess;
        out->kind = sessions_.kind_of(out->id);
        auto tit = j.find("table");
        if (tit == j.end() || !tit->is_string() ||
            tit->get<std::string>().empty()) {
          bad400(std::string(who) + " 缺少 table");
          return false;
        }
        out->table = tit->get<std::string>();
        out->schema = sess->database_name();
        auto sit = j.find("schema");
        if (sit != j.end()) {
          if (!sit->is_string()) {
            bad400(std::string(who) + ".schema 必须是字符串");
            return false;
          }
          const std::string sc = sit->get<std::string>();
          if (!sc.empty()) out->schema = sc;
        }
        return true;
      };
      End src_e, dst_e;
      auto sit = doc.find("source");
      if (sit == doc.end()) { bad400("缺少 source"); return; }
      if (!parse_end(*sit, "source", &src_e)) return;
      auto dit = doc.find("target");
      if (dit == doc.end()) { bad400("缺少 target"); return; }
      if (!parse_end(*dit, "target", &dst_e)) return;

      MaskTransferOptions opt;
      opt.source_schema = src_e.schema;
      opt.source_table = src_e.table;
      opt.target_schema = dst_e.schema;
      opt.target_table = dst_e.table;

      auto str_field = [&](const nlohmann::json& j, const char* key,
                           const std::string& def, const std::string& where,
                           std::string* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) { *out = def; return true; }
        if (!it->is_string()) {
          bad400(where + key + " 必须是字符串");
          return false;
        }
        *out = it->get<std::string>();
        return true;
      };
      auto bool_field = [&](const nlohmann::json& j, const char* key, bool def,
                            const std::string& where, bool* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) { *out = def; return true; }
        if (!it->is_boolean()) {
          bad400(where + key + " 必须是布尔值");
          return false;
        }
        *out = it->get<bool>();
        return true;
      };
      auto int_field = [&](const nlohmann::json& j, const char* key,
                           long long def, const std::string& where,
                           long long* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) { *out = def; return true; }
        if (it->is_number_integer()) { *out = it->get<long long>(); return true; }
        if (it->is_number_unsigned()) {
          *out = static_cast<long long>(it->get<unsigned long long>());
          return true;
        }
        bad400(where + key + " 必须是整数");
        return false;
      };
      auto num_field = [&](const nlohmann::json& j, const char* key,
                           double def, const std::string& where,
                           double* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) { *out = def; return true; }
        if (it->is_number()) { *out = it->get<double>(); return true; }
        bad400(where + key + " 必须是数字");
        return false;
      };

      if (!str_field(doc, "where", "", "", &opt.where)) return;
      if (!bool_field(doc, "truncate", false, "", &opt.truncate)) return;
      if (!bool_field(doc, "dry_run", false, "", &opt.dry_run)) return;
      if (!bool_field(doc, "use_transaction", true, "",
                      &opt.use_transaction)) return;
      if (!bool_field(doc, "continue_on_error", false, "",
                      &opt.continue_on_error)) return;
      long long iv = 0;
      if (!int_field(doc, "max_rows", 100000, "", &iv)) return;
      if (iv < 1 || iv > 1000000) {
        bad400("max_rows 必须在 1..1000000 之间");
        return;
      }
      opt.max_rows = static_cast<uint64_t>(iv);
      if (!int_field(doc, "batch_size", 200, "", &iv)) return;
      if (iv < 1 || iv > 5000) {
        bad400("batch_size 必须在 1..5000 之间");
        return;
      }
      opt.batch_size = static_cast<size_t>(iv);
      if (!int_field(doc, "sample_limit", 10, "", &iv)) return;
      if (iv < 0 || iv > 100) {
        bad400("sample_limit 必须在 0..100 之间");
        return;
      }
      opt.sample_limit = static_cast<size_t>(iv);
      if (!int_field(doc, "seed", 0, "", &iv)) return;
      if (iv < 0) { bad400("seed 不能为负数"); return; }
      opt.seed = static_cast<uint64_t>(iv);

      auto cit = doc.find("columns");
      if (cit != doc.end()) {
        if (!cit->is_array()) { bad400("columns 必须是数组"); return; }
        size_t ci = 0;
        for (const auto& item : *cit) {
          const std::string w = "columns[" + std::to_string(ci++) + "].";
          if (!item.is_object()) { bad400(w + "必须是对象"); return; }
          MaskColumnOptions mc;
          if (!str_field(item, "name", "", w, &mc.name)) return;
          if (mc.name.empty()) { bad400(w + "缺少 name"); return; }
          if (!str_field(item, "technique", "", w, &mc.technique)) return;
          if (!str_field(item, "category", "", w, &mc.category)) return;
          if (!int_field(item, "preserve_first_chars", 0, w, &iv)) return;
          mc.preserve_first_chars = static_cast<int>(iv);
          if (!int_field(item, "preserve_last_chars", 0, w, &iv)) return;
          mc.preserve_last_chars = static_cast<int>(iv);
          if (!str_field(item, "mask_char", "*", w, &mc.mask_char)) return;
          if (!int_field(item, "mask_length", 0, w, &iv)) return;
          mc.mask_length = static_cast<int>(iv);
          if (!num_field(item, "min", 0, w, &mc.min)) return;
          if (!num_field(item, "max", 100, w, &mc.max)) return;
          if (!int_field(item, "decimals", 0, w, &iv)) return;
          mc.decimals = static_cast<int>(iv);
          if (!bool_field(item, "unique", false, w, &mc.unique)) return;
          if (!str_field(item, "start", "2000-01-01", w, &mc.start)) return;
          if (!str_field(item, "end", "2030-12-31", w, &mc.end)) return;
          if (!bool_field(item, "with_time", false, w, &mc.with_time)) return;
          auto vit = item.find("values");
          if (vit != item.end()) {
            if (!vit->is_array()) {
              bad400(w + "values 必须是字符串数组");
              return;
            }
            for (const auto& v : *vit) {
              if (!v.is_string()) {
                bad400(w + "values 必须是字符串数组");
                return;
              }
              mc.values.push_back(v.get<std::string>());
            }
          }
          if (!num_field(item, "percent", 10, w, &mc.percent)) return;
          if (!str_field(item, "algorithm", "sha256", w, &mc.algorithm)) return;
          if (!str_field(item, "salt", "", w, &mc.salt)) return;
          if (!int_field(item, "length", 0, w, &iv)) return;
          mc.length = static_cast<int>(iv);
          if (!str_field(item, "null_value", "null", w, &mc.null_value)) return;
          auto mit = item.find("mapping");
          if (mit != item.end()) {
            if (mit->is_array()) {
              for (const auto& rule : *mit) {
                if (!rule.is_object()) {
                  bad400(w + "mapping 元素必须是 {from,to} 对象");
                  return;
                }
                MaskLookupRule lr;
                if (!str_field(rule, "from", "", w + "mapping.", &lr.from))
                  return;
                if (!str_field(rule, "to", "", w + "mapping.", &lr.to))
                  return;
                mc.mapping.push_back(std::move(lr));
              }
            } else if (mit->is_object()) {
              for (auto it = mit->begin(); it != mit->end(); ++it) {
                if (!it.value().is_string()) {
                  bad400(w + "mapping 的对象值必须是字符串");
                  return;
                }
                MaskLookupRule lr;
                lr.from = it.key();
                lr.to = it.value().get<std::string>();
                mc.mapping.push_back(std::move(lr));
              }
            } else {
              bad400(w + "mapping 必须是数组或对象");
              return;
            }
          }
          if (!bool_field(item, "exact", true, w, &mc.exact)) return;
          if (!bool_field(item, "case_sensitive", true, w, &mc.case_sensitive))
            return;
          if (!bool_field(item, "regex", false, w, &mc.regex)) return;
          opt.columns.push_back(std::move(mc));
        }
      }

      DbSession* src_sess = src_e.sess;
      DbSession* dst_sess = dst_e.sess;
      const DbKind src_kind = src_e.kind;
      const DbKind dst_kind = dst_e.kind;
      run_async(resp, next, [src_sess, dst_sess, src_kind, dst_kind, opt](
                                std::string* out) {
        auto src_meta = make_metadata_provider(src_kind, *src_sess);
        auto dst_meta = make_metadata_provider(dst_kind, *dst_sess);
        if (!src_meta || !dst_meta) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "unsupported";
          r["error"] = "源或目标后端没有关系表元数据，无法脱敏传输";
          *out = r.dump();
          return true;
        }
        MaskTransferResult tr = mask_transfer(
            src_kind, *src_sess, *src_meta, dst_kind, *dst_sess, *dst_meta,
            opt);
        auto cell_json = [](const MaskCell& c) -> nlohmann::json {
          if (c.is_null) return nullptr;
          return c.value;
        };
        nlohmann::json r;
        r["ok"] = tr.ok;
        r["source"] = {{"schema", tr.source_schema}, {"table", tr.source_table}};
        r["target"] = {{"schema", tr.target_schema}, {"table", tr.target_table}};
        r["dry_run"] = tr.dry_run;
        r["elapsed_ms"] = tr.elapsed_ms;
        if (!tr.ok) {
          if (!tr.code.empty()) r["code"] = tr.code;
          r["error"] = sanitize_error(tr.error);
        } else {
          r["rows_read"] = tr.rows_read;
          r["rows_written"] = tr.rows_written;
          r["columns"] = tr.columns;
          r["column_names"] = tr.column_names;
        }
        nlohmann::json errs = nlohmann::json::array();
        for (const auto& e : tr.errors) errs.push_back(sanitize_error(e));
        r["errors"] = std::move(errs);
        nlohmann::json sample = nlohmann::json::array();
        for (const auto& sr : tr.sample) {
          nlohmann::json before = nlohmann::json::object();
          nlohmann::json after = nlohmann::json::object();
          for (size_t i = 0; i < sr.columns.size(); ++i) {
            before[sr.columns[i]] =
                i < sr.before.size() ? cell_json(sr.before[i]) : nullptr;
            after[sr.columns[i]] =
                i < sr.after.size() ? cell_json(sr.after[i]) : nullptr;
          }
          nlohmann::json row;
          row["before"] = std::move(before);
          row["after"] = std::move(after);
          sample.push_back(std::move(row));
        }
        r["sample"] = std::move(sample);
        *out = r.dump();
        return true;
      });
    });

    // POST /api/mongo/aggregate
    //   {"connection_id":"c1","collection":"items",
    //    "pipeline":[{"$match":{"age":{"$gte":18}}},
    //                {"$group":{"_id":"$city","n":{"$sum":1}}}],
    //    "allow_disk_use":false,"max_documents":10000}
    //
    // MongoDB 聚合管道（对标 Aggregation Pipeline 工具）：结果按文档逐行回
    // （与 /api/query 的 Mongo 形状一致：rows 每行一个文档的 canonical JSON）。
    // 非 MongoDB 连接如实回 unsupported。
    app_.post("/api/mongo/aggregate", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto idit = doc.find("connection_id");
      if (idit == doc.end() || !idit->is_string() ||
          idit->get<std::string>().empty()) {
        bad400("缺少 connection_id");
        return;
      }
      const std::string id = idit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);
      if (kind != DbKind::MongoDB) {
        nlohmann::json r;
        r["ok"] = false;
        r["code"] = "unsupported";
        r["error"] = "该接口仅支持 MongoDB 连接";
        resp.status(400).json_str(r.dump());
        resp.end();
        return;
      }
      auto cit = doc.find("collection");
      if (cit == doc.end()) { bad400("缺少 collection"); return; }
      if (!cit->is_string()) { bad400("collection 必须是字符串"); return; }
      const std::string coll = cit->get<std::string>();
      if (coll.empty()) { bad400("collection 不能为空"); return; }
      auto pit = doc.find("pipeline");
      if (pit == doc.end()) { bad400("缺少 pipeline"); return; }
      if (!pit->is_array()) { bad400("pipeline 必须是数组"); return; }
      nlohmann::json pipeline = *pit;
      bool allow_disk = false;
      auto adit = doc.find("allow_disk_use");
      if (adit != doc.end()) {
        if (!adit->is_boolean()) {
          bad400("allow_disk_use 必须是布尔值");
          return;
        }
        allow_disk = adit->get<bool>();
      }
      long long max_docs = 10000;
      auto mdit = doc.find("max_documents");
      if (mdit != doc.end()) {
        if (mdit->is_number_integer()) {
          max_docs = mdit->get<long long>();
        } else if (mdit->is_number_unsigned()) {
          max_docs = static_cast<long long>(mdit->get<unsigned long long>());
        } else {
          bad400("max_documents 必须是整数");
          return;
        }
      }
      if (max_docs < 1 || max_docs > 100000) {
        bad400("max_documents 必须在 1..100000 之间");
        return;
      }

      run_async(resp, next, [sess, coll, pipeline, allow_disk, max_docs](
                                std::string* out) {
        nlohmann::json cmd;
        cmd["aggregate"] = coll;
        cmd["pipeline"] = pipeline;
        cmd["cursor"] = {{"batchSize", max_docs + 1}};
        if (allow_disk) cmd["allowDiskUse"] = true;
        ResultSet rs = sess->query("command " + cmd.dump());
        nlohmann::json r;
        if (!rs.ok) {
          r["ok"] = false;
          r["code"] = "failed";
          r["error"] = rs.error;
          r["elapsed_ms"] = rs.elapsed_ms;
          *out = r.dump();
          return true;
        }
        nlohmann::json docs = nlohmann::json::array();
        bool truncated = false;
        for (const auto& row : rs.rows) {
          if (row.empty()) continue;
          std::string d = row[0];
          size_t b = 0, e = d.size();
          while (b < e && (d[b] == ' ' || d[b] == '\t' || d[b] == '\n' ||
                           d[b] == '\r')) ++b;
          while (e > b && (d[e - 1] == ' ' || d[e - 1] == '\t' ||
                           d[e - 1] == '\n' || d[e - 1] == '\r')) --e;
          d = d.substr(b, e - b);
          if (d.empty()) continue;
          if (static_cast<long long>(docs.size()) >= max_docs) {
            truncated = true;
            break;
          }
          docs.push_back(d);
        }
        nlohmann::json rows = nlohmann::json::array();
        for (const auto& d : docs) {
          nlohmann::json row = nlohmann::json::array();
          row.push_back(d);
          rows.push_back(std::move(row));
        }
        r["ok"] = true;
        r["collection"] = coll;
        r["count"] = docs.size();
        r["truncated"] = truncated;
        r["elapsed_ms"] = rs.elapsed_ms;
        r["columns"] = nlohmann::json::array({{{"name", "document"}, {"type", ""}}});
        r["rows"] = std::move(rows);
        *out = r.dump();
        return true;
      });
    });

    // ---- MongoDB 文档 CRUD / 集合 / 索引（对标 MongoDB Data Editor）----
    app_.post("/api/mongo/find", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      nlohmann::json doc;
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_post_ctx(req, resp, &doc, &id, &kind)) return;
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto cit = doc.find("collection");
      if (cit == doc.end() || !cit->is_string() ||
          cit->get<std::string>().empty()) { bad("缺少 collection"); return; }
      const std::string coll = cit->get<std::string>();
      auto obj_or_empty = [&doc, &bad](const char* key, nlohmann::json* out,
                                       bool required) -> bool {
        auto it = doc.find(key);
        if (it == doc.end()) {
          *out = nlohmann::json::object();
          return true;
        }
        if (!it->is_object()) { bad(std::string(key) + " 必须是 JSON 对象"); return false; }
        *out = *it;
        (void)required;
        return true;
      };
      nlohmann::json filter, proj, sort;
      if (!obj_or_empty("filter", &filter, false)) return;
      if (!obj_or_empty("projection", &proj, false)) return;
      if (!obj_or_empty("sort", &sort, false)) return;
      long long skip = 0, limit = 100;
      auto sit = doc.find("skip");
      if (sit != doc.end()) {
        if (sit->is_number_integer()) skip = sit->get<long long>();
        else if (sit->is_number_unsigned())
          skip = static_cast<long long>(sit->get<unsigned long long>());
        else { bad("skip 必须是整数"); return; }
        if (skip < 0) { bad("skip 不能为负数"); return; }
      }
      auto lit = doc.find("limit");
      if (lit != doc.end()) {
        if (lit->is_number_integer()) limit = lit->get<long long>();
        else if (lit->is_number_unsigned())
          limit = static_cast<long long>(lit->get<unsigned long long>());
        else { bad("limit 必须是整数"); return; }
        if (limit < 1 || limit > 1000) { bad("limit 必须在 1..1000 之间"); return; }
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll, filter, proj, sort, skip, limit](
                                        std::string* out) -> int {
        int st = 200;
        MongoOpResult r = mongo_find(*sess, coll, filter, proj, sort, skip, limit);
        *out = mongo_result_json(r, &st);
        return st;
      });
    });

    app_.post("/api/mongo/insert", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      nlohmann::json doc;
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_post_ctx(req, resp, &doc, &id, &kind)) return;
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto cit = doc.find("collection");
      if (cit == doc.end() || !cit->is_string() ||
          cit->get<std::string>().empty()) { bad("缺少 collection"); return; }
      const std::string coll = cit->get<std::string>();
      nlohmann::json docs = nlohmann::json::array();
      auto dit = doc.find("document");
      auto dsit = doc.find("documents");
      if (dit != doc.end() && dsit != doc.end()) {
        bad("document 与 documents 只能给一个"); return;
      }
      if (dit != doc.end()) {
        if (!dit->is_object()) { bad("document 必须是 JSON 对象"); return; }
        docs.push_back(*dit);
      } else if (dsit != doc.end()) {
        if (!dsit->is_array() || dsit->empty()) {
          bad("documents 必须是非空对象数组"); return;
        }
        for (const auto& d : *dsit) {
          if (!d.is_object()) { bad("documents 的每一项必须是 JSON 对象"); return; }
          docs.push_back(d);
        }
      } else {
        bad("缺少 document 或 documents"); return;
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll, docs](std::string* out) -> int {
        int st = 200;
        MongoOpResult r = mongo_insert(*sess, coll, docs);
        *out = mongo_result_json(r, &st);
        return st;
      });
    });

    app_.post("/api/mongo/update", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      nlohmann::json doc;
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_post_ctx(req, resp, &doc, &id, &kind)) return;
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto cit = doc.find("collection");
      if (cit == doc.end() || !cit->is_string() ||
          cit->get<std::string>().empty()) { bad("缺少 collection"); return; }
      const std::string coll = cit->get<std::string>();
      auto fit = doc.find("filter");
      nlohmann::json filter = nlohmann::json::object();
      if (fit != doc.end()) {
        if (!fit->is_object()) { bad("filter 必须是 JSON 对象"); return; }
        filter = *fit;
      }
      auto uit = doc.find("update");
      if (uit == doc.end()) { bad("缺少 update"); return; }
      if (!uit->is_object() || uit->empty()) {
        bad("update 必须是非空 JSON 对象"); return;
      }
      const nlohmann::json update = *uit;
      bool upsert = false, multi = false;
      auto upit = doc.find("upsert");
      if (upit != doc.end()) {
        if (!upit->is_boolean()) { bad("upsert 必须是布尔值"); return; }
        upsert = upit->get<bool>();
      }
      auto mit = doc.find("multi");
      if (mit != doc.end()) {
        if (!mit->is_boolean()) { bad("multi 必须是布尔值"); return; }
        multi = mit->get<bool>();
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll, filter, update, upsert, multi](
                                        std::string* out) -> int {
        int st = 200;
        MongoOpResult r = mongo_update(*sess, coll, filter, update, upsert, multi);
        *out = mongo_result_json(r, &st);
        return st;
      });
    });

    app_.post("/api/mongo/delete", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      nlohmann::json doc;
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_post_ctx(req, resp, &doc, &id, &kind)) return;
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto cit = doc.find("collection");
      if (cit == doc.end() || !cit->is_string() ||
          cit->get<std::string>().empty()) { bad("缺少 collection"); return; }
      const std::string coll = cit->get<std::string>();
      auto fit = doc.find("filter");
      nlohmann::json filter = nlohmann::json::object();
      if (fit != doc.end()) {
        if (!fit->is_object()) { bad("filter 必须是 JSON 对象"); return; }
        filter = *fit;
      }
      bool multi = false;
      auto mit = doc.find("multi");
      if (mit != doc.end()) {
        if (!mit->is_boolean()) { bad("multi 必须是布尔值"); return; }
        multi = mit->get<bool>();
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll, filter, multi](
                                        std::string* out) -> int {
        int st = 200;
        MongoOpResult r = mongo_delete(*sess, coll, filter, multi);
        *out = mongo_result_json(r, &st);
        return st;
      });
    });

    app_.post("/api/mongo/count", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      nlohmann::json doc;
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_post_ctx(req, resp, &doc, &id, &kind)) return;
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto cit = doc.find("collection");
      if (cit == doc.end() || !cit->is_string() ||
          cit->get<std::string>().empty()) { bad("缺少 collection"); return; }
      const std::string coll = cit->get<std::string>();
      nlohmann::json filter = nlohmann::json::object();
      auto fit = doc.find("filter");
      if (fit != doc.end()) {
        if (!fit->is_object()) { bad("filter 必须是 JSON 对象"); return; }
        filter = *fit;
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll, filter](std::string* out) -> int {
        int st = 200;
        *out = mongo_result_json(mongo_count(*sess, coll, filter), &st);
        return st;
      });
    });

    app_.post("/api/mongo/distinct", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      nlohmann::json doc;
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_post_ctx(req, resp, &doc, &id, &kind)) return;
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto cit = doc.find("collection");
      if (cit == doc.end() || !cit->is_string() ||
          cit->get<std::string>().empty()) { bad("缺少 collection"); return; }
      const std::string coll = cit->get<std::string>();
      auto fit = doc.find("field");
      if (fit == doc.end() || !fit->is_string() ||
          fit->get<std::string>().empty()) { bad("缺少 field"); return; }
      const std::string field = fit->get<std::string>();
      nlohmann::json filter = nlohmann::json::object();
      auto flt = doc.find("filter");
      if (flt != doc.end()) {
        if (!flt->is_object()) { bad("filter 必须是 JSON 对象"); return; }
        filter = *flt;
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll, field, filter](
                                        std::string* out) -> int {
        int st = 200;
        *out = mongo_result_json(mongo_distinct(*sess, coll, field, filter), &st);
        return st;
      });
    });

    app_.get("/api/mongo/collections", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next next) {
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_get_ctx(req, resp, &id, &kind)) return;
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess](std::string* out) -> int {
        int st = 200;
        *out = mongo_result_json(mongo_list_collections(*sess), &st);
        return st;
      });
    });

    app_.post("/api/mongo/collection", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next next) {
      nlohmann::json doc;
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_post_ctx(req, resp, &doc, &id, &kind)) return;
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto cit = doc.find("collection");
      if (cit == doc.end() || !cit->is_string() ||
          cit->get<std::string>().empty()) { bad("缺少 collection"); return; }
      const std::string coll = cit->get<std::string>();
      auto ait = doc.find("action");
      if (ait == doc.end() || !ait->is_string()) { bad("缺少 action"); return; }
      const std::string action = ait->get<std::string>();
      if (action != "create" && action != "drop") {
        bad("action 只支持 create / drop"); return;
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll, action](
                                        std::string* out) -> int {
        int st = 200;
        MongoOpResult r = action == "create"
                              ? mongo_create_collection(*sess, coll)
                              : mongo_drop_collection(*sess, coll);
        *out = mongo_result_json(r, &st);
        return st;
      });
    });

    app_.get("/api/mongo/indexes", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_get_ctx(req, resp, &id, &kind)) return;
      const std::string coll = qparam(req, "collection");
      if (coll.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"缺少 collection\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll](std::string* out) -> int {
        int st = 200;
        *out = mongo_result_json(mongo_list_indexes(*sess, coll), &st);
        return st;
      });
    });

    app_.post("/api/mongo/index", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      nlohmann::json doc;
      std::string id;
      DbKind kind = DbKind::MySQL;
      if (!mongo_post_ctx(req, resp, &doc, &id, &kind)) return;
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto cit = doc.find("collection");
      if (cit == doc.end() || !cit->is_string() ||
          cit->get<std::string>().empty()) { bad("缺少 collection"); return; }
      const std::string coll = cit->get<std::string>();
      auto ait = doc.find("action");
      if (ait == doc.end() || !ait->is_string()) { bad("缺少 action"); return; }
      const std::string action = ait->get<std::string>();
      if (action != "create" && action != "drop") {
        bad("action 只支持 create / drop"); return;
      }
      std::string name;
      auto nit = doc.find("name");
      if (nit != doc.end()) {
        if (!nit->is_string()) { bad("name 必须是字符串"); return; }
        name = nit->get<std::string>();
      }
      nlohmann::json key = nlohmann::json::object();
      bool unique = false;
      if (action == "create") {
        auto kit = doc.find("key");
        if (kit == doc.end() || !kit->is_object() || kit->empty()) {
          bad("create 需要非空 key 对象"); return;
        }
        key = *kit;
        if (name.empty()) { bad("create 需要 name"); return; }
        auto uit = doc.find("unique");
        if (uit != doc.end()) {
          if (!uit->is_boolean()) { bad("unique 必须是布尔值"); return; }
          unique = uit->get<bool>();
        }
      } else if (name.empty()) {
        bad("drop 需要 name"); return;
      }
      auto* sess = sessions_.get(id);
      run_async_status(resp, next, [sess, coll, action, key, name, unique](
                                        std::string* out) -> int {
        int st = 200;
        MongoOpResult r = action == "create"
                              ? mongo_create_index(*sess, coll, key, name, unique)
                              : mongo_drop_index(*sess, coll, name);
        *out = mongo_result_json(r, &st);
        return st;
      });
    });

    // ---- Redis Pub/Sub（对标 Navicat Pub/Sub）----
    //   POST /api/redis/publish {connection_id, channel, message}
    //   POST /api/redis/subscribe {connection_id, channels[]|patterns[],
    //                             timeout_ms?, max_messages?}
    //   GET  /api/redis/channels?connection_id=&pattern=*
    // 订阅会新建一条临时 Redis 连接，在 timeout_ms 窗口内收集最多
    // max_messages 条推送消息后关闭，不占用原会话。
    auto redis_quote_arg = [](const std::string& s) {
      std::string o = "\"";
      for (char c : s) {
        if (c == '\\' || c == '"') o.push_back('\\');
        o.push_back(c);
      }
      o.push_back('"');
      return o;
    };
    auto redis_kind_error = [](uvcpp_web_response& resp, const std::string& who) {
      nlohmann::json r;
      r["ok"] = false;
      r["code"] = "unsupported";
      r["error"] = "该接口仅支持 Redis 连接（" + who + "）";
      resp.status(400).json_str(r.dump());
      resp.end();
    };

    app_.post("/api/redis/publish", [this, redis_quote_arg, redis_kind_error](
                                        uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(
            std::string(req.body_data(), req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto idit = doc.find("connection_id");
      auto chit = doc.find("channel");
      auto msgit = doc.find("message");
      if (idit == doc.end() || !idit->is_string() ||
          idit->get<std::string>().empty()) {
        bad400("缺少 connection_id");
        return;
      }
      if (chit == doc.end() || !chit->is_string()) {
        bad400("缺少 channel 或 channel 不是字符串");
        return;
      }
      const std::string channel = chit->get<std::string>();
      if (channel.empty()) { bad400("channel 不能为空"); return; }
      if (msgit == doc.end() || !msgit->is_string()) {
        bad400("缺少 message 或 message 不是字符串");
        return;
      }
      const std::string message = msgit->get<std::string>();
      const std::string id = idit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      if (sessions_.kind_of(id) != DbKind::Redis) {
        redis_kind_error(resp, "publish");
        return;
      }
      const std::string cmd =
          "PUBLISH " + redis_quote_arg(channel) + " " + redis_quote_arg(message);
      run_async(resp, next, [sess, cmd, channel](std::string* out) {
        ResultSet rs = sess->query(cmd);
        nlohmann::json r;
        r["elapsed_ms"] = rs.elapsed_ms;
        if (!rs.ok) {
          r["ok"] = false;
          r["code"] = "failed";
          r["error"] = sanitize_error(rs.error);
        } else {
          long long receivers = 0;
          if (!rs.rows.empty() && !rs.rows[0].empty()) {
            try {
              receivers = std::stoll(rs.rows[0][0]);
            } catch (...) {}
          }
          r["ok"] = true;
          r["channel"] = channel;
          r["receivers"] = receivers;
        }
        *out = r.dump();
        return true;
      });
    });

    app_.get("/api/redis/channels",
             [this, redis_quote_arg, redis_kind_error](
                 uvcpp_web_request& req, uvcpp_web_response& resp,
                 uvcpp_web_next next) {
      const std::string id = qparam(req, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"unknown_connection\","
            "\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      if (sessions_.kind_of(id) != DbKind::Redis) {
        redis_kind_error(resp, "channels");
        return;
      }
      std::string pattern = qparam(req, "pattern");
      if (pattern.empty()) pattern = "*";
      const std::string cmd = "PUBSUB CHANNELS " + redis_quote_arg(pattern);
      run_async(resp, next, [sess, cmd, pattern](std::string* out) {
        ResultSet rs = sess->query(cmd);
        nlohmann::json r;
        r["elapsed_ms"] = rs.elapsed_ms;
        if (!rs.ok) {
          r["ok"] = false;
          r["code"] = "failed";
          r["error"] = sanitize_error(rs.error);
          *out = r.dump();
          return true;
        }
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& row : rs.rows) {
          if (row.empty()) continue;
          std::string c = row[0];
          // RedisSession 把空数组渲染成一行 "[]"
          if (c == "[]") continue;
          if (!c.empty()) arr.push_back(c);
        }
        r["ok"] = true;
        r["pattern"] = pattern;
        r["count"] = arr.size();
        r["channels"] = std::move(arr);
        *out = r.dump();
        return true;
      });
    });

    app_.post("/api/redis/subscribe", [this, redis_kind_error](
                                          uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(
            std::string(req.body_data(), req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto idit = doc.find("connection_id");
      if (idit == doc.end() || !idit->is_string() ||
          idit->get<std::string>().empty()) {
        bad400("缺少 connection_id");
        return;
      }
      const std::string id = idit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      if (sessions_.kind_of(id) != DbKind::Redis) {
        redis_kind_error(resp, "subscribe");
        return;
      }
      auto parse_list = [&](const char* key, std::vector<std::string>* out) -> bool {
        auto it = doc.find(key);
        if (it == doc.end()) return true;
        if (!it->is_array()) {
          bad400(std::string(key) + " 必须是字符串数组");
          return false;
        }
        for (const auto& v : *it) {
          if (!v.is_string() || v.get<std::string>().empty()) {
            bad400(std::string(key) + " 必须是非空字符串数组");
            return false;
          }
          out->push_back(v.get<std::string>());
        }
        return true;
      };
      RedisPubSubOptions opt;
      if (!parse_list("channels", &opt.channels)) return;
      if (!parse_list("patterns", &opt.patterns)) return;
      if (opt.channels.empty() && opt.patterns.empty()) {
        bad400("channels 与 patterns 不能同时为空");
        return;
      }
      if (!opt.channels.empty() && !opt.patterns.empty()) {
        bad400("channels 与 patterns 只能二选一");
        return;
      }
      long long iv = 0;
      auto it = doc.find("timeout_ms");
      if (it != doc.end()) {
        if (it->is_number_integer()) iv = it->get<long long>();
        else if (it->is_number_unsigned())
          iv = static_cast<long long>(it->get<unsigned long long>());
        else { bad400("timeout_ms 必须是整数"); return; }
        if (iv < 1 || iv > 60000) {
          bad400("timeout_ms 必须在 1..60000 之间");
          return;
        }
        opt.timeout_ms = static_cast<int>(iv);
      }
      it = doc.find("max_messages");
      if (it != doc.end()) {
        if (it->is_number_integer()) iv = it->get<long long>();
        else if (it->is_number_unsigned())
          iv = static_cast<long long>(it->get<unsigned long long>());
        else { bad400("max_messages 必须是整数"); return; }
        if (iv < 1 || iv > 1000) {
          bad400("max_messages 必须在 1..1000 之间");
          return;
        }
        opt.max_messages = static_cast<size_t>(iv);
      }
      const ConnectionSpec spec = sessions_.effective_spec_of(id);
      auto pct_encode = [](const std::string& in) {
        static const char* hex = "0123456789ABCDEF";
        std::string o;
        for (unsigned char c : in) {
          if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
              c == '~') {
            o.push_back(static_cast<char>(c));
          } else {
            o.push_back('%');
            o.push_back(hex[c >> 4]);
            o.push_back(hex[c & 0x0f]);
          }
        }
        return o;
      };
      std::string url = "redis://";
      if (!spec.user.empty() || !spec.password.empty()) {
        if (!spec.user.empty()) url += pct_encode(spec.user);
        if (!spec.password.empty()) url += ":" + pct_encode(spec.password);
        url += "@";
      }
      url += spec.host.empty() ? "127.0.0.1" : spec.host;
      url += ":" + std::to_string(spec.effective_port());
      if (!spec.database.empty()) url += "/" + pct_encode(spec.database);
      opt.url = url;

      run_async(resp, next, [opt](std::string* out) {
        RedisPubSubResult ps = redis_subscribe(opt);
        nlohmann::json r;
        r["elapsed_ms"] = ps.elapsed_ms;
        if (!ps.ok) {
          r["ok"] = false;
          if (!ps.code.empty()) r["code"] = ps.code;
          r["error"] = sanitize_error(ps.error);
        } else {
          r["ok"] = true;
          r["count"] = ps.messages.size();
          r["timed_out"] = ps.timed_out;
          r["channels"] = opt.channels;
          r["patterns"] = opt.patterns;
          nlohmann::json arr = nlohmann::json::array();
          for (const auto& m : ps.messages) {
            nlohmann::json o;
            o["channel"] = m.channel;
            o["message"] = m.message;
            o["from_pattern"] = m.from_pattern;
            arr.push_back(std::move(o));
          }
          r["messages"] = std::move(arr);
        }
        *out = r.dump();
        return true;
      });
    });

    // Redis 结构化 Key 浏览 / 编辑（对标 Redis Data Editor）
    //   GET  /api/redis/keys?connection_id=&pattern=*&cursor=0&count=100&type=
    //   GET  /api/redis/key?connection_id=&key=&limit=1000
    //   POST /api/redis/key/write {connection_id, op, key, ...}
    // 每次请求用 effective_spec_of() 建临时 Redis 连接（含 SSH 隧道本地端口/
    // 认证/DB），命令执行在 worker；非 Redis 连接回 400 unsupported。
    auto redis_url_of = [this](const std::string& id, std::string* url,
                               std::string* err) -> bool {
      const ConnectionSpec spec = sessions_.effective_spec_of(id);
      if (spec.kind != DbKind::Redis) {
        *err = "该接口仅支持 Redis 连接";
        return false;
      }
      auto pct_encode = [](const std::string& in) {
        static const char* hex = "0123456789ABCDEF";
        std::string o;
        for (unsigned char c : in) {
          if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
              c == '~') {
            o.push_back(static_cast<char>(c));
          } else {
            o.push_back('%');
            o.push_back(hex[c >> 4]);
            o.push_back(hex[c & 0x0f]);
          }
        }
        return o;
      };
      std::string u = "redis://";
      if (!spec.user.empty() || !spec.password.empty()) {
        if (!spec.user.empty()) u += pct_encode(spec.user);
        if (!spec.password.empty()) u += ":" + pct_encode(spec.password);
        u += "@";
      }
      u += spec.host.empty() ? "127.0.0.1" : spec.host;
      u += ":" + std::to_string(spec.effective_port());
      if (!spec.database.empty()) u += "/" + pct_encode(spec.database);
      *url = u;
      return true;
    };

    app_.get("/api/redis/keys", [this, redis_url_of](
                                    uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next next) {
      const std::string id = qparam(req, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      std::string url, uerr;
      if (!redis_url_of(id, &url, &uerr)) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = "unsupported";
        e["error"] = "该接口仅支持 Redis 连接（keys）";
        resp.status(400).json_str(e.dump());
        resp.end();
        return;
      }
      const std::string pattern = qparam(req, "pattern").empty()
                                      ? std::string("*")
                                      : qparam(req, "pattern");
      const std::string cursor = qparam(req, "cursor").empty()
                                     ? std::string("0")
                                     : qparam(req, "cursor");
      int count = 100;
      const std::string cs = qparam(req, "count");
      if (!cs.empty()) {
        try { count = std::stoi(cs); }
        catch (...) { bad("count 必须是整数"); return; }
      }
      const std::string type_filter = qparam(req, "type");
      run_async_status(resp, next, [url, pattern, cursor, count, type_filter](
                                        std::string* out) -> int {
        RedisScanResult sr = redis_scan_keys(url, pattern, cursor, count,
                                             type_filter);
        nlohmann::json r;
        if (!sr.ok) {
          r["ok"] = false;
          if (!sr.code.empty()) r["code"] = sr.code;
          r["error"] = sanitize_error(sr.error);
          *out = r.dump();
          return sr.code == "bad_request" ? 400 : 200;
        }
        r["ok"] = true;
        r["cursor"] = sr.next_cursor;
        r["done"] = sr.done;
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& k : sr.keys) {
          nlohmann::json o;
          o["key"] = k.key;
          o["type"] = k.type;
          o["ttl"] = k.ttl;
          arr.push_back(std::move(o));
        }
        r["keys"] = std::move(arr);
        *out = r.dump();
        return 200;
      });
    });

    app_.get("/api/redis/key", [this, redis_url_of](
                                   uvcpp_web_request& req,
                                   uvcpp_web_response& resp,
                                   uvcpp_web_next next) {
      const std::string id = qparam(req, "connection_id");
      const std::string key = qparam(req, "key");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      if (key.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 key\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      std::string url, uerr;
      if (!redis_url_of(id, &url, &uerr)) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = "unsupported";
        e["error"] = "该接口仅支持 Redis 连接（key）";
        resp.status(400).json_str(e.dump());
        resp.end();
        return;
      }
      int limit = 1000;
      const std::string ls = qparam(req, "limit");
      if (!ls.empty()) {
        try { limit = std::stoi(ls); }
        catch (...) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"limit 必须是整数\"}");
          resp.end();
          return;
        }
      }
      run_async_status(resp, next, [url, key, limit](std::string* out) -> int {
        RedisKeyValue kv = redis_get_key(url, key, limit);
        nlohmann::json r;
        if (!kv.ok) {
          r["ok"] = false;
          if (!kv.code.empty()) r["code"] = kv.code;
          r["error"] = sanitize_error(kv.error);
          *out = r.dump();
          return kv.code == "bad_request" ? 400 : 200;
        }
        r["ok"] = true;
        r["key"] = kv.key;
        r["exists"] = kv.exists;
        r["type"] = kv.type;
        r["ttl"] = kv.ttl;
        r["total"] = kv.total;
        r["truncated"] = kv.truncated;
        if (kv.type == "string") {
          r["value"] = kv.value;
          r["length"] = kv.length;
        }
        if (kv.type == "hash" || kv.type == "zset") {
          nlohmann::json arr = nlohmann::json::array();
          for (const auto& p : kv.pairs) {
            nlohmann::json o;
            o["field"] = p.first;
            o["value"] = p.second;
            arr.push_back(std::move(o));
          }
          r["pairs"] = std::move(arr);
        }
        if (kv.type == "list" || kv.type == "set") {
          r["items"] = kv.items;
        }
        if (kv.type == "stream") {
          nlohmann::json arr = nlohmann::json::array();
          for (const auto& e : kv.entries) {
            nlohmann::json o;
            o["id"] = e.id;
            nlohmann::json fa = nlohmann::json::array();
            for (const auto& f : e.fields) {
              nlohmann::json fo;
              fo["field"] = f.first;
              fo["value"] = f.second;
              fa.push_back(std::move(fo));
            }
            o["fields"] = std::move(fa);
            arr.push_back(std::move(o));
          }
          r["entries"] = std::move(arr);
        }
        *out = r.dump();
        return 200;
      });
    });

    app_.post("/api/redis/key/write", [this, redis_url_of](
                                          uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      auto str_of = [&doc, &bad](const char* key, std::string* out,
                                 bool required) -> bool {
        auto it = doc.find(key);
        if (it == doc.end()) {
          if (required) { bad(std::string("缺少 ") + key); return false; }
          return true;
        }
        if (!it->is_string()) {
          bad(std::string(key) + " 必须是字符串");
          return false;
        }
        *out = it->get<std::string>();
        return true;
      };
      auto idit = doc.find("connection_id");
      if (idit == doc.end() || !idit->is_string() ||
          idit->get<std::string>().empty()) {
        bad("缺少 connection_id");
        return;
      }
      const std::string cid = idit->get<std::string>();
      auto* sess = sessions_.get(cid);
      if (!sess) { bad("unknown connection"); return; }
      RedisWriteOptions opt;
      if (!str_of("op", &opt.op, true)) return;
      if (!str_of("key", &opt.key, true)) return;
      if (opt.key.empty()) { bad("key 不能为空"); return; }
      if (!str_of("new_key", &opt.new_key, false)) return;
      if (!str_of("field", &opt.field, false)) return;
      auto vit = doc.find("value");
      if (vit != doc.end()) {
        if (!vit->is_string()) { bad("value 必须是字符串"); return; }
        opt.has_value = true;
        opt.value = vit->get<std::string>();
      }
      if (!str_of("member", &opt.member, false)) return;
      auto mit = doc.find("members");
      if (mit != doc.end()) {
        if (!mit->is_array()) { bad("members 必须是字符串数组"); return; }
        for (const auto& v : *mit) {
          if (!v.is_string()) { bad("members 必须是字符串数组"); return; }
          opt.members.push_back(v.get<std::string>());
        }
      }
      auto fit = doc.find("fields");
      if (fit != doc.end()) {
        if (!fit->is_object()) { bad("fields 必须是对象"); return; }
        for (auto it = fit->begin(); it != fit->end(); ++it) {
          std::string v;
          if (it->is_string()) v = it->get<std::string>();
          else if (it->is_number()) v = it->dump();
          else if (it->is_boolean()) v = it->get<bool>() ? "true" : "false";
          else { bad("fields 的值必须是字符串/数字/布尔"); return; }
          opt.fields.push_back(std::make_pair(it.key(), v));
        }
      }
      auto xidit = doc.find("id");
      if (xidit != doc.end()) {
        if (!xidit->is_string()) { bad("id 必须是字符串"); return; }
        opt.stream_id = xidit->get<std::string>();
      }
      auto tit = doc.find("ttl");
      if (tit != doc.end()) {
        if (tit->is_number_integer()) opt.ttl = tit->get<long long>();
        else if (tit->is_number_unsigned()) {
          const unsigned long long u = tit->get<unsigned long long>();
          if (u > 1000000000ULL) { bad("ttl 过大"); return; }
          opt.ttl = static_cast<long long>(u);
        } else { bad("ttl 必须是整数"); return; }
      }
      auto iit = doc.find("index");
      if (iit != doc.end()) {
        if (iit->is_number_integer()) opt.index = iit->get<long long>();
        else if (iit->is_number_unsigned())
          opt.index = static_cast<long long>(iit->get<unsigned long long>());
        else { bad("index 必须是整数"); return; }
      }
      auto sit = doc.find("score");
      if (sit != doc.end()) {
        if (sit->is_string()) { opt.has_score = true; opt.score = sit->get<std::string>(); }
        else if (sit->is_number()) { opt.has_score = true; opt.score = sit->dump(); }
        else { bad("score 必须是数字或字符串"); return; }
      }
      auto bit = doc.find("nx");
      if (bit != doc.end()) {
        if (!bit->is_boolean()) { bad("nx 必须是布尔值"); return; }
        opt.nx = bit->get<bool>();
      }
      auto xit = doc.find("xx");
      if (xit != doc.end()) {
        if (!xit->is_boolean()) { bad("xx 必须是布尔值"); return; }
        opt.xx = xit->get<bool>();
      }
      std::string url, uerr;
      if (!redis_url_of(cid, &url, &uerr)) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = "unsupported";
        e["error"] = "该接口仅支持 Redis 连接（key/write）";
        resp.status(400).json_str(e.dump());
        resp.end();
        return;
      }
      run_async_status(resp, next, [url, opt](std::string* out) -> int {
        RedisWriteResult wr = redis_write_key(url, opt);
        nlohmann::json r;
        if (!wr.ok) {
          r["ok"] = false;
          if (!wr.code.empty()) r["code"] = wr.code;
          r["error"] = sanitize_error(wr.error);
          *out = r.dump();
          return wr.code == "bad_request" ? 400 : 200;
        }
        r["ok"] = true;
        r["op"] = wr.op;
        r["key"] = wr.key;
        if (wr.is_null) r["result"] = nullptr;
        else if (wr.has_int) r["result"] = wr.integer;
        else r["result"] = wr.text;
        *out = r.dump();
        return 200;
      });
    });

    // POST /api/query/build
    //   {"connection_id":"c1","schema":"uvcat_test",
    //    "tables":[{"table":"users","alias":"u"}],
    //    "columns":[{"table":"u","column":"id","alias":"user_id"},
    //               {"function":"COUNT","column":"o.id","alias":"n"}],
    //    "joins":[{"type":"LEFT","table":{"table":"orders","alias":"o"},
    //              "on":[{"left":"u.id","op":"=","right":"o.user_id"}]}],
    //    "where":[{"column":"u.age","op":">=","value":18}],
    //    "group_by":["u.city"],"having":[...],"order_by":[...],
    //    "distinct":false,"limit":100,"offset":0,"execute":false}
    //
    // 结构化查询构建（对标 Query Builder）：按方言引用标识符/字面量并生成
    // SELECT；execute=true 时直接执行并返回结果。非 SQL 后端回 unsupported。
    app_.post("/api/query/build", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto str_of = [&bad400](const nlohmann::json& j, const char* key,
                              const std::string& where,
                              std::string* out, bool required = false) -> bool {
        auto it = j.find(key);
        if (it == j.end()) {
          if (required) {
            bad400(where + "缺少 " + key);
            return false;
          }
          return true;
        }
        if (!it->is_string()) {
          bad400(where + key + " 必须是字符串");
          return false;
        }
        *out = it->get<std::string>();
        return true;
      };
      auto parse_table = [&bad400, &str_of](const nlohmann::json& j,
                                            const std::string& where,
                                            QueryBuildTable* out) -> bool {
        if (!j.is_object()) {
          bad400(where + "必须是对象");
          return false;
        }
        if (!str_of(j, "table", where, &out->table, true)) return false;
        if (out->table.empty()) {
          bad400(where + "table 不能为空");
          return false;
        }
        if (!str_of(j, "schema", where, &out->schema)) return false;
        if (!str_of(j, "alias", where, &out->alias)) return false;
        return true;
      };
      auto parse_value = [](const nlohmann::json& v, QueryBuildValue* out) -> bool {
        if (v.is_null()) {
          out->type = QueryBuildValue::Null;
          out->text.clear();
          return true;
        }
        if (v.is_boolean()) {
          out->type = QueryBuildValue::Bool;
          out->text = v.get<bool>() ? "true" : "false";
          return true;
        }
        if (v.is_number_integer()) {
          out->type = QueryBuildValue::Number;
          out->text = std::to_string(v.get<long long>());
          return true;
        }
        if (v.is_number_unsigned()) {
          out->type = QueryBuildValue::Number;
          out->text = std::to_string(v.get<unsigned long long>());
          return true;
        }
        if (v.is_number_float()) {
          out->type = QueryBuildValue::Number;
          out->text = v.dump();
          return true;
        }
        if (v.is_string()) {
          out->type = QueryBuildValue::String;
          out->text = v.get<std::string>();
          return true;
        }
        return false;
      };
      auto parse_condition = [&bad400, &str_of, &parse_value](
                                 const nlohmann::json& j,
                                 const std::string& where,
                                 QueryBuildCondition* out) -> bool {
        if (!j.is_object()) {
          bad400(where + "必须是对象");
          return false;
        }
        if (!str_of(j, "column", where, &out->column, true)) return false;
        if (!str_of(j, "compare_to", where, &out->compare_to)) return false;
        if (j.find("op") == j.end() && !out->compare_to.empty()) {
          out->op = "=";
        } else if (!str_of(j, "op", where, &out->op, true)) {
          return false;
        }
        auto vit = j.find("value");
        if (vit != j.end()) {
          if (!parse_value(*vit, &out->value)) {
            bad400(where + "value 必须是字符串/数字/布尔/null");
            return false;
          }
        }
        auto vsit = j.find("values");
        if (vsit != j.end()) {
          if (!vsit->is_array()) {
            bad400(where + "values 必须是数组");
            return false;
          }
          for (const auto& v : *vsit) {
            QueryBuildValue qv;
            if (!parse_value(v, &qv)) {
              bad400(where + "values 元素必须是字符串/数字/布尔/null");
              return false;
            }
            out->values.push_back(std::move(qv));
          }
        }
        return true;
      };

      bool ok = true;
      std::string id;
      if (!str_of(doc, "connection_id", "", &id, true)) return;
      if (id.empty()) { bad400("缺少 connection_id"); return; }
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);

      QueryBuildOptions opt;
      if (!str_of(doc, "schema", "", &opt.schema)) return;
      if (opt.schema.empty()) opt.schema = sess->database_name();

      auto tit = doc.find("tables");
      if (tit == doc.end() || !tit->is_array()) {
        bad400("tables 必须是数组");
        return;
      }
      size_t ti = 0;
      for (const auto& item : *tit) {
        QueryBuildTable t;
        if (!parse_table(item, "tables[" + std::to_string(ti++) + "].", &t))
          return;
        opt.tables.push_back(std::move(t));
      }
      auto cit = doc.find("columns");
      if (cit != doc.end()) {
        if (!cit->is_array()) { bad400("columns 必须是数组"); return; }
        size_t ci = 0;
        for (const auto& item : *cit) {
          const std::string w = "columns[" + std::to_string(ci++) + "].";
          if (!item.is_object()) { bad400(w + "必须是对象"); return; }
          QueryBuildColumn c;
          if (!str_of(item, "table", w, &c.table)) return;
          if (!str_of(item, "column", w, &c.column)) return;
          if (!str_of(item, "function", w, &c.function)) return;
          if (!str_of(item, "alias", w, &c.alias)) return;
          auto dit = item.find("distinct");
          if (dit != item.end()) {
            if (!dit->is_boolean()) {
              bad400(w + "distinct 必须是布尔值");
              return;
            }
            c.distinct = dit->get<bool>();
          }
          opt.columns.push_back(std::move(c));
        }
      }
      auto jit = doc.find("joins");
      if (jit != doc.end()) {
        if (!jit->is_array()) { bad400("joins 必须是数组"); return; }
        size_t ji = 0;
        for (const auto& item : *jit) {
          const std::string w = "joins[" + std::to_string(ji++) + "].";
          if (!item.is_object()) { bad400(w + "必须是对象"); return; }
          QueryBuildJoin j;
          if (!str_of(item, "type", w, &j.type)) return;
          if (j.type.empty()) j.type = "INNER";
          auto tjt = item.find("table");
          if (tjt == item.end()) { bad400(w + "缺少 table"); return; }
          if (!parse_table(*tjt, w + "table.", &j.table)) return;
          auto oit = item.find("on");
          if (oit != item.end()) {
            if (!oit->is_array()) { bad400(w + "on 必须是数组"); return; }
            size_t oi = 0;
            for (const auto& on : *oit) {
              const std::string ow = w + "on[" + std::to_string(oi++) + "].";
              if (!on.is_object()) { bad400(ow + "必须是对象"); return; }
              QueryBuildJoinOn jn;
              if (!str_of(on, "left", ow, &jn.left, true)) return;
              if (!str_of(on, "op", ow, &jn.op, true)) return;
              if (!str_of(on, "right", ow, &jn.right, true)) return;
              j.on.push_back(std::move(jn));
            }
          }
          opt.joins.push_back(std::move(j));
        }
      }
      auto wit = doc.find("where");
      if (wit != doc.end()) {
        if (!wit->is_array()) { bad400("where 必须是数组"); return; }
        size_t wi = 0;
        for (const auto& item : *wit) {
          QueryBuildCondition c;
          if (!parse_condition(item, "where[" + std::to_string(wi++) + "].",
                               &c))
            return;
          opt.where.push_back(std::move(c));
        }
      }
      auto git = doc.find("group_by");
      if (git != doc.end()) {
        if (!git->is_array()) { bad400("group_by 必须是数组"); return; }
        for (const auto& v : *git) {
          if (!v.is_string()) {
            bad400("group_by 必须是字符串数组");
            return;
          }
          opt.group_by.push_back(v.get<std::string>());
        }
      }
      auto hit = doc.find("having");
      if (hit != doc.end()) {
        if (!hit->is_array()) { bad400("having 必须是数组"); return; }
        size_t hi = 0;
        for (const auto& item : *hit) {
          QueryBuildCondition c;
          if (!parse_condition(item, "having[" + std::to_string(hi++) + "].",
                               &c))
            return;
          opt.having.push_back(std::move(c));
        }
      }
      auto oit = doc.find("order_by");
      if (oit != doc.end()) {
        if (!oit->is_array()) { bad400("order_by 必须是数组"); return; }
        size_t oi = 0;
        for (const auto& item : *oit) {
          const std::string w = "order_by[" + std::to_string(oi++) + "].";
          if (!item.is_object()) { bad400(w + "必须是对象"); return; }
          QueryBuildOrder ob;
          if (!str_of(item, "column", w, &ob.column, true)) return;
          if (!str_of(item, "dir", w, &ob.dir)) return;
          if (ob.dir.empty()) ob.dir = "ASC";
          opt.order_by.push_back(std::move(ob));
        }
      }
      auto bif = doc.find("distinct");
      if (bif != doc.end()) {
        if (!bif->is_boolean()) { bad400("distinct 必须是布尔值"); return; }
        opt.distinct = bif->get<bool>();
      }
      auto eif = doc.find("execute");
      if (eif != doc.end()) {
        if (!eif->is_boolean()) { bad400("execute 必须是布尔值"); return; }
        opt.execute = eif->get<bool>();
      }
      auto read_uint = [&bad400](const nlohmann::json& j, const char* key,
                                 uint64_t def, uint64_t* out) -> bool {
        auto it = j.find(key);
        if (it == j.end()) { *out = def; return true; }
        long long v = -1;
        if (it->is_number_integer()) v = it->get<long long>();
        else if (it->is_number_unsigned())
          v = static_cast<long long>(it->get<unsigned long long>());
        else { bad400(std::string(key) + " 必须是非负整数"); return false; }
        if (v < 0 || v > 1000000) {
          bad400(std::string(key) + " 必须在 0..1000000 之间");
          return false;
        }
        *out = static_cast<uint64_t>(v);
        return true;
      };
      if (!read_uint(doc, "limit", 0, &opt.limit)) return;
      if (!read_uint(doc, "offset", 0, &opt.offset)) return;
      (void)ok;
      const AuthInfo qb_auth = auth_for(req);
      MaskRuntime qb_mask;
      std::string qb_tname, qb_code, qb_err;
      bool qb_do_mask = false;
      if (opt.execute &&
          !resolve_mask_runtime(qb_auth, "", false, true, &qb_mask, &qb_tname,
                                &qb_do_mask, &qb_code, &qb_err)) {
        bad400(qb_err);
        return;
      }

      run_async(resp, next, [sess, kind, opt, qb_mask, qb_do_mask](
                                std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "unsupported";
          r["error"] = "该后端没有关系表元数据，无法构建查询";
          *out = r.dump();
          return true;
        }
        std::string sql, err;
        if (!build_query_sql(kind, *meta, opt, &sql, &err)) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "bad_request";
          r["error"] = err;
          *out = r.dump();
          return true;
        }
        nlohmann::json r;
        r["ok"] = true;
        r["dialect"] = to_string(kind);
        r["sql"] = sql;
        if (opt.execute) {
          ResultSet rs = sess->query(sql);
          if (qb_do_mask) {
            const std::string dbn = sess->backend() == "sqlite"
                                        ? std::string("main")
                                        : sess->database_name();
            qb_mask.mask_result(&rs, sql, dbn);
          }
          r["affected_rows"] = rs.affected_rows;
          r["elapsed_ms"] = rs.elapsed_ms;
          r["truncated"] = false;
          if (!rs.ok) {
            r["ok"] = false;
            r["code"] = "query_failed";
            r["error"] = sanitize_error(rs.error);
            *out = r.dump();
            return true;
          }
          nlohmann::json cols = nlohmann::json::array();
          for (const auto& c : rs.columns) {
            nlohmann::json o;
            o["name"] = c.name;
            o["type"] = c.type;
            if (!c.type_name.empty()) o["type_name"] = c.type_name;
            cols.push_back(std::move(o));
          }
          r["columns"] = std::move(cols);
          nlohmann::json rows = nlohmann::json::array();
          for (const auto& row : rs.rows) {
            nlohmann::json jr = nlohmann::json::array();
            for (const auto& cellv : row) jr.push_back(cellv);
            rows.push_back(std::move(jr));
          }
          r["rows"] = std::move(rows);
        }
        *out = r.dump();
        return true;
      });
    });
  }

  /// SQL 代码片段库（Code Snippets）
  ///   GET    /api/snippets?q=&kind=&label=&builtin=true|false  列表（内置+自定义）
  ///   GET    /api/snippets?id=s1                               取单条
  ///   POST   /api/snippets {name,kind,label,remarks,code,placeholders[]}
  ///         或 {id:"s1", ...部分字段} 更新
  ///   POST   /api/snippets/delete {id}
  /// 自定义片段落盘 <data-dir>/snippets.json（0600）；内置片段只读。
  /// 脱敏 / 数据生成 Profile 持久化：GET/POST /api/profiles、
  /// POST /api/profiles/delete；mask/table 与 generate/table 支持 "profile" 引用。
  void register_profile_routes() {
    app_.get("/api/profiles", [this](uvcpp_web_request& req,
                                     uvcpp_web_response& resp,
                                     uvcpp_web_next) {
      const std::string kind = qparam(req, "kind");
      const std::string name = qparam(req, "name");
      if (!kind.empty() && kind != "mask" && kind != "generate") {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"kind 只支持 mask / generate\"}");
        resp.end();
        return;
      }
      if (!name.empty()) {
        nlohmann::json spec;
        long long ts = 0;
        bool found = false;
        std::string fk = kind;
        if (!kind.empty()) {
          found = profiles_.get(kind, name, &spec, &ts);
        } else {
          if (profiles_.get("mask", name, &spec, &ts)) { fk = "mask"; found = true; }
          else if (profiles_.get("generate", name, &spec, &ts)) {
            fk = "generate"; found = true;
          }
        }
        if (!found) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "profile_not_found";
          e["error"] = "profile 不存在: " + name;
          resp.status(404).json_str(e.dump());
          resp.end();
          return;
        }
        nlohmann::json p;
        p["kind"] = fk;
        p["name"] = name;
        p["spec"] = spec;
        p["updated_at_ms"] = ts;
        nlohmann::json out;
        out["ok"] = true;
        out["profile"] = p;
        resp.json_str(out.dump());
        resp.end();
        return;
      }
      auto items = profiles_.list(kind);
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& p : items) {
        nlohmann::json o;
        o["kind"] = p.kind;
        o["name"] = p.name;
        o["spec"] = p.spec;
        o["updated_at_ms"] = p.updated_at_ms;
        arr.push_back(std::move(o));
      }
      nlohmann::json out;
      out["ok"] = true;
      out["count"] = items.size();
      out["profiles"] = std::move(arr);
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/profiles", [this](uvcpp_web_request& req,
                                      uvcpp_web_response& resp,
                                      uvcpp_web_next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto kit = doc.find("kind");
      auto nit = doc.find("name");
      auto sit = doc.find("spec");
      if (kit == doc.end() || !kit->is_string()) { bad("缺少 kind"); return; }
      if (nit == doc.end() || !nit->is_string()) { bad("缺少 name"); return; }
      if (sit == doc.end()) { bad("缺少 spec"); return; }
      if (!sit->is_object()) { bad("spec 必须是 JSON 对象"); return; }
      std::string err;
      if (!profiles_.upsert(kit->get<std::string>(), nit->get<std::string>(),
                            *sit, &err)) {
        bad(err);
        return;
      }
      nlohmann::json out;
      out["ok"] = true;
      out["kind"] = kit->get<std::string>();
      out["name"] = nit->get<std::string>();
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/profiles/delete", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto kit = doc.find("kind");
      auto nit = doc.find("name");
      if (kit == doc.end() || !kit->is_string()) { bad("缺少 kind"); return; }
      if (nit == doc.end() || !nit->is_string()) { bad("缺少 name"); return; }
      bool removed = false;
      std::string err;
      if (!profiles_.remove(kit->get<std::string>(), nit->get<std::string>(),
                            &removed, &err)) {
        bad(err);
        return;
      }
      nlohmann::json out;
      out["ok"] = true;
      out["kind"] = kit->get<std::string>();
      out["name"] = nit->get<std::string>();
      out["removed"] = removed;
      resp.json_str(out.dump());
      resp.end();
    });
  }

  bool exit_requested() const { return exit_flag_->load(); }

  static std::string self_exe_path() {
#ifdef _WIN32
    return uvcat_win_self_exe();
#else
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return "";
    buf[n] = '\0';
    return std::string(buf, static_cast<size_t>(n));
#endif
  }

  static std::string normalize_bind_text(const std::string& raw) {
    std::string b = trim_ws2(raw);
    if (b.size() >= 2 && b.front() == '[' && b.back() == ']')
      b = b.substr(1, b.size() - 2);
    return b;
  }

  /// 尝试 bind 指定地址/端口（不 listen），用于端口占用检测与重启等待
  static bool test_bind_available(const std::string& bind_raw, int port,
                                  std::string* err) {
    const std::string host = normalize_bind_text(bind_raw);
    const bool ipv6 = host.find(':') != std::string::npos;
    const int family = ipv6 ? AF_INET6 : AF_INET;
#ifdef _WIN32
    uvcat_win_init_sockets();
    SOCKET fd = ::socket(family, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
      if (err) *err = "socket 创建失败";
      return false;
    }
    BOOL one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<const char*>(&one), sizeof one);
    int rc = -1;
    if (ipv6) {
      struct sockaddr_in6 sa;
      std::memset(&sa, 0, sizeof sa);
      sa.sin6_family = AF_INET6;
      sa.sin6_port = htons(static_cast<uint16_t>(port));
      if (host.empty() || host == "::") {
        sa.sin6_addr = in6addr_any;
      } else if (::inet_pton(AF_INET6, host.c_str(), &sa.sin6_addr) != 1) {
        ::closesocket(fd);
        if (err) *err = "非法 IPv6 地址";
        return false;
      }
      rc = ::bind(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof sa);
    } else {
      struct sockaddr_in sa;
      std::memset(&sa, 0, sizeof sa);
      sa.sin_family = AF_INET;
      sa.sin_port = htons(static_cast<uint16_t>(port));
      if (host.empty() || host == "0.0.0.0") {
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
      } else if (::inet_pton(AF_INET, host.c_str(), &sa.sin_addr) != 1) {
        ::closesocket(fd);
        if (err) *err = "非法 IPv4 地址";
        return false;
      }
      rc = ::bind(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof sa);
    }
    const int saved_errno = WSAGetLastError();
    ::closesocket(fd);
    if (rc != 0) {
      if (err) *err = "端口不可用 (WSA " + std::to_string(saved_errno) + ")";
      return false;
    }
    return true;
#else
    const int fd = ::socket(family, SOCK_STREAM, 0);
    if (fd < 0) {
      if (err) *err = std::strerror(errno);
      return false;
    }
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    int rc = -1;
    if (ipv6) {
      struct sockaddr_in6 sa;
      std::memset(&sa, 0, sizeof sa);
      sa.sin6_family = AF_INET6;
      sa.sin6_port = htons(static_cast<uint16_t>(port));
      if (host.empty() || host == "::") {
        sa.sin6_addr = in6addr_any;
      } else if (::inet_pton(AF_INET6, host.c_str(), &sa.sin6_addr) != 1) {
        ::close(fd);
        if (err) *err = "非法 IPv6 地址";
        return false;
      }
      rc = ::bind(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof sa);
    } else {
      struct sockaddr_in sa;
      std::memset(&sa, 0, sizeof sa);
      sa.sin_family = AF_INET;
      sa.sin_port = htons(static_cast<uint16_t>(port));
      if (host.empty() || host == "0.0.0.0") {
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
      } else if (::inet_pton(AF_INET, host.c_str(), &sa.sin_addr) != 1) {
        ::close(fd);
        if (err) *err = "非法 IPv4 地址";
        return false;
      }
      rc = ::bind(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof sa);
    }
    const int saved_errno = errno;
    ::close(fd);
    if (rc != 0) {
      if (err) *err = std::strerror(saved_errno);
      return false;
    }
    return true;
#endif
  }

  static std::string server_url_for(const std::string& bind_raw, int port) {
    const std::string bind = normalize_bind_text(bind_raw);
    std::string host;
    if (bind == "0.0.0.0") host = "127.0.0.1";
    else if (bind == "::" || bind == "0:0:0:0:0:0:0:0") host = "[::1]";
    else if (bind.find(':') != std::string::npos) host = "[" + bind + "]";
    else host = bind;
    return "http://" + host + ":" + std::to_string(port);
  }

  /// 在响应之后 fork detached 子进程：等待旧进程退出/端口释放后 execv 同一可执行文件。
  static bool spawn_restart_process(const std::string& binary,
                                    const std::vector<std::string>& raw_args,
                                    const std::string& data_dir,
                                    const std::string& bind_raw, int port) {
#ifdef _WIN32
    (void)binary;
    (void)raw_args;
    (void)data_dir;
    (void)bind_raw;
    (void)port;
    return false;
#else
    if (binary.empty()) return false;
    const std::string bind = normalize_bind_text(bind_raw);
    std::vector<std::string> filtered;
    for (size_t i = 0; i < raw_args.size(); ++i) {
      const std::string& a = raw_args[i];
      if (a == "--allow-remote") continue;
      if (a == "--port" || a == "--bind") {
        if (i + 1 < raw_args.size()) ++i;
        continue;
      }
      filtered.push_back(a);
    }
    std::vector<std::string> args;
    args.push_back(binary);
    for (size_t i = 0; i < filtered.size(); ++i) args.push_back(filtered[i]);
    args.push_back("--data-dir");
    args.push_back(data_dir);
    args.push_back("--bind");
    args.push_back(bind);
    args.push_back("--port");
    args.push_back(std::to_string(port));
    std::vector<char*> argv;
    for (size_t i = 0; i < args.size(); ++i)
      argv.push_back(const_cast<char*>(args[i].c_str()));
    argv.push_back(nullptr);

    bool ipv6 = bind.find(':') != std::string::npos;
    struct sockaddr_storage ss;
    std::memset(&ss, 0, sizeof ss);
    socklen_t sslen = 0;
    if (ipv6) {
      struct sockaddr_in6 sa;
      std::memset(&sa, 0, sizeof sa);
      sa.sin6_family = AF_INET6;
      sa.sin6_port = htons(static_cast<uint16_t>(port));
      if (bind.empty() || bind == "::") sa.sin6_addr = in6addr_any;
      else if (::inet_pton(AF_INET6, bind.c_str(), &sa.sin6_addr) != 1) return false;
      std::memcpy(&ss, &sa, sizeof sa);
      sslen = sizeof sa;
    } else {
      struct sockaddr_in sa;
      std::memset(&sa, 0, sizeof sa);
      sa.sin_family = AF_INET;
      sa.sin_port = htons(static_cast<uint16_t>(port));
      if (bind.empty() || bind == "0.0.0.0") sa.sin_addr.s_addr = htonl(INADDR_ANY);
      else if (::inet_pton(AF_INET, bind.c_str(), &sa.sin_addr) != 1) return false;
      std::memcpy(&ss, &sa, sizeof sa);
      sslen = sizeof sa;
    }
    const std::string log_path = data_dir + "/restart.log";
    const char* log_cstr = log_path.c_str();
    const char* bin_cstr = binary.c_str();

    const pid_t pid = ::fork();
    if (pid < 0) return false;
    if (pid > 0) return true;
    ::setsid();
    const pid_t pid2 = ::fork();
    if (pid2 != 0) ::_exit(0);

    for (int fd = 3; fd < 1024; ++fd) ::close(fd);
    const int logfd = ::open(log_cstr, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (logfd >= 0) {
      ::dup2(logfd, 1);
      ::dup2(logfd, 2);
      if (logfd > 2) ::close(logfd);
    }
    bool free = false;
    for (int i = 0; i < 150; ++i) {
      const int fd = ::socket(ss.ss_family, SOCK_STREAM, 0);
      if (fd >= 0) {
        int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&ss), sslen) == 0) {
          ::close(fd);
          free = true;
          break;
        }
        ::close(fd);
      }
      struct timespec ts;
      ts.tv_sec = 0;
      ts.tv_nsec = 100 * 1000 * 1000;
      ::nanosleep(&ts, nullptr);
    }
    if (!free) {
      const char msg[] = "uvcat restart: 等待旧进程释放监听端口超时，重启失败\n";
      ssize_t wr = ::write(2, msg, sizeof(msg) - 1);
      (void)wr;
      ::_exit(1);
    }
    ::execv(bin_cstr, argv.data());
    const char msg[] = "uvcat restart: execv 失败，无法启动新进程\n";
    ssize_t wr = ::write(2, msg, sizeof(msg) - 1);
    (void)wr;
    ::_exit(127);
#endif
  }

  /// 服务器监控增强：锁视图 + 指标快照/历史
  void register_server_routes() {
    auto access_json = [](const AccessRules& a) {
      nlohmann::json j;
      j["whitelist_enabled"] = a.whitelist_enabled;
      j["blacklist_enabled"] = a.blacklist_enabled;
      j["whitelist"] = a.whitelist;
      j["blacklist"] = a.blacklist;
      return j;
    };
    auto settings_payload = [this, access_json](const ServerSettings& s) {
      nlohmann::json r;
      r["ok"] = true;
      r["bind"] = s.bind;
      r["port"] = s.port;
      r["access"] = access_json(s.access);
      r["current_bind"] = cfg_.bind;
      r["current_port"] = static_cast<int>(cfg_.port);
      r["restart_required"] =
          (s.bind != cfg_.bind || s.port != static_cast<int>(cfg_.port));
      r["data_dir"] = cfg_.data_dir;
      r["binary_path"] = self_exe_path();
      r["settings_path"] = server_settings_.path();
      return r;
    };

    app_.get("/api/server/settings", [this, settings_payload](
                                          uvcpp_web_request&,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next) {
      const ServerSettings s = server_settings_.get();
      resp.json_str(settings_payload(s).dump());
      resp.end();
    });

    app_.post("/api/server/settings", [this, settings_payload, access_json](
                                          uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next) {
      auto fail = [&resp](int status, const std::string& code,
                          const std::string& msg) {
        nlohmann::json e;
        e["ok"] = false;
        if (!code.empty()) e["code"] = code;
        e["error"] = msg;
        resp.status(status).json_str(e.dump());
        resp.end();
      };
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(body);
      } catch (const std::exception& e) {
        fail(400, "bad_request",
             std::string("请求体不是合法 JSON: ") + e.what());
        return;
      }
      if (!doc.is_object()) {
        fail(400, "bad_request", "请求体必须是 JSON 对象");
        return;
      }
      const ServerSettings old = server_settings_.get();
      ServerSettings cand = old;
      if (doc.contains("bind")) {
        if (!doc["bind"].is_string()) {
          fail(400, "invalid_bind", "bind 必须是字符串");
          return;
        }
        const std::string b = normalize_bind_text(doc["bind"].get<std::string>());
        if (!valid_bind_address(b)) {
          fail(400, "invalid_bind",
               "监听地址非法：仅支持 IPv4 / IPv6 地址（如 127.0.0.1、0.0.0.0、::1），不接受主机名");
          return;
        }
        cand.bind = b;
      }
      if (doc.contains("port")) {
        if (!doc["port"].is_number_integer()) {
          fail(400, "invalid_port", "port 必须是 1..65535 的整数");
          return;
        }
        const long long p = doc["port"].get<long long>();
        if (p < 1 || p > 65535) {
          fail(400, "invalid_port", "port 必须在 1..65535 之间（不能为 0）");
          return;
        }
        cand.port = static_cast<int>(p);
      }
      if (doc.contains("access")) {
        if (!doc["access"].is_object()) {
          fail(400, "invalid_access", "access 必须是对象");
          return;
        }
        const nlohmann::json& acc = doc["access"];
        if (acc.contains("whitelist_enabled")) {
          if (!acc["whitelist_enabled"].is_boolean()) {
            fail(400, "invalid_access", "access.whitelist_enabled 必须是布尔值");
            return;
          }
          cand.access.whitelist_enabled = acc["whitelist_enabled"].get<bool>();
        }
        if (acc.contains("blacklist_enabled")) {
          if (!acc["blacklist_enabled"].is_boolean()) {
            fail(400, "invalid_access", "access.blacklist_enabled 必须是布尔值");
            return;
          }
          cand.access.blacklist_enabled = acc["blacklist_enabled"].get<bool>();
        }
        auto parse_list = [&](const char* key,
                              std::vector<std::string>* dest) -> bool {
          if (!acc.contains(key)) return true;
          if (!acc[key].is_array()) {
            fail(400, "invalid_access",
                 std::string("access.") + key + " 必须是字符串数组");
            return false;
          }
          std::vector<std::string> in;
          for (size_t i = 0; i < acc[key].size(); ++i) {
            if (!acc[key][i].is_string()) {
              fail(400, "invalid_access",
                   std::string("access.") + key + " 列表项必须是字符串");
              return false;
            }
            in.push_back(acc[key][i].get<std::string>());
          }
          std::string lerr;
          std::vector<std::string> out;
          if (!normalize_access_list(in, &out, &lerr)) {
            fail(400, "invalid_access",
                 std::string("access.") + key + " 非法: " + lerr);
            return false;
          }
          *dest = out;
          return true;
        };
        if (!parse_list("whitelist", &cand.access.whitelist)) return;
        if (!parse_list("blacklist", &cand.access.blacklist)) return;
      }
      const bool confirmed =
          (doc.contains("confirm_lockout") &&
           doc["confirm_lockout"].is_boolean() &&
           doc["confirm_lockout"].get<bool>()) ||
          (doc.contains("force") && doc["force"].is_boolean() &&
           doc["force"].get<bool>());
      const int verdict = access_check(cand.access, req.peer_ip());
      if (verdict != 0 && !confirmed) {
        fail(400, "would_lock_out",
             "新的访问规则会阻止当前管理连接（来源 IP: " + req.peer_ip() +
                 "）。请将当前 IP 加入白名单，或传入 confirm_lockout:true 确认");
        return;
      }
      std::string serr;
      if (!server_settings_.set(cand, &serr)) {
        fail(500, "save_failed", "保存服务设置失败: " + serr);
        return;
      }
      const ServerSettings saved = server_settings_.get();
      nlohmann::json detail;
      detail["old"] = {{"bind", old.bind},
                       {"port", old.port},
                       {"access", access_json(old.access)}};
      detail["new"] = {{"bind", saved.bind},
                       {"port", saved.port},
                       {"access", access_json(saved.access)}};
      AuthInfo a = auth_for(req);
      audit_event(a, "server_settings_update", "", "", "", true, "", "", 0,
                  detail.dump());
      resp.json_str(settings_payload(saved).dump());
      resp.end();
    });

    app_.post("/api/server/restart", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      auto fail = [&resp](int status, const std::string& code,
                          const std::string& msg) {
        nlohmann::json e;
        e["ok"] = false;
        if (!code.empty()) e["code"] = code;
        e["error"] = msg;
        resp.status(status).json_str(e.dump());
        resp.end();
      };
      const ServerSettings saved = server_settings_.get();
      const std::string bind = normalize_bind_text(saved.bind);
      if (!valid_bind_address(bind) || saved.port < 1 || saved.port > 65535) {
        fail(400, "invalid_settings", "保存的监听配置非法，无法重启");
        return;
      }
      // 仅当目标端口与当前进程端口不同时才检测占用（同端口会在旧进程退出后释放）
      if (saved.port != static_cast<int>(cfg_.port)) {
        std::string berr;
        if (!test_bind_available(bind, saved.port, &berr)) {
          fail(400, "port_in_use",
               "目标监听地址 " + bind + ":" + std::to_string(saved.port) +
                   " 已被占用，无法重启：" + berr);
          return;
        }
      }
      const std::string binary = self_exe_path();
      if (binary.empty()) {
        fail(500, "no_binary_path", "无法解析当前可执行文件路径（/proc/self/exe）");
        return;
      }
      const std::string data_dir = cfg_.data_dir;
      const std::vector<std::string> raw_args = cfg_.raw_args;
      const std::string url = server_url_for(bind, saved.port);
      const int port = saved.port;
      std::shared_ptr<std::atomic<bool>> exit_flag = exit_flag_;
      std::thread([binary, raw_args, data_dir, bind, port, exit_flag]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        const bool ok =
            spawn_restart_process(binary, raw_args, data_dir, bind, port);
        if (ok) exit_flag->store(true);
      }).detach();
      AuthInfo a = auth_for(req);
      audit_event(a, "server_restart", "", "", "", true, "", "", 0,
                  "bind=" + bind + ";port=" + std::to_string(port));
      nlohmann::json r;
      r["ok"] = true;
      r["restarting"] = true;
      r["bind"] = bind;
      r["port"] = port;
      r["url"] = url;
      resp.json_str(r.dump());
      resp.end();
    });
  }

  /// 本地角色 / 权限与隐私模式配置
  void register_security_routes() {
    app_.get("/api/security/status", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      const SecurityConfig cfg = security_.config();
      const AuthInfo a = auth_for(req);
      nlohmann::json r;
      r["ok"] = true;
      r["auth_enabled"] = cfg.auth_enabled;
      r["local_login_enabled"] = cfg.local_login_enabled;
      r["is_local_request"] = is_local_request(req);
      r["privacy_mode"] = cfg.privacy_mode;
      r["active_template"] = cfg.active_template;
      r["guard_enabled"] = cfg.guard_enabled;
      r["guard"] = {{"enabled", cfg.guard_enabled},
                    {"block_drop_database", cfg.guard_block_drop_database},
                    {"block_delete_without_where", cfg.guard_block_delete_without_where},
                    {"block_update_without_where", cfg.guard_block_update_without_where},
                    {"block_truncate", cfg.guard_block_truncate},
                    {"block_system_settings", cfg.guard_block_system_settings}};
      r["authenticated"] = a.authenticated;
      if (a.authenticated) {
        r["user"] = {{"username", a.username}, {"role", a.role},
                     {"permissions", a.permissions}};
      }
      resp.json_str(r.dump());
      resp.end();
    });

    app_.get("/api/security/roles", [this](uvcpp_web_request&,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      auto rs = security_.list_roles();
      nlohmann::json roles = nlohmann::json::array();
      for (size_t i = 0; i < rs.size(); ++i) {
        roles.push_back({{"role", rs[i].name}, {"name", rs[i].name},
                         {"description", rs[i].description},
                         {"permissions", rs[i].permissions},
                         {"builtin", rs[i].builtin}});
      }
      nlohmann::json r;
      r["ok"] = true;
      r["roles"] = std::move(roles);
      r["all_permissions"] = nlohmann::json::array(
          {"data:real", "data:edit", "ddl:create", "ddl:alter", "ddl:drop",
           "ddl:maintenance", "mask:manage", "security:manage",
           "approval:request", "terminal.execute"});
      resp.json_str(r.dump());
      resp.end();
    });

    app_.get("/api/security/users", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      (void)req;
      auto users = security_.list_users();
      nlohmann::json arr = nlohmann::json::array();
      for (size_t i = 0; i < users.size(); ++i) {
        const UvcatUser& u = users[i];
        nlohmann::json o;
        o["username"] = u.username;
        o["role"] = u.role;
        o["enabled"] = u.enabled;
        o["permissions"] = security_.effective_permissions(u);
        o["custom_permissions"] = u.custom_permissions;
        o["created_at_ms"] = u.created_at_ms;
        o["has_token"] = !u.token.empty();
        o["has_password"] = !u.password_hash.empty();
        arr.push_back(std::move(o));
      }
      nlohmann::json r;
      r["ok"] = true;
      r["count"] = users.size();
      r["users"] = std::move(arr);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/security/users", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto uit = doc.find("username");
      if (uit == doc.end() || !uit->is_string() ||
          trim_ws2(uit->get<std::string>()).empty()) {
        bad("缺少 username"); return;
      }
      const std::string username = trim_ws2(uit->get<std::string>());
      if (username == "local") {
        bad("local 是内置账号，不可创建或修改");
        return;
      }
      UvcatUser existing;
      const bool exists = security_.get_user(username, &existing);
      UvcatUser u = existing;
      if (!exists) {
        u.username = username;
        u.enabled = true;
        u.created_at_ms = 0;
        u.role = "real";
      }
      auto rit = doc.find("role");
      if (rit != doc.end()) {
        if (!rit->is_string() || !SecurityStore::valid_role(rit->get<std::string>())) {
          bad("role 名称非法"); return;
        }
        UvcatRole rr;
        if (!security_.get_role(rit->get<std::string>(), &rr)) {
          bad("role 不存在: " + rit->get<std::string>()); return;
        }
        u.role = rit->get<std::string>();
      }
      auto eit = doc.find("enabled");
      if (eit != doc.end()) {
        if (!eit->is_boolean()) { bad("enabled 必须是布尔值"); return; }
        u.enabled = eit->get<bool>();
      }
      auto pit = doc.find("permissions");
      if (pit != doc.end()) {
        if (!pit->is_array()) { bad("permissions 必须是字符串数组"); return; }
        std::vector<std::string> perms;
        for (const auto& pv : *pit) {
          if (!pv.is_string() || !SecurityStore::valid_permission(pv.get<std::string>())) {
            bad("permissions 含未知权限"); return;
          }
          perms.push_back(pv.get<std::string>());
        }
        u.permissions = perms;
        u.custom_permissions = true;
      } else if (!exists) {
        u.permissions.clear();
        u.custom_permissions = false;
      }
      if (u.role == "masked") {
        if (u.custom_permissions) {
          for (size_t i = 0; i < u.permissions.size(); ++i) {
            const std::string& p = u.permissions[i];
            if (p == "data:real" || p == "data:edit" || p.rfind("ddl:", 0) == 0) {
              bad("masked 角色不能拥有 data:real / data:edit / ddl:* 权限"); return;
            }
          }
        }
      }
      auto pwit = doc.find("password");
      if (pwit != doc.end()) {
        if (!pwit->is_string()) { bad("password 必须是字符串"); return; }
        const std::string pw = pwit->get<std::string>();
        if (pw.size() < 4) { bad("password 至少 4 位"); return; }
        u.password_salt = SecurityStore::generate_token();
        u.password_hash = SecurityStore::hash_password(pw, u.password_salt);
      }
      auto clrpw = doc.find("clear_password");
      if (clrpw != doc.end()) {
        if (!clrpw->is_boolean()) { bad("clear_password 必须是布尔值"); return; }
        if (clrpw->get<bool>()) { u.password_salt.clear(); u.password_hash.clear(); }
      }
      bool token_changed = false;
      auto tit = doc.find("token");
      if (tit != doc.end()) {
        if (!tit->is_string()) { bad("token 必须是字符串"); return; }
        const std::string t = trim_ws2(tit->get<std::string>());
        if (!t.empty()) { u.token = t; token_changed = true; }
      }
      bool rotate = false;
      auto rot = doc.find("rotate_token");
      if (rot != doc.end()) {
        if (!rot->is_boolean()) { bad("rotate_token 必须是布尔值"); return; }
        rotate = rot->get<bool>();
      }
      if (!exists || rotate) {
        u.token = SecurityStore::generate_token();
        token_changed = true;
      }
      const SecurityConfig cur_cfg = security_.config();
      if (!cur_cfg.local_login_enabled &&
          !has_admin_capable_after_user(u.username, &u)) {
        bad(kLockoutMsg()); return;
      }
      std::string err;
      if (!security_.set_user(u, &err)) { bad(err); return; }
      UvcatUser saved;
      if (security_.get_user(u.username, &saved)) u = saved;
      nlohmann::json out;
      out["ok"] = true;
      out["created"] = !exists;
      out["user"] = {{"username", u.username}, {"role", u.role},
                     {"enabled", u.enabled},
                     {"permissions", security_.effective_permissions(u)},
                     {"custom_permissions", u.custom_permissions},
                     {"has_password", !u.password_hash.empty()},
                     {"created_at_ms", u.created_at_ms}};
      if (token_changed || exists) out["token"] = u.token;
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/security/users/delete", [this](uvcpp_web_request& req,
                                                   uvcpp_web_response& resp,
                                                   uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string username = json_get(body, "username");
      if (username.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 username\"}");
        resp.end(); return;
      }
      if (username == "local") {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"builtin_account\","
            "\"error\":\"local 是内置账号，不可删除\"}");
        resp.end(); return;
      }
      UvcatUser u;
      if (security_.get_user(username, &u)) {
        if (!security_.config().local_login_enabled &&
            !has_admin_capable_after_user(username, nullptr)) {
          resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                    json_escape(kLockoutMsg()) + "\"}");
          resp.end(); return;
        }
      }
      bool removed = false;
      std::string err;
      if (!security_.remove_user(username, &removed, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["removed"] = removed;
      r["username"] = username;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.get("/api/security/config", [this](uvcpp_web_request&,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      const SecurityConfig cfg = security_.config();
      nlohmann::json r;
      r["ok"] = true;
      r["config"] = {{"auth_enabled", cfg.auth_enabled},
                     {"local_login_enabled", cfg.local_login_enabled},
                     {"privacy_mode", cfg.privacy_mode},
                     {"active_template", cfg.active_template},
                     {"guard_enabled", cfg.guard_enabled},
                     {"guard_block_drop_database", cfg.guard_block_drop_database},
                     {"guard_block_delete_without_where", cfg.guard_block_delete_without_where},
                     {"guard_block_update_without_where", cfg.guard_block_update_without_where},
                     {"guard_block_truncate", cfg.guard_block_truncate},
                     {"guard_block_system_settings", cfg.guard_block_system_settings}};
      r["auth_enabled"] = cfg.auth_enabled;
      r["local_login_enabled"] = cfg.local_login_enabled;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/security/config", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      SecurityConfig cfg = security_.config();
      auto ait = doc.find("auth_enabled");
      if (ait != doc.end()) {
        if (!ait->is_boolean()) { bad("auth_enabled 必须是布尔值"); return; }
        cfg.auth_enabled = ait->get<bool>();
      }
      auto llit = doc.find("local_login_enabled");
      if (llit != doc.end()) {
        if (!llit->is_boolean()) { bad("local_login_enabled 必须是布尔值"); return; }
        cfg.local_login_enabled = llit->get<bool>();
      }
      auto pit = doc.find("privacy_mode");
      if (pit != doc.end()) {
        if (!pit->is_boolean()) { bad("privacy_mode 必须是布尔值"); return; }
        cfg.privacy_mode = pit->get<bool>();
      }
      auto tit = doc.find("active_template");
      if (tit != doc.end()) {
        if (!tit->is_string()) { bad("active_template 必须是字符串"); return; }
        const std::string tn = trim_ws2(tit->get<std::string>());
        if (!tn.empty() && !templates_.get(tn, nullptr)) {
          bad("脱敏模板不存在: " + tn); return;
        }
        cfg.active_template = tn;
      }
      struct GuardBool { const char* key; bool* field; };
      const GuardBool gbs[] = {
          {"guard_enabled", &cfg.guard_enabled},
          {"guard_block_drop_database", &cfg.guard_block_drop_database},
          {"guard_block_delete_without_where", &cfg.guard_block_delete_without_where},
          {"guard_block_update_without_where", &cfg.guard_block_update_without_where},
          {"guard_block_truncate", &cfg.guard_block_truncate},
          {"guard_block_system_settings", &cfg.guard_block_system_settings}};
      for (int gi = 0; gi < 6; ++gi) {
        auto git = doc.find(gbs[gi].key);
        if (git == doc.end()) continue;
        if (!git->is_boolean()) { bad(std::string(gbs[gi].key) + " 必须是布尔值"); return; }
        *gbs[gi].field = git->get<bool>();
      }
      if (cfg.privacy_mode && cfg.active_template.empty()) {
        bad("启用隐私模式前请先设置 active_template"); return;
      }
      if (!cfg.local_login_enabled && !has_enabled_admin_capable()) {
        bad(kLockoutMsg()); return;
      }
      std::string err;
      if (!security_.set_config(cfg, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      if (!cfg.local_login_enabled) {
        std::lock_guard<std::mutex> lk(local_login_tokens_mu_);
        local_login_tokens_.clear();
      }
      nlohmann::json r;
      r["ok"] = true;
      r["config"] = {{"auth_enabled", cfg.auth_enabled},
                     {"local_login_enabled", cfg.local_login_enabled},
                     {"privacy_mode", cfg.privacy_mode},
                     {"active_template", cfg.active_template},
                     {"guard_enabled", cfg.guard_enabled},
                     {"guard_block_drop_database", cfg.guard_block_drop_database},
                     {"guard_block_delete_without_where", cfg.guard_block_delete_without_where},
                     {"guard_block_update_without_where", cfg.guard_block_update_without_where},
                     {"guard_block_truncate", cfg.guard_block_truncate},
                     {"guard_block_system_settings", cfg.guard_block_system_settings}};
      r["auth_enabled"] = cfg.auth_enabled;
      r["local_login_enabled"] = cfg.local_login_enabled;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/security/roles", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto nit = doc.find("name");
      if (nit == doc.end()) nit = doc.find("role");
      if (nit == doc.end() || !nit->is_string() ||
          trim_ws2(nit->get<std::string>()).empty()) {
        bad("缺少 role/name"); return;
      }
      UvcatRole role;
      role.name = trim_ws2(nit->get<std::string>());
      auto dit = doc.find("description");
      if (dit != doc.end()) {
        if (!dit->is_string()) { bad("description 必须是字符串"); return; }
        role.description = dit->get<std::string>();
      }
      auto pit = doc.find("permissions");
      if (pit != doc.end()) {
        if (!pit->is_array()) { bad("permissions 必须是字符串数组"); return; }
        for (const auto& pv : *pit) {
          if (!pv.is_string() || !SecurityStore::valid_permission(pv.get<std::string>())) {
            bad("permissions 含未知权限"); return;
          }
          role.permissions.push_back(pv.get<std::string>());
        }
      }
      if (!security_.config().local_login_enabled &&
          !has_admin_capable_after_role(role.name, role.permissions)) {
        bad(kLockoutMsg()); return;
      }
      bool created = false;
      std::string err;
      if (!security_.set_role(role, &created, &err)) { bad(err); return; }
      UvcatRole saved;
      security_.get_role(role.name, &saved);
      nlohmann::json out;
      out["ok"] = true;
      out["created"] = created;
      out["role"] = {{"name", saved.name}, {"role", saved.name},
                     {"description", saved.description},
                     {"permissions", saved.permissions},
                     {"builtin", saved.builtin}};
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/security/roles/delete", [this](uvcpp_web_request& req,
                                                   uvcpp_web_response& resp,
                                                   uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string name = trim_ws2(json_get(body, "name"));
      if (name.empty()) name = trim_ws2(json_get(body, "role"));
      if (name.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end(); return;
      }
      bool removed = false;
      std::string err;
      if (!security_.remove_role(name, &removed, &err)) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["removed"] = removed;
      r["name"] = name;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/security/password", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next) {
      const AuthInfo a = auth_for(req);
      if (!a.authenticated || a.username == "local") {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"当前为本地无认证模式，请通过用户管理重置密码\"}");
        resp.end(); return;
      }
      std::string body(req.body_data(), req.body_size());
      std::string old_pw = json_get(body, "old_password");
      std::string new_pw = json_get(body, "new_password");
      if (new_pw.size() < 4) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"new_password 至少 4 位\"}");
        resp.end(); return;
      }
      UvcatUser u;
      if (!security_.get_user(a.username, &u)) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"用户不存在\"}");
        resp.end(); return;
      }
      if (!u.password_hash.empty()) {
        if (SecurityStore::hash_password(old_pw, u.password_salt) != u.password_hash) {
          resp.status(403).json_str(
              "{\"ok\":false,\"code\":\"invalid_credentials\",\"error\":\"原密码不正确\"}");
          resp.end(); return;
        }
      }
      u.password_salt = SecurityStore::generate_token();
      u.password_hash = SecurityStore::hash_password(new_pw, u.password_salt);
      std::string err;
      if (!security_.set_user(u, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      resp.json_str("{\"ok\":true,\"username\":\"" + json_escape(u.username) + "\"}");
      resp.end();
    });
  }

  // 终端命令窗口：真实本机 shell 执行（带权限校验与审计）
  void register_terminal_routes() {
    app_.post("/api/terminal/exec", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      auto fail = [&resp](int status, const std::string& code,
                          const std::string& msg) {
        nlohmann::json e;
        e["ok"] = false;
        if (!code.empty()) e["code"] = code;
        e["error"] = msg;
        resp.status(status).json_str(e.dump());
        resp.end();
      };
      AuthInfo a = auth_for(req);
      if (!auth_has_perm(a, "terminal.execute")) {
        audit_event(a, "terminal_exec", "", "", "", false, "forbidden",
                    "需要 终端命令窗口（terminal.execute）权限");
        fail(403, "forbidden", "需要 终端命令窗口（terminal.execute）权限");
        return;
      }
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(body);
      } catch (const std::exception& e) {
        fail(400, "bad_request",
             std::string("请求体不是合法 JSON: ") + e.what());
        return;
      }
      if (!doc.is_object()) {
        fail(400, "bad_request", "请求体必须是 JSON 对象");
        return;
      }
      auto cit = doc.find("command");
      if (cit == doc.end() || !cit->is_string()) {
        fail(400, "bad_request", "缺少 command（字符串）");
        return;
      }
      const std::string cmd = trim_ws2(cit->get<std::string>());
      if (cmd.empty()) {
        fail(400, "empty_command", "command 不能为空");
        return;
      }
      std::string cwd;
      auto cwdit = doc.find("cwd");
      if (cwdit != doc.end() && !cwdit->is_null()) {
        if (!cwdit->is_string()) {
          fail(400, "bad_request", "cwd 必须是字符串");
          return;
        }
        cwd = trim_ws2(cwdit->get<std::string>());
      }
      long long timeout_ms = 30000;
      auto tit = doc.find("timeout_ms");
      if (tit != doc.end() && !tit->is_null()) {
        if (!tit->is_number_integer()) {
          fail(400, "bad_request", "timeout_ms 必须是正整数");
          return;
        }
        timeout_ms = tit->get<long long>();
        if (timeout_ms <= 0 || timeout_ms > 300000) {
          fail(400, "bad_request", "timeout_ms 必须在 1..300000 之间");
          return;
        }
      }
      std::string resolved_cwd, cwd_err;
      if (!terminal_resolve_cwd(cwd, &resolved_cwd, &cwd_err)) {
        fail(400, "invalid_cwd", cwd_err);
        return;
      }
      run_async_status(resp, next,
                       [this, a, cmd, resolved_cwd, timeout_ms](
                           std::string* out) -> int {
        TerminalExecResult r =
            run_terminal_command(cmd, resolved_cwd, timeout_ms);
        nlohmann::json j;
        j["ok"] = r.ok;
        j["stdout"] = r.stdout_text;
        j["stderr"] = r.stderr_text;
        j["exit_code"] = r.exit_code;
        j["duration_ms"] = r.duration_ms;
        j["cwd"] = r.cwd;
        if (r.stdout_truncated) j["stdout_truncated"] = true;
        if (r.stderr_truncated) j["stderr_truncated"] = true;
        if (r.timed_out) {
          j["code"] = "timeout";
          j["error"] = r.error;
        } else if (!r.code.empty()) {
          j["code"] = r.code;
          j["error"] = r.error;
        }
        std::string audit_err = r.error;
        if (audit_err.empty() && r.exit_code != 0)
          audit_err = "exit_code=" + std::to_string(r.exit_code);
        const std::string acode =
            r.timed_out ? "timeout"
                        : (r.ok ? "" : (r.code.empty() ? "nonzero_exit" : r.code));
        audit_event(a, "terminal_exec", "", "", cmd, r.ok, acode, audit_err,
                    r.duration_ms,
                    "cwd=" + r.cwd + ";timeout_ms=" + std::to_string(timeout_ms));
        *out = j.dump(-1, ' ', false,
                      nlohmann::json::error_handler_t::replace);
        return 200;
      });
    });
  }

  // 认证登录/登出（Web 端账号密码登录换取 token）
  void register_auth_routes() {
    app_.post("/api/auth/login", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      std::string username = doc.is_object() && doc.contains("username") &&
                                     doc["username"].is_string()
                                 ? trim_ws2(doc["username"].get<std::string>()) : "";
      std::string password = doc.is_object() && doc.contains("password") &&
                                     doc["password"].is_string()
                                 ? doc["password"].get<std::string>() : "";
      UvcatUser u;
      if (username.empty() || !security_.get_user(username, &u) ||
          !u.enabled || u.password_hash.empty() ||
          SecurityStore::hash_password(password, u.password_salt) != u.password_hash) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = "invalid_credentials";
        e["error"] = "用户名或密码错误";
        resp.status(401).json_str(e.dump());
        resp.end(); return;
      }
      AuthInfo la;
      la.username = u.username; la.role = u.role; la.authenticated = true;
      la.permissions = security_.effective_permissions(u);
      audit_event(la, "login", "", "", "", true, "", "", 0, "password");
      nlohmann::json r;
      r["ok"] = true;
      r["token"] = u.token;
      r["user"] = {{"username", u.username}, {"role", u.role},
                   {"permissions", security_.effective_permissions(u)},
                   {"custom_permissions", u.custom_permissions}};
      r["auth_enabled"] = security_.config().auth_enabled;
      resp.json_str(r.dump());
      resp.end();
    });

    // 本地 local 直接登录：仅本机回环 + local_login_enabled=true 时签发 local/admin 令牌
    app_.post("/api/auth/local-login", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next) {
      auto deny = [&resp](const std::string& code, const std::string& msg) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = code;
        e["error"] = msg;
        resp.status(403).json_str(e.dump());
        resp.end();
      };
      if (!is_local_request(req)) {
        deny("not_local_request", "仅本机回环地址（127.0.0.1 / ::1 / localhost）允许本地 local 直接登录");
        return;
      }
      const SecurityConfig cfg = security_.config();
      if (!cfg.local_login_enabled) {
        deny("local_login_disabled", "本地 local 直接登录已关闭，请使用账号密码登录");
        return;
      }
      const std::string tok = SecurityStore::generate_token();
      {
        std::lock_guard<std::mutex> lk(local_login_tokens_mu_);
        local_login_tokens_.insert(tok);
      }
      AuthInfo la;
      la.username = "local";
      la.role = "admin";
      la.permissions = SecurityStore::default_permissions("admin");
      la.authenticated = true;
      audit_event(la, "login", "", "", "", true, "", "", 0, "local");
      nlohmann::json r;
      r["ok"] = true;
      r["token"] = tok;
      r["user"] = {{"username", "local"},
                   {"role", "admin"},
                   {"permissions", la.permissions}};
      r["auth_enabled"] = true;
      r["local_login_enabled"] = true;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/auth/logout", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next) {
      const AuthInfo a = auth_for(req);
      if (!a.authenticated) {
        resp.status(401).json_str(
            "{\"ok\":false,\"code\":\"unauthorized\",\"error\":\"需要认证令牌\"}");
        resp.end(); return;
      }
      if (a.username == "local") {
        std::string tok = trim_ws2(req.header("authorization"));
        const std::string lh = lower_str(tok);
        if (lh.size() > 7 && lh.compare(0, 7, "bearer ") == 0)
          tok = trim_ws2(tok.substr(7));
        if (tok.empty()) tok = trim_ws2(req.header("x-uvcat-token"));
        {
          std::lock_guard<std::mutex> lk(local_login_tokens_mu_);
          if (!tok.empty()) local_login_tokens_.erase(tok);
        }
        audit_event(a, "logout", "", "", "", true, "", "", 0, "local_token_removed");
        nlohmann::json r;
        r["ok"] = true;
        r["token_rotated"] = true;
        resp.json_str(r.dump());
        resp.end(); return;
      }
      UvcatUser u;
      if (!security_.get_user(a.username, &u)) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"用户不存在\"}");
        resp.end(); return;
      }
      u.token = SecurityStore::generate_token();
      std::string err;
      if (!security_.set_user(u, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      audit_event(a, "logout", "", "", "", true, "", "", 0, "token_rotated");
      nlohmann::json r;
      r["ok"] = true;
      r["token_rotated"] = true;
      resp.json_str(r.dump());
      resp.end();
    });
  }

  /// 当前登录身份：GET /api/auth/me
  /// 与 /api/security/status 同源，但把 username/role/permissions 也放在顶层，
  /// 方便前端直接判断是否已登录以及展开权限。
  void register_meta_extra_routes() {
    app_.get("/api/meta/datatypes", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      std::string eng = lower_str(qparam(req, "engine"));
      if (eng == "mongodb") eng = "mongo";
      if (eng.empty()) eng = "mysql";
      nlohmann::json cols = nlohmann::json::array();
      nlohmann::json idxs = nlohmann::json::array();
      if (eng == "mysql" || eng == "mariadb") {
        cols = {"INT","BIGINT","SMALLINT","TINYINT","MEDIUMINT",
                "DECIMAL(12,2)","DECIMAL(10,2)","FLOAT","DOUBLE",
                "CHAR(12)","VARCHAR(32)","VARCHAR(64)","VARCHAR(128)",
                "VARCHAR(255)","TEXT","MEDIUMTEXT","LONGTEXT","DATE",
                "DATETIME","TIMESTAMP","TIME","YEAR","BOOLEAN","JSON",
                "ENUM('a','b')","BINARY(16)","VARBINARY(255)","BLOB","BIT(1)"};
        idxs = {"BTREE","HASH","FULLTEXT"};
      } else if (eng == "postgres" || eng == "postgresql") {
        eng = "postgres";
        cols = {"SMALLINT","INTEGER","BIGINT","SERIAL","BIGSERIAL",
                "NUMERIC(12,2)","REAL","DOUBLE PRECISION","CHAR(12)",
                "VARCHAR(32)","VARCHAR(64)","VARCHAR(128)","VARCHAR(255)",
                "TEXT","BOOLEAN","DATE","TIME","TIMESTAMP","TIMESTAMPTZ",
                "UUID","JSON","JSONB","BYTEA","INET","CIDR"};
        idxs = {"BTREE","HASH","GIN","GiST","BRIN","SP-GiST"};
      } else if (eng == "oracle") {
        cols = {"NUMBER(10)","NUMBER(12,2)","FLOAT","BINARY_FLOAT",
                "BINARY_DOUBLE","CHAR(12)","VARCHAR2(32)","VARCHAR2(64)",
                "VARCHAR2(128)","VARCHAR2(255)","VARCHAR2(4000)","CLOB",
                "NCLOB","BLOB","RAW(16)","DATE","TIMESTAMP",
                "TIMESTAMP WITH TIME ZONE","INTERVAL DAY TO SECOND","ROWID"};
        idxs = {"BTREE","BITMAP"};
      } else if (eng == "sqlserver" || eng == "mssql") {
        eng = "sqlserver";
        cols = {"BIT","TINYINT","SMALLINT","INT","BIGINT","DECIMAL(12,2)",
                "NUMERIC(12,2)","MONEY","FLOAT","REAL","CHAR(12)","VARCHAR(32)",
                "VARCHAR(64)","VARCHAR(128)","VARCHAR(255)","NVARCHAR(64)",
                "NVARCHAR(128)","NVARCHAR(255)","NVARCHAR(MAX)","TEXT","NTEXT",
                "DATE","TIME","DATETIME","DATETIME2","DATETIMEOFFSET",
                "UNIQUEIDENTIFIER","VARBINARY(MAX)","XML"};
        idxs = {"NONCLUSTERED","CLUSTERED","COLUMNSTORE"};
      } else if (eng == "sqlite") {
        cols = {"INTEGER","BIGINT","SMALLINT","REAL","DOUBLE","NUMERIC",
                "DECIMAL(12,2)","TEXT","VARCHAR(32)","VARCHAR(64)","VARCHAR(128)",
                "VARCHAR(255)","CHAR(12)","BLOB","BOOLEAN","DATE","DATETIME",
                "TIMESTAMP","JSON"};
        idxs = {"BTREE"};
      } else if (eng == "mongo" || eng == "mongodb") {
        eng = "mongo";
        cols = {"String","Int32","Int64","Double","Decimal128","Boolean","Date",
                "ObjectId","Array","Object","Binary","Regex","Timestamp","Null"};
        idxs = {"ASC","DESC","HASHED","TEXT","2DSPHERE"};
      } else if (eng == "redis") {
        cols = {"STRING","HASH","LIST","SET","ZSET","STREAM","BITMAP","HLL","GEO"};
        idxs = nlohmann::json::array();
      } else {
        resp.status(400).json_str(std::string("{\"ok\":false,\"code\":\"unknown_engine\",\"error\":\"不支持的引擎: ") +
                                  json_escape(eng) + "\"}");
        resp.end();
        return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["engine"] = eng;
      r["column_types"] = cols;
      r["index_types"] = idxs;
      r["source"] = "backend";
      resp.json_str(r.dump());
      resp.end();
    });

    app_.get("/api/auth/me", [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next) {
      const SecurityConfig cfg = security_.config();
      const AuthInfo a = auth_for(req);
      nlohmann::json r;
      r["ok"] = true;
      r["auth_enabled"] = cfg.auth_enabled;
      r["local_login_enabled"] = cfg.local_login_enabled;
      r["is_local_request"] = is_local_request(req);
      r["authenticated"] = a.authenticated;
      if (a.authenticated) {
        r["username"] = a.username;
        r["role"] = a.role;
        r["permissions"] = a.permissions;
        r["user"] = {{"username", a.username}, {"role", a.role},
                     {"permissions", a.permissions}};
      }
      resp.json_str(r.dump());
      resp.end();
    });
  }

  // 治理：API Key / 审批 / 审计 / Skills
  void register_governance_routes() {
    auto key_json = [](const ApiKey& k) -> nlohmann::json {
      nlohmann::json o;
      o["name"] = k.name;
      o["key_prefix"] = k.key_prefix;
      o["enabled"] = k.enabled;
      o["permissions"] = k.permissions;
      o["allowed_connections"] = k.allowed_connections;
      o["allowed_schemas"] = k.allowed_schemas;
      o["created_at_ms"] = k.created_at_ms;
      o["expires_at_ms"] = k.expires_at_ms;
      return o;
    };
    app_.get("/api/api-keys", [this, key_json](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next) {
      (void)req;
      auto ks = api_keys_.list();
      nlohmann::json arr = nlohmann::json::array();
      for (size_t i = 0; i < ks.size(); ++i) arr.push_back(key_json(ks[i]));
      nlohmann::json r;
      r["ok"] = true;
      r["count"] = arr.size();
      r["keys"] = std::move(arr);
      r["storage"] = api_keys_.path();
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/api-keys", [this, key_json](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto nit = doc.find("name");
      if (nit == doc.end() || !nit->is_string() ||
          trim_ws2(nit->get<std::string>()).empty()) {
        bad("缺少 name"); return;
      }
      const std::string name = trim_ws2(nit->get<std::string>());
      ApiKey k;
      const bool exists = api_keys_.get(name, &k);
      if (!exists) {
        k.name = name;
        k.enabled = true;
        k.permissions = {"data:real"};
      }
      auto eit = doc.find("enabled");
      if (eit != doc.end()) {
        if (!eit->is_boolean()) { bad("enabled 必须是布尔值"); return; }
        k.enabled = eit->get<bool>();
      }
      auto pit = doc.find("permissions");
      if (pit != doc.end()) {
        if (!pit->is_array()) { bad("permissions 必须是字符串数组"); return; }
        k.permissions.clear();
        for (const auto& pv : *pit) {
          if (!pv.is_string() || !SecurityStore::valid_permission(pv.get<std::string>())) {
            bad("permissions 含未知权限"); return;
          }
          if (pv.get<std::string>() == "security:manage") {
            bad("API Key 不允许拥有 security:manage 权限"); return;
          }
          if (pv.get<std::string>() == "terminal.execute") {
            bad("API Key 不允许拥有 terminal.execute 权限"); return;
          }
          k.permissions.push_back(pv.get<std::string>());
        }
      }
      auto acit = doc.find("allowed_connections");
      if (acit != doc.end()) {
        if (!acit->is_array()) { bad("allowed_connections 必须是字符串数组"); return; }
        k.allowed_connections.clear();
        for (const auto& v : *acit)
          if (v.is_string() && !v.get<std::string>().empty())
            k.allowed_connections.push_back(v.get<std::string>());
      }
      auto asit = doc.find("allowed_schemas");
      if (asit != doc.end()) {
        if (!asit->is_array()) { bad("allowed_schemas 必须是字符串数组"); return; }
        k.allowed_schemas.clear();
        for (const auto& v : *asit)
          if (v.is_string() && !v.get<std::string>().empty())
            k.allowed_schemas.push_back(v.get<std::string>());
      }
      auto xit = doc.find("expires_at_ms");
      if (xit != doc.end()) {
        if (!xit->is_number_integer() && !xit->is_number_unsigned()) {
          bad("expires_at_ms 必须是整数"); return;
        }
        k.expires_at_ms = xit->get<long long>();
      }
      bool rotate = false;
      auto rot = doc.find("rotate");
      if (rot != doc.end()) {
        if (!rot->is_boolean()) { bad("rotate 必须是布尔值"); return; }
        rotate = rot->get<bool>();
      }
      std::string secret;
      const bool issue = !exists || rotate;
      if (issue) {
        secret = ApiKeyStore::generate_secret();
        k.salt = SecurityStore::generate_token();
        k.hash = SecurityStore::hash_password(secret, k.salt);
        k.key_prefix = secret.substr(0, 12);
      }
      std::string err;
      if (!api_keys_.set_key(k, &err)) { bad(err); return; }
      ApiKey saved;
      api_keys_.get(name, &saved);
      nlohmann::json out;
      out["ok"] = true;
      out["created"] = !exists;
      out["rotated"] = issue;
      if (issue) out["key"] = secret;
      out["api_key"] = key_json(saved);
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/api-keys/rotate", [this, key_json](uvcpp_web_request& req,
                                                       uvcpp_web_response& resp,
                                                       uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string name = trim_ws2(json_get(body, "name"));
      ApiKey k;
      if (name.empty() || !api_keys_.get(name, &k)) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"API Key 不存在\"}");
        resp.end(); return;
      }
      const std::string secret = ApiKeyStore::generate_secret();
      k.salt = SecurityStore::generate_token();
      k.hash = SecurityStore::hash_password(secret, k.salt);
      k.key_prefix = secret.substr(0, 12);
      std::string err;
      if (!api_keys_.set_key(k, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json out;
      out["ok"] = true;
      out["key"] = secret;
      out["api_key"] = key_json(k);
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/api-keys/delete", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string name = trim_ws2(json_get(body, "name"));
      if (name.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end(); return;
      }
      bool removed = false;
      std::string err;
      api_keys_.remove_key(name, &removed, &err);
      nlohmann::json r;
      r["ok"] = true;
      r["removed"] = removed;
      r["name"] = name;
      resp.json_str(r.dump());
      resp.end();
    });

    // ---- 审批 ----
    auto approval_json = [](const ApprovalRequest& r) -> nlohmann::json {
      nlohmann::json j;
      j["id"] = r.id;
      j["ts"] = r.ts;
      j["requester"] = r.requester;
      j["requester_type"] = r.requester_type;
      j["api_key_name"] = r.api_key_name;
      j["connection_id"] = r.connection_id;
      j["schema"] = r.schema;
      j["sql"] = r.sql;
      j["reason"] = r.reason;
      j["risk"] = r.risk;
      j["guard_rule"] = r.guard_rule;
      j["status"] = r.status;
      j["approver"] = r.approver;
      j["note"] = r.note;
      j["created_at_ms"] = r.created_at_ms;
      j["decided_at_ms"] = r.decided_at_ms;
      j["executed_at_ms"] = r.executed_at_ms;
      j["result_summary"] = r.result_summary;
      j["error"] = r.error;
      return j;
    };

    app_.post("/api/approvals/request", [this, approval_json](
                                            uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      std::string cid = doc.value("connection_id", "");
      std::string sql = doc.value("sql", "");
      std::string reason = doc.value("reason", "");
      if (cid.empty() || sql.empty()) { bad("缺少 connection_id 或 sql"); return; }
      auto* sess = sessions_.get(cid);
      if (!sess) { bad("unknown connection"); return; }
      const AuthInfo a = auth_for(req);
      if (!api_key_conn_allowed(a, cid)) {
        resp.status(403).json_str(
            "{\"ok\":false,\"code\":\"api_key_forbidden\",\"error\":\"API Key 无权访问该连接\"}");
        resp.end(); return;
      }
      const std::string def_schema = sess->backend() == "sqlite"
                                         ? std::string("main")
                                         : sess->database_name();
      if (!api_key_schema_allowed(a, def_schema)) {
        resp.status(403).json_str(
            "{\"ok\":false,\"code\":\"api_key_forbidden\",\"error\":\"API Key 无权访问该 Schema\"}");
        resp.end(); return;
      }
      std::string schema = doc.value("schema", "");
      if (schema.empty()) schema = def_schema;
      if (!api_key_schema_allowed(a, schema)) {
        resp.status(403).json_str(
            "{\"ok\":false,\"code\":\"api_key_forbidden\",\"error\":\"API Key 无权访问该 Schema\"}");
        resp.end(); return;
      }
      if (a.is_api_key) {
        const std::string bads = sql_schema_violation(a, sql);
        if (!bads.empty()) {
          const std::string sm = bads == "<dynamic-sql>"
              ? "API Key 限制了可访问 Schema，禁止执行存储过程/动态 SQL"
              : "API Key 无权访问 Schema: " + bads;
          resp.status(403).json_str(
              std::string("{\"ok\":false,\"code\":\"api_key_forbidden\",\"error\":\"") +
              json_escape(sm) + "\"}");
          resp.end(); return;
        }
      }
      const GuardConfig gcfg = guard_config_of(security_.config());
      GuardVerdict gv = analyze_dangerous_sql(sql, gcfg, false);
      ApprovalRequest ar;
      ar.requester = a.username;
      ar.requester_type = a.is_api_key ? "api_key"
                                       : (a.username == "local" ? "local" : "user");
      ar.api_key_name = a.api_key_name;
      ar.connection_id = cid;
      ar.schema = schema;
      ar.sql = sql;
      ar.reason = reason;
      ar.risk = gv.risk.empty() ? "low" : gv.risk;
      ar.guard_rule = gv.rule;
      ar.status = "pending";
      std::string err;
      if (!approvals_.create(&ar, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      audit_event(a, "approval_request", cid, schema, sql, true, "", "", 0,
                  "approval_id=" + std::to_string(ar.id) + " risk=" + ar.risk);
      nlohmann::json r;
      r["ok"] = true;
      r["approval"] = approval_json(ar);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.get("/api/approvals", [this, approval_json](uvcpp_web_request& req,
                                                     uvcpp_web_response& resp,
                                                     uvcpp_web_next) {
      const std::string* sp = req.query("status");
      auto items = approvals_.list(sp ? *sp : "");
      nlohmann::json arr = nlohmann::json::array();
      for (size_t i = 0; i < items.size(); ++i) arr.push_back(approval_json(items[i]));
      nlohmann::json r;
      r["ok"] = true;
      r["count"] = arr.size();
      r["approvals"] = std::move(arr);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/approvals/approve", [this, approval_json](
                                            uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      long long id = 0;
      if (doc.is_object() && doc.contains("id")) {
        if (doc["id"].is_number_integer()) id = doc["id"].get<long long>();
        else if (doc["id"].is_string()) {
          try { id = std::stoll(doc["id"].get<std::string>()); } catch (...) { id = 0; }
        }
      }
      if (id <= 0) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少有效的 id\"}");
        resp.end(); return;
      }
      bool do_execute = true;
      auto ex = doc.find("execute");
      if (ex != doc.end()) {
        if (!ex->is_boolean()) {
          resp.status(400).json_str("{\"ok\":false,\"error\":\"execute 必须是布尔值\"}");
          resp.end(); return;
        }
        do_execute = ex->get<bool>();
      }
      std::string note = doc.is_object() ? doc.value("note", "") : "";
      const AuthInfo a = auth_for(req);
      run_async(resp, next, [this, id, do_execute, note, a, approval_json](
                                std::string* out) {
        ApprovalRequest ar;
        if (!approvals_.get(id, &ar)) {
          nlohmann::json e;
          e["ok"] = false; e["code"] = "not_found"; e["error"] = "审批记录不存在";
          *out = e.dump(); return true;
        }
        if (ar.status != "pending") {
          nlohmann::json e;
          e["ok"] = false; e["code"] = "bad_state";
          e["error"] = "只有 pending 状态可以审批，当前: " + ar.status;
          *out = e.dump(); return true;
        }
        ar.status = "approved";
        ar.approver = a.username;
        ar.note = note;
        ar.decided_at_ms = static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        std::string err;
        approvals_.update(ar, &err);
        audit_event(a, "approval_approve", ar.connection_id, ar.schema, ar.sql,
                    true, "", "", 0, "approval_id=" + std::to_string(id));
        nlohmann::json r;
        r["ok"] = true;
        r["executed"] = false;
        if (do_execute) {
          DbSession* sess = sessions_.get(ar.connection_id);
          bool qok = false; std::string qerr;
          nlohmann::json qres;
          if (!sess) {
            qerr = "连接不存在: " + ar.connection_id;
          } else {
            qres = run_single_sql(*sess, ar.sql, &qok, &qerr);
          }
          ar.executed_at_ms = static_cast<long long>(
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::system_clock::now().time_since_epoch()).count());
          if (qok) {
            ar.status = "executed";
            ar.result_summary = "affected_rows=" +
                std::to_string(qres.value("affected_rows", 0LL)) +
                " rows=" + std::to_string(qres["rows"].size());
          } else {
            ar.status = "failed";
            ar.error = qerr;
          }
          approvals_.update(ar, &err);
          audit_event(a, "approval_execute", ar.connection_id, ar.schema,
                      ar.sql, qok, qok ? "" : "query_failed", qerr,
                      qres.value("elapsed_ms", 0LL),
                      "approval_id=" + std::to_string(id));
          r["executed"] = true;
          r["result"] = qres;
          if (!qok) { r["ok"] = false; r["error"] = qerr; r["code"] = "query_failed"; }
        }
        r["approval"] = approval_json(ar);
        *out = r.dump();
        return true;
      });
    });

    app_.post("/api/approvals/reject", [this, approval_json](
                                           uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      long long id = 0;
      std::string note;
      try {
        nlohmann::json doc = nlohmann::json::parse(body);
        if (doc.is_object() && doc.contains("id")) {
          if (doc["id"].is_number_integer()) id = doc["id"].get<long long>();
          else if (doc["id"].is_string()) {
            try { id = std::stoll(doc["id"].get<std::string>()); } catch (...) {}
          }
        }
        note = doc.value("note", "");
      } catch (...) {}
      if (id <= 0) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少有效的 id\"}");
        resp.end(); return;
      }
      ApprovalRequest ar;
      if (!approvals_.get(id, &ar)) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"审批记录不存在\"}");
        resp.end(); return;
      }
      if (ar.status != "pending" && ar.status != "approved") {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"当前状态不能驳回\"}");
        resp.end(); return;
      }
      const AuthInfo a = auth_for(req);
      ar.status = "rejected";
      ar.approver = a.username;
      ar.note = note;
      ar.decided_at_ms = static_cast<long long>(
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::system_clock::now().time_since_epoch()).count());
      std::string err;
      approvals_.update(ar, &err);
      audit_event(a, "approval_reject", ar.connection_id, ar.schema, ar.sql,
                  true, "", "", 0, "approval_id=" + std::to_string(id));
      nlohmann::json r;
      r["ok"] = true;
      r["approval"] = approval_json(ar);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/approvals/execute", [this, approval_json](
                                            uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      long long id = 0;
      try {
        nlohmann::json doc = nlohmann::json::parse(body);
        if (doc.is_object() && doc.contains("id")) {
          if (doc["id"].is_number_integer()) id = doc["id"].get<long long>();
          else if (doc["id"].is_string()) {
            try { id = std::stoll(doc["id"].get<std::string>()); } catch (...) {}
          }
        }
      } catch (...) {}
      if (id <= 0) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少有效的 id\"}");
        resp.end(); return;
      }
      const AuthInfo a = auth_for(req);
      run_async(resp, next, [this, id, a, approval_json](std::string* out) {
        ApprovalRequest ar;
        if (!approvals_.get(id, &ar)) {
          nlohmann::json e;
          e["ok"] = false; e["code"] = "not_found"; e["error"] = "审批记录不存在";
          *out = e.dump(); return true;
        }
        if (ar.status != "approved") {
          nlohmann::json e;
          e["ok"] = false; e["code"] = "bad_state";
          e["error"] = "只有 approved 状态可以执行，当前: " + ar.status;
          *out = e.dump(); return true;
        }
        DbSession* sess = sessions_.get(ar.connection_id);
        bool qok = false; std::string qerr; nlohmann::json qres;
        if (!sess) qerr = "连接不存在: " + ar.connection_id;
        else qres = run_single_sql(*sess, ar.sql, &qok, &qerr);
        ar.executed_at_ms = static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        if (qok) {
          ar.status = "executed";
          ar.result_summary = "affected_rows=" +
              std::to_string(qres.value("affected_rows", 0LL)) +
              " rows=" + std::to_string(qres["rows"].size());
        } else {
          ar.status = "failed";
          ar.error = qerr;
        }
        std::string err;
        approvals_.update(ar, &err);
        audit_event(a, "approval_execute", ar.connection_id, ar.schema, ar.sql,
                    qok, qok ? "" : "query_failed", qerr,
                    qres.value("elapsed_ms", 0LL),
                    "approval_id=" + std::to_string(id));
        nlohmann::json r;
        r["ok"] = qok;
        if (!qok) { r["code"] = "query_failed"; r["error"] = qerr; }
        r["executed"] = true;
        r["result"] = qres;
        r["approval"] = approval_json(ar);
        *out = r.dump();
        return true;
      });
    });

    // ---- 审计 ----
    auto audit_json = [](const AuditEntry& e) -> nlohmann::json {
      nlohmann::json j;
      j["id"] = e.id; j["ts"] = e.ts; j["actor"] = e.actor;
      j["actor_type"] = e.actor_type; j["action"] = e.action;
      j["connection_id"] = e.connection_id; j["schema"] = e.schema;
      j["sql"] = e.sql; j["ok"] = e.ok; j["code"] = e.code;
      j["error"] = e.error; j["elapsed_ms"] = e.elapsed_ms;
      j["detail"] = e.detail;
      return j;
    };
    app_.get("/api/audit", [this, audit_json](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next) {
      AuditFilter f;
      const std::string* v = req.query("actor"); if (v) f.actor = *v;
      v = req.query("action"); if (v) f.action = *v;
      v = req.query("connection_id"); if (v) f.connection_id = *v;
      v = req.query("code"); if (v) f.code = *v;
      v = req.query("ok");
      if (v && !v->empty()) {
        f.has_ok = true;
        f.ok = (*v == "1" || *v == "true");
      }
      size_t limit = 100;
      v = req.query("limit");
      if (v && !v->empty()) {
        try { limit = static_cast<size_t>(std::stoul(*v)); } catch (...) {}
      }
      v = req.query("before_id");
      if (v && !v->empty()) {
        try { f.before_id = std::stoll(*v); } catch (...) {}
      }
      bool has_more = false;
      auto items = audit_.list(f, limit, &has_more);
      nlohmann::json arr = nlohmann::json::array();
      for (size_t i = 0; i < items.size(); ++i) arr.push_back(audit_json(items[i]));
      nlohmann::json r;
      r["ok"] = true;
      r["count"] = arr.size();
      r["has_more"] = has_more;
      if (!items.empty()) r["next_before_id"] = items.back().id;
      r["storage"] = audit_.path();
      r["entries"] = std::move(arr);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/audit/replay", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      long long id = 0;
      if (doc.is_object() && doc.contains("id")) {
        if (doc["id"].is_number_integer()) id = doc["id"].get<long long>();
        else if (doc["id"].is_string()) {
          try { id = std::stoll(doc["id"].get<std::string>()); } catch (...) {}
        }
      }
      if (id <= 0) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少有效的 id\"}");
        resp.end(); return;
      }
      std::string cid = doc.is_object() ? doc.value("connection_id", "") : "";
      bool execute = true;
      if (doc.is_object() && doc.contains("execute")) {
        if (!doc["execute"].is_boolean()) {
          resp.status(400).json_str("{\"ok\":false,\"error\":\"execute 必须是布尔值\"}");
          resp.end(); return;
        }
        execute = doc["execute"].get<bool>();
      }
      const AuthInfo a = auth_for(req);
      AuditEntry e;
      if (!audit_.get(id, &e)) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"审计记录不存在\"}");
        resp.end(); return;
      }
      if (cid.empty()) cid = e.connection_id;
      if (!execute) {
        nlohmann::json r;
        r["ok"] = true;
        r["replayed_id"] = id;
        r["sql"] = e.sql;
        r["executed"] = false;
        resp.json_str(r.dump());
        resp.end(); return;
      }
      auto* sess = sessions_.get(cid);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end(); return;
      }
      if (!api_key_conn_allowed(a, cid)) {
        resp.status(403).json_str(
            "{\"ok\":false,\"code\":\"api_key_forbidden\",\"error\":\"API Key 无权访问该连接\"}");
        resp.end(); return;
      }
      std::string pcode, pmsg;
      if (!sql_permissions_ok(a, e.sql, &pcode, &pmsg)) {
        resp.status(403).json_str("{\"ok\":false,\"code\":\"" + pcode +
                                  "\",\"error\":\"" + json_escape(pmsg) + "\"}");
        resp.end(); return;
      }
      const GuardConfig gcfg = guard_config_of(security_.config());
      GuardVerdict gv = analyze_dangerous_sql(e.sql, gcfg, true);
      if (gv.blocked) {
        audit_event(a, "guard_blocked", cid, e.schema, e.sql, false,
                    "dangerous_sql", gv.reason, 0, gv.rule);
        resp.status(403).json_str("{\"ok\":false,\"code\":\"dangerous_sql\","
                                  "\"error\":\"" + json_escape(gv.reason) + "\"}");
        resp.end(); return;
      }
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (!resolve_mask_runtime(a, "", false, true, &mask_rt, &mask_tname,
                                &do_mask, &mcode, &merr)) {
        nlohmann::json er;
        er["ok"] = false; er["code"] = mcode; er["error"] = merr;
        resp.status(400).json_str(er.dump());
        resp.end(); return;
      }
      run_async(resp, next, [this, sess, e, id, cid, a, mask_rt, do_mask](
                                std::string* out) {
        ResultSet rs = sess->query(e.sql);
        std::string dbn = sess->backend() == "sqlite" ? "main" : sess->database_name();
        if (rs.ok && do_mask) mask_rt.mask_result(&rs, e.sql, dbn);
        audit_event(a, "audit_replay", cid, dbn, e.sql, rs.ok,
                    rs.ok ? "" : "query_failed",
                    rs.ok ? "" : sanitize_error(rs.error), rs.elapsed_ms,
                    do_mask ? "masked" : "");
        std::ostringstream o;
        o << "{\"ok\":" << (rs.ok ? "true" : "false")
          << ",\"replayed_id\":" << id
          << ",\"executed\":true"
          << ",\"sql\":\"" << json_escape(e.sql) << "\""
          << ",\"masked\":" << (do_mask ? "true" : "false");
        if (!rs.ok)
          o << ",\"error\":\"" << json_escape(sanitize_error(rs.error)) << "\"";
        o << ",\"result\":" << result_to_json(rs, nullptr, false) << "}";
        *out = o.str();
        return true;
      });
    });

    app_.post("/api/audit/clear", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next) {
      (void)req;
      std::string err;
      if (!audit_.clear(&err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      resp.json_str("{\"ok\":true,\"cleared\":true}");
      resp.end();
    });

    // ---- 日志查询 ----
    auto log_json = [](const LogEntry& e) -> nlohmann::json {
      nlohmann::json j;
      j["id"] = e.id; j["ts"] = e.ts; j["category"] = e.category;
      j["ok"] = e.ok; j["sql"] = e.sql; j["error"] = e.error;
      j["code"] = e.code; j["elapsed_ms"] = e.elapsed_ms;
      j["connection_id"] = e.connection_id; j["schema"] = e.schema;
      j["actor"] = e.actor; j["action"] = e.action;
      j["detail"] = e.detail; j["source"] = e.source;
      return j;
    };
    auto log_settings_json = [](const LogSettings& st) -> nlohmann::json {
      nlohmann::json j;
      j["sql_enabled"] = st.sql_enabled;
      j["error_enabled"] = st.error_enabled;
      j["exception_enabled"] = st.exception_enabled;
      j["retention_days"] = st.retention_days;
      return j;
    };
    app_.get("/api/logs", [this, log_json, log_settings_json](uvcpp_web_request& req,
                                                              uvcpp_web_response& resp,
                                                              uvcpp_web_next) {
      LogFilter f;
      const std::string* v = req.query("category"); if (v) f.category = *v;
      v = req.query("q"); if (!v) v = req.query("keyword"); if (v) f.keyword = *v;
      v = req.query("connection_id"); if (v) f.connection_id = *v;
      v = req.query("action"); if (v) f.action = *v;
      v = req.query("ok");
      if (v && !v->empty()) {
        f.has_ok = true;
        f.ok = (*v == "1" || *v == "true");
      }
      v = req.query("sql_only");
      if (v && !v->empty()) f.sql_only = (*v == "1" || *v == "true");
      size_t limit = 200;
      v = req.query("limit");
      if (v && !v->empty()) {
        try { limit = static_cast<size_t>(std::stoul(*v)); } catch (...) {}
      }
      v = req.query("before_id");
      if (v && !v->empty()) {
        try { f.before_id = std::stoll(*v); } catch (...) {}
      }
      bool has_more = false;
      size_t total = 0;
      auto items = logs_.list(f, limit, &has_more, &total);
      nlohmann::json arr = nlohmann::json::array();
      for (size_t i = 0; i < items.size(); ++i) arr.push_back(log_json(items[i]));
      nlohmann::json r;
      r["ok"] = true;
      r["count"] = arr.size();
      r["total"] = total;
      r["has_more"] = has_more;
      if (!items.empty()) r["next_before_id"] = items.back().id;
      r["storage"] = logs_.path();
      r["settings"] = log_settings_json(logs_.settings());
      r["logs"] = std::move(arr);
      resp.json_str(r.dump());
      resp.end();
    });
    app_.get("/api/logs/settings", [this, log_settings_json](uvcpp_web_request&,
                                                             uvcpp_web_response& resp,
                                                             uvcpp_web_next) {
      nlohmann::json r;
      r["ok"] = true;
      r["settings"] = log_settings_json(logs_.settings());
      r["storage"] = logs_.path();
      r["size"] = logs_.size();
      resp.json_str(r.dump());
      resp.end();
    });
    app_.post("/api/logs/settings", [this, log_settings_json](uvcpp_web_request& req,
                                                              uvcpp_web_response& resp,
                                                              uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc = nlohmann::json::parse(body, nullptr, false);
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (doc.is_discarded() || !doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      LogSettings cur = logs_.settings();
      if (doc.contains("sql_enabled")) {
        if (!doc["sql_enabled"].is_boolean()) { bad("sql_enabled 必须是布尔值"); return; }
        cur.sql_enabled = doc["sql_enabled"].get<bool>();
      }
      if (doc.contains("error_enabled")) {
        if (!doc["error_enabled"].is_boolean()) { bad("error_enabled 必须是布尔值"); return; }
        cur.error_enabled = doc["error_enabled"].get<bool>();
      }
      if (doc.contains("exception_enabled")) {
        if (!doc["exception_enabled"].is_boolean()) { bad("exception_enabled 必须是布尔值"); return; }
        cur.exception_enabled = doc["exception_enabled"].get<bool>();
      }
      if (doc.contains("retention_days")) {
        if (!doc["retention_days"].is_number_integer()) { bad("retention_days 必须是整数"); return; }
        const long long d = doc["retention_days"].get<long long>();
        if (d < 1 || d > 3650) { bad("retention_days 必须在 1-3650 之间"); return; }
        cur.retention_days = static_cast<int>(d);
      }
      std::string err;
      if (!logs_.set_settings(cur, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["settings"] = log_settings_json(logs_.settings());
      r["storage"] = logs_.path();
      r["size"] = logs_.size();
      resp.json_str(r.dump());
      resp.end();
    });
    app_.post("/api/logs/clear", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc = nlohmann::json::parse(body, nullptr, false);
      std::string category;
      if (doc.is_object() && doc.contains("category") && doc["category"].is_string())
        category = doc["category"].get<std::string>();
      std::string err;
      size_t removed = 0;
      if (!logs_.clear(category, &err, &removed)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["cleared"] = true;
      r["removed"] = removed;
      resp.json_str(r.dump());
      resp.end();
    });
    app_.post("/api/logs/prune", [this](uvcpp_web_request&,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next) {
      const size_t removed = logs_.prune_expired();
      nlohmann::json r;
      r["ok"] = true;
      r["removed"] = removed;
      r["size"] = logs_.size();
      resp.json_str(r.dump());
      resp.end();
    });

    // ---- Skills ----
    auto skill_json = [](const SkillDef& s, bool with_content) -> nlohmann::json {
      nlohmann::json o;
      o["name"] = s.name;
      o["title"] = s.title;
      o["description"] = s.description;
      o["version"] = s.version;
      o["source"] = s.source;
      o["installed"] = s.installed;
      o["enabled"] = s.enabled;
      o["path"] = s.path;
      o["updated_at_ms"] = s.updated_at_ms;
      if (with_content) o["content"] = s.content;
      return o;
    };
    app_.get("/api/skills", [this, skill_json](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next) {
      const std::string* namep = req.query("name");
      const std::string* inc = req.query("include_content");
      bool with_content = inc && (*inc == "1" || *inc == "true");
      if (namep && !namep->empty()) {
        SkillDef s;
        if (!skills_.get(*namep, &s)) {
          resp.status(404).json_str("{\"ok\":false,\"error\":\"技能不存在\"}");
          resp.end(); return;
        }
        nlohmann::json r;
        r["ok"] = true;
        r["skill"] = skill_json(s, true);
        resp.json_str(r.dump());
        resp.end(); return;
      }
      auto items = skills_.list();
      nlohmann::json arr = nlohmann::json::array();
      for (size_t i = 0; i < items.size(); ++i)
        arr.push_back(skill_json(items[i], with_content));
      nlohmann::json r;
      r["ok"] = true;
      r["count"] = arr.size();
      r["storage"] = skills_.path();
      r["skills_dir"] = skills_.skills_dir();
      r["skills"] = std::move(arr);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.get("/api/skills/download", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      const std::string* namep = req.query("name");
      if (!namep || namep->empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end(); return;
      }
      SkillDef s;
      if (!skills_.get(*namep, &s)) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"技能不存在\"}");
        resp.end(); return;
      }
      resp.set_header("Content-Type", "text/markdown; charset=utf-8");
      resp.set_header("Content-Disposition",
                      "attachment; filename=\"" + s.name + "-SKILL.md\"");
      resp.body(s.content, "text/markdown; charset=utf-8");
      resp.end();
    });

    app_.post("/api/skills/install", [this, skill_json](uvcpp_web_request& req,
                                                        uvcpp_web_response& resp,
                                                        uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      if (!doc.is_object() || !doc.contains("name") || !doc["name"].is_string()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end(); return;
      }
      const std::string name = doc["name"].get<std::string>();
      std::string err;
      bool ok = false;
      if (doc.contains("content") && doc["content"].is_string() &&
          !doc["content"].get<std::string>().empty()) {
        SkillDef s;
        s.name = name;
        s.title = doc.value("title", name);
        s.description = doc.value("description", "");
        s.content = doc["content"].get<std::string>();
        s.enabled = doc.value("enabled", true);
        ok = skills_.upsert_custom(s, &err);
      } else {
        ok = skills_.install_official(name, &err);
      }
      if (!ok) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      SkillDef s;
      skills_.get(name, &s);
      nlohmann::json r;
      r["ok"] = true;
      r["skill"] = skill_json(s, false);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/skills/upload", [this, skill_json](uvcpp_web_request& req,
                                                       uvcpp_web_response& resp,
                                                       uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      if (!doc.is_object() || !doc.contains("name") || !doc["name"].is_string() ||
          !doc.contains("content") || !doc["content"].is_string()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"需要 name 与 content\"}");
        resp.end(); return;
      }
      SkillDef s;
      s.name = doc["name"].get<std::string>();
      s.title = doc.value("title", s.name);
      s.description = doc.value("description", "");
      s.version = doc.value("version", "1.0.0");
      s.content = doc["content"].get<std::string>();
      s.enabled = doc.value("enabled", true);
      std::string err;
      if (!skills_.upsert_custom(s, &err)) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      SkillDef saved;
      skills_.get(s.name, &saved);
      nlohmann::json r;
      r["ok"] = true;
      r["skill"] = skill_json(saved, false);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/skills/enable", [this, skill_json](uvcpp_web_request& req,
                                                       uvcpp_web_response& resp,
                                                       uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (...) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end(); return;
      }
      if (!doc.is_object() || !doc.contains("name") || !doc["name"].is_string()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end(); return;
      }
      bool enabled = doc.value("enabled", true);
      bool found = false;
      std::string err;
      skills_.set_enabled(doc["name"].get<std::string>(), enabled, &found, &err);
      if (!found) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"技能不存在\"}");
        resp.end(); return;
      }
      SkillDef s;
      skills_.get(doc["name"].get<std::string>(), &s);
      nlohmann::json r;
      r["ok"] = true;
      r["skill"] = skill_json(s, false);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/skills/delete", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string name = json_get(body, "name");
      if (name.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end(); return;
      }
      bool removed = false;
      std::string err;
      skills_.remove(name, &removed, &err);
      nlohmann::json r;
      r["ok"] = true;
      r["removed"] = removed;
      r["name"] = name;
      resp.json_str(r.dump());
      resp.end();
    });
  }

  // MCP（Model Context Protocol）HTTP JSON-RPC 接口：/mcp
  void register_mcp_route() {
    app_.post("/mcp", [this](uvcpp_web_request& req, uvcpp_web_response& resp,
                             uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        nlohmann::json er;
        er["jsonrpc"] = "2.0";
        er["id"] = nullptr;
        er["error"] = {{"code", -32700}, {"message", "Parse error"}};
        resp.status(400).json_str(er.dump());
        resp.end();
        return;
      }
      if (!doc.is_object()) {
        nlohmann::json er;
        er["jsonrpc"] = "2.0";
        er["id"] = nullptr;
        er["error"] = {{"code", -32600}, {"message", "Invalid Request"}};
        resp.status(400).json_str(er.dump());
        resp.end();
        return;
      }
      const bool has_id = doc.contains("id");
      nlohmann::json idv = has_id ? doc["id"] : nlohmann::json(nullptr);
      const std::string method = doc.value("method", "");
      nlohmann::json params = doc.contains("params") && doc["params"].is_object()
                                  ? doc["params"] : nlohmann::json::object();
      const AuthInfo a = auth_for(req);
      const bool auth_ok = a.is_api_key ||
          (a.auth_required && a.authenticated && a.username != "local");
      auto rpc_error = [&](int http_status, int code, const std::string& msg,
                           const std::string& data = "") {
        nlohmann::json er;
        er["jsonrpc"] = "2.0";
        er["id"] = idv;
        er["error"] = {{"code", code}, {"message", msg}};
        if (!data.empty()) er["error"]["data"] = data;
        resp.status(http_status).json_str(er.dump());
        resp.end();
      };
      if (!auth_ok) {
        rpc_error(401, -32001,
                  "需要有效的 API Key（Authorization: Bearer <key> 或 X-API-Key）");
        return;
      }
      if (method.rfind("notifications/", 0) == 0) {
        resp.status(202).end();
        return;
      }
      auto rpc_ok = [&](const nlohmann::json& result) {
        nlohmann::json out;
        out["jsonrpc"] = "2.0";
        out["id"] = idv;
        out["result"] = result;
        resp.json_str(out.dump());
        resp.end();
      };
      if (method == "initialize") {
        const std::string pv = params.value("protocolVersion", "2025-03-26");
        nlohmann::json result;
        result["protocolVersion"] = pv;
        result["capabilities"] = {
            {"tools", {{"listChanged", false}}},
            {"resources", {{"listChanged", false}}},
            {"prompts", {{"listChanged", false}}}};
        result["serverInfo"] = {{"name", "uvcat"}, {"version", "0.1.0"}};
        result["instructions"] =
            "UVcat local database service. Use uvcat_list_connections / uvcat_query "
            "to inspect data according to the API Key permissions; use "
            "uvcat_request_approval for writes or DDL; skills are exposed as "
            "skill:// resources.";
        rpc_ok(result);
        return;
      }
      if (method == "ping") {
        rpc_ok(nlohmann::json::object());
        return;
      }
      if (method == "prompts/list") {
        nlohmann::json result;
        result["prompts"] = nlohmann::json::array();
        rpc_ok(result);
        return;
      }
      if (method == "tools/list") {
        auto schema_obj = [](const std::string& props_json) -> nlohmann::json {
          nlohmann::json s = nlohmann::json::parse(props_json);
          s["type"] = "object";
          return s;
        };
        nlohmann::json tools = nlohmann::json::array();
        tools.push_back({{"name", "uvcat_list_connections"},
                         {"description", "列出当前已连接且本 API Key 有权访问的数据库连接"},
                         {"inputSchema", schema_obj("{\"properties\":{}}")}});
        tools.push_back({{"name", "uvcat_list_schemas"},
                         {"description", "列出指定连接下的数据库/Schema"},
                         {"inputSchema", schema_obj("{\"properties\":{\"connection_id\":{\"type\":\"string\"}},\"required\":[\"connection_id\"]}")}});
        tools.push_back({{"name", "uvcat_list_tables"},
                         {"description", "列出连接+Schema 下的表/视图"},
                         {"inputSchema", schema_obj("{\"properties\":{\"connection_id\":{\"type\":\"string\"},\"schema\":{\"type\":\"string\"}},\"required\":[\"connection_id\"]}")}});
        tools.push_back({{"name", "uvcat_describe_table"},
                         {"description", "查看表的列、类型、注释、主键与可空信息"},
                         {"inputSchema", schema_obj("{\"properties\":{\"connection_id\":{\"type\":\"string\"},\"schema\":{\"type\":\"string\"},\"table\":{\"type\":\"string\"}},\"required\":[\"connection_id\",\"table\"]}")}});
        tools.push_back({{"name", "uvcat_query"},
                         {"description", "执行 SQL 查询（遵循 API Key 权限；无 data:real 权限时结果自动脱敏；写/DDL 需权限且受危险命令拦截）"},
                         {"inputSchema", schema_obj("{\"properties\":{\"connection_id\":{\"type\":\"string\"},\"sql\":{\"type\":\"string\"},\"params\":{\"type\":\"array\"}},\"required\":[\"connection_id\",\"sql\"]}")}});
        tools.push_back({{"name", "uvcat_request_approval"},
                         {"description", "提交需要管理员审批执行的 SQL（写操作/DDL/危险 SQL），需 approval:request 权限"},
                         {"inputSchema", schema_obj("{\"properties\":{\"connection_id\":{\"type\":\"string\"},\"schema\":{\"type\":\"string\"},\"sql\":{\"type\":\"string\"},\"reason\":{\"type\":\"string\"}},\"required\":[\"connection_id\",\"sql\"]}")}});
        tools.push_back({{"name", "uvcat_get_approval"},
                         {"description", "查看审批申请状态与结果（需 approval:request 或 security:manage）"},
                         {"inputSchema", schema_obj("{\"properties\":{\"id\":{\"type\":\"integer\"}},\"required\":[\"id\"]}")}});
        tools.push_back({{"name", "uvcat_list_skills"},
                         {"description", "列出 UVcat 技能（官方/自定义，安装与启用状态）"},
                         {"inputSchema", schema_obj("{\"properties\":{\"include_content\":{\"type\":\"boolean\"}}}")}});
        tools.push_back({{"name", "uvcat_read_skill"},
                         {"description", "读取已安装并启用的技能 SKILL.md 内容"},
                         {"inputSchema", schema_obj("{\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"]}")}});
        nlohmann::json result;
        result["tools"] = std::move(tools);
        rpc_ok(result);
        return;
      }
      if (method == "resources/list") {
        auto items = skills_.list();
        nlohmann::json arr = nlohmann::json::array();
        for (size_t i = 0; i < items.size(); ++i) {
          if (!items[i].installed || !items[i].enabled) continue;
          nlohmann::json r;
          r["uri"] = "skill://" + items[i].name;
          r["name"] = items[i].name;
          r["title"] = items[i].title;
          r["description"] = items[i].description;
          r["mimeType"] = "text/markdown";
          arr.push_back(std::move(r));
        }
        nlohmann::json result;
        result["resources"] = std::move(arr);
        rpc_ok(result);
        return;
      }
      if (method == "resources/read") {
        std::string uri = params.value("uri", "");
        std::string name = uri;
        if (name.rfind("skill://", 0) == 0) name = name.substr(8);
        SkillDef s;
        if (name.empty() || !skills_.get(name, &s) || !s.installed || !s.enabled) {
          rpc_error(200, -32002, "技能资源不存在或未启用: " + uri);
          return;
        }
        nlohmann::json content;
        content["uri"] = "skill://" + s.name;
        content["mimeType"] = "text/markdown";
        content["text"] = s.content;
        nlohmann::json result;
        result["contents"] = nlohmann::json::array({content});
        rpc_ok(result);
        return;
      }
      if (method != "tools/call") {
        rpc_error(200, -32601, "Method not found: " + method);
        return;
      }
      const std::string tool = params.value("name", "");
      nlohmann::json args = params.contains("arguments") && params["arguments"].is_object()
                                ? params["arguments"] : nlohmann::json::object();
      const bool has_id_copy = has_id;
      nlohmann::json idv_copy = idv;
      // 工具调用统一在异步线程执行（可能查库）
      struct McpReply {
        nlohmann::json result;
        nlohmann::json error;
        bool has_error = false;
        int err_code = 0;
      };
      std::shared_ptr<McpReply> reply(new McpReply());
      run_async(resp, next, [this, a, tool, args, has_id_copy, idv_copy, reply](
                                std::string* out) {
        auto tool_text = [](const std::string& text, bool is_error) {
          nlohmann::json r;
          r["content"] = nlohmann::json::array(
              {nlohmann::json{{"type", "text"}, {"text", text}}});
          r["isError"] = is_error;
          return r;
        };
        auto tool_json = [](const nlohmann::json& payload, bool is_error) {
          nlohmann::json r;
          r["content"] = nlohmann::json::array(
              {nlohmann::json{{"type", "text"},
                              {"text", payload.dump(-1, ' ', false,
                                                    nlohmann::json::error_handler_t::replace)}}});
          if (!is_error && payload.is_object()) r["structuredContent"] = payload;
          r["isError"] = is_error;
          return r;
        };
        auto tool_err = [&](const std::string& code, const std::string& msg) {
          nlohmann::json p;
          p["ok"] = false; p["code"] = code; p["error"] = msg;
          return tool_json(p, true);
        };
        auto arg_str = [&](const char* key) -> std::string {
          if (!args.contains(key) || !args[key].is_string()) return "";
          return args[key].get<std::string>();
        };
        auto resolve_sess = [&](const std::string& cid, DbSession** out,
                                std::string* err) -> bool {
          if (cid.empty()) { *err = "缺少 connection_id"; return false; }
          if (!api_key_conn_allowed(a, cid)) {
            *err = "API Key 无权访问该连接";
            return false;
          }
          DbSession* ss = sessions_.get(cid);
          if (!ss) { *err = "unknown connection: " + cid; return false; }
          *out = ss;
          return true;
        };
        auto default_schema = [](DbSession& ss, DbKind k) -> std::string {
          return k == DbKind::SQLite ? std::string("main") : ss.database_name();
        };
        auto make_reply = [&](nlohmann::json tool_result) {
          nlohmann::json outj;
          outj["jsonrpc"] = "2.0";
          outj["id"] = has_id_copy ? idv_copy : nlohmann::json(nullptr);
          outj["result"] = std::move(tool_result);
          *out = outj.dump();
          return true;
        };
        auto make_error_reply = [&](int code, const std::string& msg) {
          nlohmann::json outj;
          outj["jsonrpc"] = "2.0";
          outj["id"] = has_id_copy ? idv_copy : nlohmann::json(nullptr);
          outj["error"] = {{"code", code}, {"message", msg}};
          *out = outj.dump();
          return true;
        };
        if (tool == "uvcat_list_connections") {
          nlohmann::json arr = nlohmann::json::array();
          std::vector<std::string> ids = sessions_.ids();
          for (size_t i = 0; i < ids.size(); ++i) {
            if (!api_key_conn_allowed(a, ids[i])) continue;
            ConnectionSpec sp = sessions_.spec_of(ids[i]);
            nlohmann::json o;
            o["connection_id"] = ids[i];
            o["kind"] = to_string(sessions_.kind_of(ids[i]));
            o["database"] = sp.database;
            o["host"] = sp.host;
            o["port"] = sp.port;
            o["saved_name"] = sessions_.saved_name_of(ids[i]);
            arr.push_back(std::move(o));
          }
          nlohmann::json p;
          p["ok"] = true;
          p["connections"] = std::move(arr);
          return make_reply(tool_json(p, false));
        }
        if (tool == "uvcat_list_schemas") {
          DbSession* ss = nullptr; std::string err;
          if (!resolve_sess(arg_str("connection_id"), &ss, &err))
            return make_reply(tool_err("bad_request", err));
          const DbKind k = sessions_.kind_of(arg_str("connection_id"));
          auto meta = make_metadata_provider(k, *ss);
          if (!meta) return make_reply(tool_err("unsupported", "该后端不支持元数据"));
          std::vector<SchemaInfo> schemas;
          if (!meta->list_schemas(&schemas, &err))
            return make_reply(tool_err("failed", sanitize_error(err)));
          nlohmann::json arr = nlohmann::json::array();
          for (size_t i = 0; i < schemas.size(); ++i) {
            if (k == DbKind::SQLite) {
              if (a.is_api_key && !api_key_schema_allowed(a, "main")) continue;
              arr.push_back(schemas[i].name);
            } else {
              if (!api_key_schema_allowed(a, schemas[i].name)) continue;
              arr.push_back(schemas[i].name);
            }
          }
          nlohmann::json p;
          p["ok"] = true;
          p["schemas"] = std::move(arr);
          return make_reply(tool_json(p, false));
        }
        if (tool == "uvcat_list_tables") {
          const std::string cid = arg_str("connection_id");
          DbSession* ss = nullptr; std::string err;
          if (!resolve_sess(cid, &ss, &err))
            return make_reply(tool_err("bad_request", err));
          const DbKind k = sessions_.kind_of(cid);
          std::string schema = arg_str("schema");
          if (schema.empty() && ss->backend() != "sqlite") schema = default_schema(*ss, k);
          if (schema.empty()) schema = "main";
          if (!api_key_schema_allowed(a, schema))
            return make_reply(tool_err("api_key_forbidden", "API Key 无权访问该 Schema"));
          auto meta = make_metadata_provider(k, *ss);
          if (!meta) return make_reply(tool_err("unsupported", "该后端不支持元数据"));
          std::vector<TableInfo> tables;
          if (!meta->list_tables(schema, &tables, &err))
            return make_reply(tool_err("failed", sanitize_error(err)));
          nlohmann::json arr = nlohmann::json::array();
          for (size_t i = 0; i < tables.size(); ++i) {
            nlohmann::json o;
            o["name"] = tables[i].name;
            o["type"] = tables[i].type;
            o["rows_estimate"] = tables[i].rows_estimate;
            o["comment"] = tables[i].comment;
            arr.push_back(std::move(o));
          }
          nlohmann::json p;
          p["ok"] = true;
          p["schema"] = schema;
          p["tables"] = std::move(arr);
          return make_reply(tool_json(p, false));
        }
        if (tool == "uvcat_describe_table") {
          const std::string cid = arg_str("connection_id");
          DbSession* ss = nullptr; std::string err;
          if (!resolve_sess(cid, &ss, &err))
            return make_reply(tool_err("bad_request", err));
          const DbKind k = sessions_.kind_of(cid);
          std::string schema = arg_str("schema");
          if (schema.empty() && ss->backend() != "sqlite") schema = default_schema(*ss, k);
          if (schema.empty()) schema = "main";
          if (!api_key_schema_allowed(a, schema))
            return make_reply(tool_err("api_key_forbidden", "API Key 无权访问该 Schema"));
          const std::string table = arg_str("table");
          if (table.empty()) return make_reply(tool_err("bad_request", "缺少 table"));
          auto meta = make_metadata_provider(k, *ss);
          if (!meta) return make_reply(tool_err("unsupported", "该后端不支持元数据"));
          std::vector<ColumnInfo> cols;
          if (!meta->list_columns(schema, table, &cols, &err))
            return make_reply(tool_err("failed", sanitize_error(err)));
          nlohmann::json arr = nlohmann::json::array();
          for (size_t i = 0; i < cols.size(); ++i) {
            nlohmann::json o;
            o["name"] = cols[i].name;
            o["data_type"] = cols[i].data_type;
            o["column_type"] = cols[i].column_type;
            o["nullable"] = cols[i].is_nullable;
            o["key"] = cols[i].column_key;
            o["comment"] = cols[i].comment;
            o["data_class"] = mask_data_class(cols[i]);
            arr.push_back(std::move(o));
          }
          nlohmann::json p;
          p["ok"] = true;
          p["schema"] = schema;
          p["table"] = table;
          p["columns"] = std::move(arr);
          return make_reply(tool_json(p, false));
        }
        if (tool == "uvcat_query") {
          const std::string cid = arg_str("connection_id");
          const std::string sql = arg_str("sql");
          DbSession* ss = nullptr; std::string err;
          if (!resolve_sess(cid, &ss, &err))
            return make_reply(tool_err("bad_request", err));
          if (sql.empty()) return make_reply(tool_err("bad_request", "缺少 sql"));
          const DbKind k = sessions_.kind_of(cid);
          const std::string schema = default_schema(*ss, k);
          if (!api_key_schema_allowed(a, schema))
            return make_reply(tool_err("api_key_forbidden", "API Key 无权访问该 Schema"));
          std::string pcode, pmsg;
          if (!sql_permissions_ok(a, sql, &pcode, &pmsg)) {
            audit_event(a, "mcp_query", cid, schema, sql, false, pcode, pmsg, 0,
                        "tool=uvcat_query");
            return make_reply(tool_err(pcode, pmsg));
          }
          if (a.is_api_key) {
            const std::string bads = sql_schema_violation(a, sql);
            if (!bads.empty()) {
              const std::string sm = bads == "<dynamic-sql>"
                  ? "API Key 限制了可访问 Schema，禁止执行存储过程/动态 SQL"
                  : "API Key 无权访问 Schema: " + bads;
              audit_event(a, "mcp_query", cid, schema, sql, false,
                          "api_key_forbidden", sm, 0, "tool=uvcat_query");
              return make_reply(tool_err("api_key_forbidden", sm));
            }
          }
          const GuardConfig gcfg = guard_config_of(security_.config());
          GuardVerdict gv = analyze_dangerous_sql(sql, gcfg, true);
          if (gv.blocked) {
            audit_event(a, "guard_blocked", cid, schema, sql, false,
                        "dangerous_sql", gv.reason, 0,
                        "tool=uvcat_query rule=" + gv.rule);
            return make_reply(tool_err("dangerous_sql", gv.reason));
          }
          MaskRuntime mask_rt;
          std::string mask_tname, mcode, merr;
          bool do_mask = false;
          if (!resolve_mask_runtime(a, "", false, true, &mask_rt, &mask_tname,
                                    &do_mask, &mcode, &merr)) {
            return make_reply(tool_err(mcode.empty() ? "failed" : mcode, merr));
          }
          std::vector<std::string> qparams;
          if (args.contains("params") && args["params"].is_array()) {
            for (const auto& pv : args["params"]) {
              if (pv.is_string()) qparams.push_back(pv.get<std::string>());
              else qparams.push_back(pv.dump());
            }
          }
          ResultSet rs = qparams.empty() ? ss->query(sql) : ss->query(sql, qparams);
          if (!rs.ok) {
            audit_event(a, "mcp_query", cid, schema, sql, false,
                        "query_failed", sanitize_error(rs.error), rs.elapsed_ms,
                        "tool=uvcat_query");
            return make_reply(tool_err("query_failed", sanitize_error(rs.error)));
          }
          if (do_mask) mask_rt.mask_result(&rs, sql, schema);
          audit_event(a, "mcp_query", cid, schema, sql, true, "", "",
                      rs.elapsed_ms,
                      std::string("tool=uvcat_query") + (do_mask ? " masked" : ""));
          nlohmann::json p;
          p["ok"] = true;
          p["masked"] = do_mask;
          if (do_mask) p["template"] = mask_tname;
          p["affected_rows"] = rs.affected_rows;
          p["elapsed_ms"] = rs.elapsed_ms;
          p["columns"] = nlohmann::json::array();
          for (size_t i = 0; i < rs.columns.size(); ++i) {
            nlohmann::json c;
            c["name"] = rs.columns[i].name;
            c["type"] = rs.columns[i].type;
            p["columns"].push_back(std::move(c));
          }
          p["rows"] = nlohmann::json::array();
          for (size_t r = 0; r < rs.rows.size(); ++r) {
            nlohmann::json row = nlohmann::json::array();
            for (size_t c = 0; c < rs.rows[r].size(); ++c)
              row.push_back(rs.rows[r][c]);
            p["rows"].push_back(std::move(row));
          }
          return make_reply(tool_json(p, false));
        }
        if (tool == "uvcat_request_approval") {
          if (!auth_has_perm(a, "approval:request")) {
            audit_event(a, "approval_request", arg_str("connection_id"), "",
                        arg_str("sql"), false, "forbidden",
                        "需要 approval:request 权限", 0, "tool=uvcat_request_approval");
            return make_reply(tool_err("forbidden", "需要 approval:request 权限"));
          }
          const std::string cid = arg_str("connection_id");
          const std::string sql = arg_str("sql");
          DbSession* ss = nullptr; std::string err;
          if (!resolve_sess(cid, &ss, &err))
            return make_reply(tool_err("bad_request", err));
          if (sql.empty()) return make_reply(tool_err("bad_request", "缺少 sql"));
          const DbKind k = sessions_.kind_of(cid);
          const std::string def = default_schema(*ss, k);
          if (!api_key_schema_allowed(a, def))
            return make_reply(tool_err("api_key_forbidden", "API Key 无权访问该 Schema"));
          std::string schema = arg_str("schema");
          if (schema.empty()) schema = def;
          if (!api_key_schema_allowed(a, schema))
            return make_reply(tool_err("api_key_forbidden", "API Key 无权访问该 Schema"));
          if (a.is_api_key) {
            const std::string bads = sql_schema_violation(a, sql);
            if (!bads.empty()) {
              const std::string sm = bads == "<dynamic-sql>"
                  ? "API Key 限制了可访问 Schema，禁止执行存储过程/动态 SQL"
                  : "API Key 无权访问 Schema: " + bads;
              audit_event(a, "approval_request", cid, schema, sql, false,
                          "api_key_forbidden", sm, 0,
                          "tool=uvcat_request_approval");
              return make_reply(tool_err("api_key_forbidden", sm));
            }
          }
          const GuardConfig gcfg = guard_config_of(security_.config());
          GuardVerdict gv = analyze_dangerous_sql(sql, gcfg, false);
          ApprovalRequest ar;
          ar.requester = a.username;
          ar.requester_type = a.is_api_key ? "api_key"
                                           : (a.username == "local" ? "local" : "user");
          ar.api_key_name = a.api_key_name;
          ar.connection_id = cid;
          ar.schema = schema;
          ar.sql = sql;
          ar.reason = arg_str("reason");
          ar.risk = gv.risk.empty() ? "low" : gv.risk;
          ar.guard_rule = gv.rule;
          ar.status = "pending";
          if (!approvals_.create(&ar, &err))
            return make_reply(tool_err("failed", err));
          audit_event(a, "approval_request", cid, schema, sql, true, "", "",
                      0, "approval_id=" + std::to_string(ar.id) +
                          " tool=uvcat_request_approval");
          nlohmann::json p;
          p["ok"] = true;
          p["id"] = ar.id;
          p["status"] = ar.status;
          p["risk"] = ar.risk;
          p["guard_rule"] = ar.guard_rule;
          p["requester"] = ar.requester;
          return make_reply(tool_json(p, false));
        }
        if (tool == "uvcat_get_approval") {
          if (!auth_has_perm(a, "approval:request") &&
              !auth_has_perm(a, "security:manage"))
            return make_reply(tool_err("forbidden", "需要 approval:request 或 security:manage 权限"));
          long long id = 0;
          if (args.contains("id")) {
            if (args["id"].is_number_integer()) id = args["id"].get<long long>();
            else if (args["id"].is_string()) {
              try { id = std::stoll(args["id"].get<std::string>()); } catch (...) {}
            }
          }
          ApprovalRequest ar;
          if (id <= 0 || !approvals_.get(id, &ar)) {
            return make_reply(tool_err("not_found", "审批记录不存在"));
          }
          if (!auth_has_perm(a, "security:manage")) {
            bool own = false;
            if (a.is_api_key) {
              own = !ar.api_key_name.empty() &&
                    ar.api_key_name == a.api_key_name;
            } else {
              own = ar.api_key_name.empty() && ar.requester == a.username;
            }
            if (!own)
              return make_reply(tool_err("forbidden", "无权查看该审批"));
          }
          nlohmann::json p;
          p["ok"] = true;
          p["id"] = ar.id;
          p["status"] = ar.status;
          p["sql"] = ar.sql;
          p["risk"] = ar.risk;
          p["guard_rule"] = ar.guard_rule;
          p["approver"] = ar.approver;
          p["note"] = ar.note;
          p["error"] = ar.error;
          p["result_summary"] = ar.result_summary;
          return make_reply(tool_json(p, false));
        }
        if (tool == "uvcat_list_skills") {
          const bool with_content = args.value("include_content", false);
          auto items = skills_.list();
          nlohmann::json arr = nlohmann::json::array();
          for (size_t i = 0; i < items.size(); ++i) {
            nlohmann::json o;
            o["name"] = items[i].name;
            o["title"] = items[i].title;
            o["description"] = items[i].description;
            o["version"] = items[i].version;
            o["source"] = items[i].source;
            o["installed"] = items[i].installed;
            o["enabled"] = items[i].enabled;
            if (with_content && items[i].installed && items[i].enabled)
              o["content"] = items[i].content;
            arr.push_back(std::move(o));
          }
          nlohmann::json p;
          p["ok"] = true;
          p["skills"] = std::move(arr);
          return make_reply(tool_json(p, false));
        }
        if (tool == "uvcat_read_skill") {
          const std::string name = arg_str("name");
          SkillDef s;
          if (name.empty() || !skills_.get(name, &s))
            return make_reply(tool_err("not_found", "技能不存在: " + name));
          if (!s.installed || !s.enabled)
            return make_reply(tool_err("not_enabled", "技能未安装或未启用: " + name));
          nlohmann::json p;
          p["ok"] = true;
          p["name"] = s.name;
          p["title"] = s.title;
          p["content"] = s.content;
          return make_reply(tool_json(p, false));
        }
        return make_error_reply(-32602, "Unknown tool: " + tool);
      });
    });
  }

  // 脱敏模板：保存/列表/删除/激活 + 一键扫描（按连接+库记录敏感标识）
  void register_mask_template_routes() {
    app_.get("/api/mask/templates", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      const std::string* namep = req.query("name");
      if (namep && !namep->empty()) {
        nlohmann::json spec;
        long long ts = 0;
        if (!templates_.get(*namep, &spec, &ts)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "template_not_found";
          e["error"] = "脱敏模板不存在: " + *namep;
          resp.status(404).json_str(e.dump());
          resp.end(); return;
        }
        nlohmann::json r;
        r["ok"] = true;
        r["name"] = *namep;
        r["updated_at_ms"] = ts;
        r["template"] = spec;
        resp.json_str(r.dump());
        resp.end(); return;
      }
      auto items = templates_.list();
      nlohmann::json arr = nlohmann::json::array();
      for (size_t i = 0; i < items.size(); ++i) {
        const auto& it = items[i];
        nlohmann::json o;
        o["name"] = it.name;
        o["updated_at_ms"] = it.updated_at_ms;
        if (it.spec.is_object()) {
          o["description"] = it.spec.value("description", "");
          o["connection_id"] = it.spec.value("connection_id", "");
          o["connection_name"] = it.spec.value("connection_name", "");
          o["schema"] = it.spec.value("schema", "");
          size_t rc = it.spec.contains("rules") && it.spec["rules"].is_array()
                          ? it.spec["rules"].size() : 0;
          size_t tc = it.spec.contains("tables") && it.spec["tables"].is_array()
                          ? it.spec["tables"].size() : 0;
          o["rules_count"] = rc;
          o["tables_count"] = tc;
        }
        arr.push_back(std::move(o));
      }
      nlohmann::json r;
      r["ok"] = true;
      r["count"] = items.size();
      r["storage"] = templates_.path();
      r["templates"] = std::move(arr);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/mask/templates", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      auto bad = [&resp](const std::string& msg, const char* code = "bad_request") {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = code;
        e["error"] = msg;
        resp.status(400).json_str(e.dump());
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      std::string name;
      auto nit = doc.find("name");
      if (nit != doc.end()) {
        if (!nit->is_string()) { bad("name 必须是字符串"); return; }
        name = trim_ws2(nit->get<std::string>());
      }
      if (name.empty()) { bad("缺少模板名 name"); return; }
      nlohmann::json spec = doc;
      auto sit = doc.find("spec");
      if (sit != doc.end()) {
        if (!sit->is_object()) { bad("spec 必须是 JSON 对象"); return; }
        spec = *sit;
        spec["name"] = name;
      }
      nlohmann::json norm;
      std::string err;
      if (!normalize_mask_template(spec, &norm, &err)) {
        bad(err); return;
      }
      norm["name"] = name;
      if (!templates_.upsert(name, norm, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      long long ts = 0;
      nlohmann::json saved;
      templates_.get(name, &saved, &ts);
      nlohmann::json r;
      r["ok"] = true;
      r["name"] = name;
      r["updated_at_ms"] = ts;
      r["template"] = saved;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/mask/templates/delete", [this](uvcpp_web_request& req,
                                                   uvcpp_web_response& resp,
                                                   uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string name = json_get(body, "name");
      if (name.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end(); return;
      }
      bool removed = false;
      std::string err;
      templates_.remove(name, &removed, &err);
      SecurityConfig cfg = security_.config();
      if (removed && cfg.active_template == name) {
        cfg.active_template.clear();
        security_.set_config(cfg, nullptr);
      }
      nlohmann::json r;
      r["ok"] = true;
      r["removed"] = removed;
      r["name"] = name;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/mask/templates/activate", [this](uvcpp_web_request& req,
                                                     uvcpp_web_response& resp,
                                                     uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string name = trim_ws2(json_get(body, "name"));
      if (!name.empty() && !templates_.get(name, nullptr)) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = "template_not_found";
        e["error"] = "脱敏模板不存在: " + name;
        resp.status(404).json_str(e.dump());
        resp.end(); return;
      }
      SecurityConfig cfg = security_.config();
      cfg.active_template = name;
      std::string err;
      if (!security_.set_config(cfg, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["active_template"] = name;
      r["privacy_mode"] = cfg.privacy_mode;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/mask/templates/scan", [this](uvcpp_web_request& req,
                                                 uvcpp_web_response& resp,
                                                 uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      auto bad = [&resp](int status, const std::string& code,
                         const std::string& msg) {
        nlohmann::json e;
        e["ok"] = false;
        if (!code.empty()) e["code"] = code;
        e["error"] = msg;
        resp.status(status).json_str(e.dump());
        resp.end();
      };
      if (!doc.is_object()) { bad(400, "bad_request", "请求体必须是 JSON 对象"); return; }
      auto cit = doc.find("connection_id");
      if (cit == doc.end() || !cit->is_string() || cit->get<std::string>().empty()) {
        bad(400, "bad_request", "缺少 connection_id"); return;
      }
      const std::string id = cit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad(400, "bad_request", "unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);
      std::string schema = (kind == DbKind::SQLite) ? "main" : sess->database_name();
      auto sit = doc.find("schema");
      if (sit != doc.end()) {
        if (!sit->is_string()) { bad(400, "bad_request", "schema 必须是字符串"); return; }
        const std::string sc = sit->get<std::string>();
        if (!sc.empty()) schema = sc;
      }
      std::vector<std::string> tables;
      auto tit = doc.find("tables");
      if (tit != doc.end()) {
        if (!tit->is_array()) { bad(400, "bad_request", "tables 必须是字符串数组"); return; }
        for (const auto& tv : *tit) {
          if (!tv.is_string() || tv.get<std::string>().empty()) {
            bad(400, "bad_request", "tables 必须是字符串数组"); return;
          }
          tables.push_back(tv.get<std::string>());
        }
      }
      nlohmann::json kws = nlohmann::json::array();
      auto kit = doc.find("global_keywords");
      if (kit != doc.end()) {
        if (!kit->is_array()) { bad(400, "bad_request", "global_keywords 必须是数组"); return; }
        kws = *kit;
      }
      bool save = false, activate = false;
      auto svit = doc.find("save");
      if (svit != doc.end()) {
        if (!svit->is_boolean()) { bad(400, "bad_request", "save 必须是布尔值"); return; }
        save = svit->get<bool>();
      }
      auto acit = doc.find("activate");
      if (acit != doc.end()) {
        if (!acit->is_boolean()) { bad(400, "bad_request", "activate 必须是布尔值"); return; }
        activate = acit->get<bool>();
      }
      std::string tname = trim_ws2(json_get(body, "name"));
      std::string desc = json_get(body, "description");
      if (save && tname.empty()) { bad(400, "bad_request", "save=true 时必须提供模板名 name"); return; }
      const std::string conn_name = sessions_.saved_name_of(id);
      run_async(resp, next, [this, sess, kind, schema, kws, tables, id,
                             conn_name, save, activate, tname, desc](
                                std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "unsupported";
          e["error"] = "该后端没有关系表元数据，无法扫描";
          *out = e.dump();
          return true;
        }
        std::string err;
        nlohmann::json tmpl = scan_mask_template(kind, *sess, *meta, schema,
                                                 kws, tables, id, conn_name, &err);
        if (!err.empty()) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "bad_request";
          e["error"] = err;
          *out = e.dump();
          return true;
        }
        const size_t tables_scanned = tmpl.value("tables_scanned", 0);
        const size_t tables_matched = tmpl.value("tables_matched", 0);
        const size_t columns_matched = tmpl.value("columns_matched", 0);
        tmpl.erase("tables_scanned");
        tmpl.erase("tables_matched");
        tmpl.erase("columns_matched");
        tmpl["name"] = tname;
        tmpl["description"] = desc;
        nlohmann::json norm;
        std::string nerr;
        if (!normalize_mask_template(tmpl, &norm, &nerr)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "bad_request";
          e["error"] = nerr;
          *out = e.dump();
          return true;
        }
        norm["name"] = tname;
        nlohmann::json r;
        r["ok"] = true;
        r["saved"] = false;
        r["tables_scanned"] = tables_scanned;
        r["tables_matched"] = tables_matched;
        r["columns_matched"] = columns_matched;
        if (save) {
          long long ts = 0;
          std::string serr;
          if (!templates_.upsert(tname, norm, &serr)) {
            nlohmann::json e;
            e["ok"] = false;
            e["code"] = "failed";
            e["error"] = serr;
            *out = e.dump();
            return true;
          }
          templates_.get(tname, &norm, &ts);
          norm["name"] = tname;
          SecurityConfig cfg = security_.config();
          if (activate || cfg.active_template.empty()) {
            cfg.active_template = tname;
            security_.set_config(cfg, nullptr);
          }
          r["saved"] = true;
          r["name"] = tname;
          r["updated_at_ms"] = ts;
          r["active_template"] = security_.config().active_template;
        }
        r["template"] = norm;
        *out = r.dump();
        return true;
      });
    });

    app_.get("/api/privacy", [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next) {
      const SecurityConfig cfg = security_.config();
      const AuthInfo a = auth_for(req);
      nlohmann::json r;
      r["ok"] = true;
      r["enabled"] = cfg.privacy_mode;
      r["template"] = cfg.active_template;
      r["auth_enabled"] = cfg.auth_enabled;
      if (a.authenticated) {
        r["user"] = {{"username", a.username}, {"role", a.role},
                     {"permissions", a.permissions}};
      }
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/privacy", [this](uvcpp_web_request& req,
                                     uvcpp_web_response& resp,
                                     uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (const std::exception& e) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
                                  json_escape(e.what()) + "\"}");
        resp.end(); return;
      }
      auto bad = [&resp](const std::string& msg, const char* code = "bad_request") {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = code;
        e["error"] = msg;
        resp.status(400).json_str(e.dump());
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      SecurityConfig cfg = security_.config();
      auto eit = doc.find("enabled");
      if (eit != doc.end()) {
        if (!eit->is_boolean()) { bad("enabled 必须是布尔值"); return; }
        cfg.privacy_mode = eit->get<bool>();
      }
      auto tit = doc.find("template");
      if (tit != doc.end()) {
        if (!tit->is_string()) { bad("template 必须是字符串"); return; }
        const std::string tn = trim_ws2(tit->get<std::string>());
        if (!tn.empty() && !templates_.get(tn, nullptr)) {
          bad("脱敏模板不存在: " + tn, "template_not_found"); return;
        }
        cfg.active_template = tn;
      }
      if (cfg.privacy_mode && cfg.active_template.empty()) {
        bad("启用隐私模式前请先配置模板（template）"); return;
      }
      std::string err;
      if (!security_.set_config(cfg, &err)) {
        resp.status(500).json_str("{\"ok\":false,\"error\":\"" +
                                  json_escape(err) + "\"}");
        resp.end(); return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["enabled"] = cfg.privacy_mode;
      r["template"] = cfg.active_template;
      r["profile"] = {{"auth_enabled", cfg.auth_enabled}};
      resp.json_str(r.dump());
      resp.end();
    });
  }

  void register_monitor_routes() {
    app_.get("/api/admin/locks", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      const std::string id = qparam(req, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);
      size_t limit = 200;
      const std::string* ls = req.query("limit");
      if (ls && !ls->empty()) {
        std::string v = *ls;
        bool digits = !v.empty() && v.size() <= 4;
        for (char c : v) if (c < '0' || c > '9') digits = false;
        if (!digits) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"limit 必须是正整数\"}");
          resp.end();
          return;
        }
        limit = static_cast<size_t>(std::stoull(v));
        if (limit < 1 || limit > 2000) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"limit 必须在 1..2000 之间\"}");
          resp.end();
          return;
        }
      }
      run_async(resp, next, [sess, kind, limit](std::string* out) {
        LockList r = list_locks(kind, *sess, limit);
        nlohmann::json j;
        if (!r.ok) {
          j["ok"] = false;
          j["backend"] = r.backend;
          if (!r.code.empty()) j["code"] = r.code;
          j["error"] = sanitize_error(r.error);
          *out = j.dump();
          return true;
        }
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& l : r.locks) {
          nlohmann::json o;
          o["pid"] = l.pid;
          o["user"] = l.user;
          o["database"] = l.database;
          o["relation"] = l.relation;
          o["lock_type"] = l.lock_type;
          o["mode"] = l.mode;
          o["status"] = l.status;
          o["granted"] = l.granted;
          o["blocking_pid"] = l.blocking_pid;
          o["query"] = l.query;
          o["duration_ms"] = l.duration_ms;
          arr.push_back(std::move(o));
        }
        j["ok"] = true;
        j["backend"] = r.backend;
        j["limit"] = limit;
        j["count"] = r.locks.size();
        j["truncated"] = r.truncated;
        j["locks"] = std::move(arr);
        *out = j.dump();
        return true;
      });
    });

    app_.get("/api/admin/monitor", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      const std::string id = qparam(req, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      size_t history_n = 0;
      const std::string* hs = req.query("history");
      if (hs && !hs->empty()) {
        std::string v = *hs;
        bool digits = !v.empty() && v.size() <= 4;
        for (char c : v) if (c < '0' || c > '9') digits = false;
        if (!digits) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"history 必须是非负整数\"}");
          resp.end();
          return;
        }
        history_n = static_cast<size_t>(std::stoull(v));
        if (history_n > 200) history_n = 200;
      }
      const DbKind kind = sessions_.kind_of(id);
      auto* hist = &monitor_history_;
      run_async(resp, next, [sess, kind, id, history_n, hist](std::string* out) {
        MonitorSnapshot snap = collect_monitor(kind, *sess);
        nlohmann::json j;
        if (!snap.ok) {
          j["ok"] = false;
          j["backend"] = snap.backend;
          if (!snap.code.empty()) j["code"] = snap.code;
          j["error"] = sanitize_error(snap.error);
          j["ts_ms"] = snap.ts_ms;
          *out = j.dump();
          return true;
        }
        hist->add(id, snap);
        j["ok"] = true;
        j["backend"] = snap.backend;
        j["ts_ms"] = snap.ts_ms;
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& m : snap.metrics) {
          nlohmann::json o;
          o["name"] = m.name;
          o["value"] = m.value;
          arr.push_back(std::move(o));
        }
        j["metrics"] = std::move(arr);
        if (history_n > 0) {
          auto samples = hist->list(id, history_n);
          nlohmann::json harr = nlohmann::json::array();
          for (const auto& s : samples) {
            nlohmann::json so;
            so["ts_ms"] = s.ts_ms;
            nlohmann::json marr = nlohmann::json::array();
            for (const auto& m : s.metrics) {
              nlohmann::json mo;
              mo["name"] = m.name;
              mo["value"] = m.value;
              marr.push_back(std::move(mo));
            }
            so["metrics"] = std::move(marr);
            harr.push_back(std::move(so));
          }
          j["history"] = std::move(harr);
        }
        *out = j.dump();
        return true;
      });
    });

    app_.get("/api/admin/monitor/history", [this](uvcpp_web_request& req,
                                                  uvcpp_web_response& resp,
                                                  uvcpp_web_next) {
      const std::string id = qparam(req, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      if (!sessions_.has(id)) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      size_t limit = 60;
      const std::string* ls = req.query("limit");
      if (ls && !ls->empty()) {
        std::string v = *ls;
        bool digits = !v.empty() && v.size() <= 4;
        for (char c : v) if (c < '0' || c > '9') digits = false;
        if (!digits) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"limit 必须是正整数\"}");
          resp.end();
          return;
        }
        limit = static_cast<size_t>(std::stoull(v));
        if (limit < 1 || limit > 200) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"limit 必须在 1..200 之间\"}");
          resp.end();
          return;
        }
      }
      const DbKind kind = sessions_.kind_of(id);
      auto samples = monitor_history_.list(id, limit);
      nlohmann::json harr = nlohmann::json::array();
      for (const auto& s : samples) {
        nlohmann::json so;
        so["ts_ms"] = s.ts_ms;
        nlohmann::json marr = nlohmann::json::array();
        for (const auto& m : s.metrics) {
          nlohmann::json mo;
          mo["name"] = m.name;
          mo["value"] = m.value;
          marr.push_back(std::move(mo));
        }
        so["metrics"] = std::move(marr);
        harr.push_back(std::move(so));
      }
      nlohmann::json j;
      j["ok"] = true;
      j["backend"] = to_string(kind);
      j["count"] = samples.size();
      j["samples"] = std::move(harr);
      resp.json_str(j.dump());
      resp.end();
    });
  }

  /// 批量行编辑：POST /api/edit/batch
  void register_batch_edit_routes() {
    app_.post("/api/edit/batch", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto idit = doc.find("connection_id");
      if (idit == doc.end() || !idit->is_string() ||
          idit->get<std::string>().empty()) { bad("缺少 connection_id"); return; }
      const std::string id = idit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad("unknown connection"); return; }
      auto ait = doc.find("actions");
      if (ait == doc.end() || !ait->is_array() || ait->empty()) {
        bad("actions 必须是非空数组"); return;
      }
      if (ait->size() > 1000) { bad("actions 最多 1000 条"); return; }
      for (const auto& a : *ait) {
        if (!a.is_object()) { bad("action 必须是 JSON 对象"); return; }
        auto oit = a.find("op");
        if (oit == a.end() || !oit->is_string()) { bad("action 缺少 op"); return; }
        const std::string op = oit->get<std::string>();
        if (op != "update_cell" && op != "insert_row" && op != "delete_row") {
          bad("未知批量操作: " + op); return;
        }
      }
      bool preview = false;
      auto pit = doc.find("preview");
      if (pit != doc.end()) {
        if (!pit->is_boolean()) { bad("preview 必须是布尔值"); return; }
        preview = pit->get<bool>();
      }
      bool use_tx = true;
      auto tit = doc.find("use_transaction");
      if (tit != doc.end()) {
        if (!tit->is_boolean()) { bad("use_transaction 必须是布尔值"); return; }
        use_tx = tit->get<bool>();
      }
      const nlohmann::json actions = *ait;
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, actions, preview, use_tx](
                                std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        nlohmann::json j;
        if (!meta) {
          j["ok"] = false;
          j["code"] = "unsupported";
          j["error"] = "该后端不支持批量行编辑";
          *out = j.dump();
          return true;
        }
        nlohmann::json r = run_batch_edit(*sess, *meta, actions, preview, use_tx);
        *out = r.dump();
        return true;
      });
    });
  }

  /// 存储过程 / 函数调用 + Debugger 能力探测
  void register_routine_routes() {
    app_.post("/api/routine/execute", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };
      const std::string id = str_of("connection_id");
      const std::string schema = str_of("schema");
      const std::string name = str_of("name");
      const std::string type = str_of("type");
      if (id.empty()) { bad("缺少 connection_id"); return; }
      if (schema.empty()) { bad("缺少 schema"); return; }
      if (name.empty()) { bad("缺少 name"); return; }
      std::vector<std::string> params;
      auto pit = doc.find("params");
      if (pit != doc.end()) {
        if (!pit->is_array()) { bad("params 必须是字符串数组"); return; }
        for (const auto& v : *pit) {
          if (v.is_string()) params.push_back(v.get<std::string>());
          else if (v.is_number()) params.push_back(v.dump());
          else if (v.is_boolean()) params.push_back(v.get<bool>() ? "true" : "false");
          else { bad("params 元素必须是字符串/数字/布尔"); return; }
        }
      }
      auto* sess = sessions_.get(id);
      if (!sess) { bad("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async_status(resp, next, [sess, kind, schema, name, type, params](
                                        std::string* out) -> int {
        auto meta = make_metadata_provider(kind, *sess);
        nlohmann::json j;
        if (!meta) {
          j["ok"] = false;
          j["code"] = "unsupported";
          j["error"] = "该后端不支持存储过程/函数调用";
          *out = j.dump();
          return 200;
        }
        RoutineCallResult r =
            call_routine(kind, *sess, *meta, schema, name, type, params);
        j["ok"] = r.ok;
        j["schema"] = r.schema.empty() ? schema : r.schema;
        j["name"] = r.name.empty() ? name : r.name;
        if (!r.type.empty()) j["type"] = r.type;
        j["sql"] = r.sql;
        j["elapsed_ms"] = r.elapsed_ms;
        if (r.ok) {
          j["columns"] = r.columns;
          j["rows"] = r.rows;
          j["count"] = r.rows.size();
          j["affected_rows"] = r.affected_rows;
        } else {
          if (!r.code.empty()) j["code"] = r.code;
          j["error"] = sanitize_error(r.error);
        }
        *out = j.dump();
        if (r.code == "bad_request") return 400;
        if (r.code == "not_found") return 404;
        return 200;
      });
    });

    app_.get("/api/debug/capabilities", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next next) {
      const std::string id = qparam(req, "connection_id");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind](std::string* out) {
        DebugCapability c = debug_capabilities(kind, *sess);
        nlohmann::json j;
        j["ok"] = true;
        j["backend"] = c.backend;
        j["supported"] = c.supported;
        j["available"] = c.available;
        j["reason"] = c.reason;
        j["detail"] = c.detail;
        *out = j.dump();
        return true;
      });
    });
  }

  /// 表维护：POST /api/maintenance {connection_id,schema,table,action}
  void register_maintenance_routes() {
    app_.post("/api/maintenance", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"bad_request\",\"error\":\"" +
            json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };
      const std::string id = str_of("connection_id");
      const std::string schema = str_of("schema");
      const std::string table = str_of("table");
      const std::string action = str_of("action");
      if (id.empty()) { bad("缺少 connection_id"); return; }
      if (schema.empty()) { bad("缺少 schema"); return; }
      if (table.empty()) { bad("缺少 table"); return; }
      if (action.empty()) { bad("缺少 action"); return; }
      auto* sess = sessions_.get(id);
      if (!sess) { bad("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async_status(resp, next, [sess, kind, schema, table, action](
                                        std::string* out) -> int {
        auto meta = make_metadata_provider(kind, *sess);
        nlohmann::json j;
        if (!meta) {
          j["ok"] = false;
          j["code"] = "unsupported";
          j["error"] = "该后端不支持表维护";
          *out = j.dump();
          return 200;
        }
        MaintenanceResult r =
            run_maintenance(kind, *sess, *meta, schema, table, action);
        j["ok"] = r.ok;
        j["action"] = r.action;
        j["schema"] = r.schema;
        j["table"] = r.table;
        j["sql"] = r.sql;
        if (r.ok) {
          j["columns"] = r.columns;
          j["rows"] = r.rows;
        } else {
          if (!r.code.empty()) j["code"] = r.code;
          j["error"] = sanitize_error(r.error);
        }
        *out = j.dump();
        if (r.code == "bad_request") return 400;
        if (r.code == "not_found") return 404;
        return 200;
      });
    });
  }

  /// BI 图表 / 仪表板 CRUD 与图表查询
  void register_bi_routes() {
    auto register_kind = [this](const std::string& kind, const char* list_path,
                                const char* del_path) {
      app_.get(list_path, [this, kind](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next) {
        const std::string name = qparam(req, "name");
        if (!name.empty()) {
          nlohmann::json spec;
          long long ts = 0;
          if (!bi_.get(kind, name, &spec, &ts)) {
            nlohmann::json e;
            e["ok"] = false;
            e["code"] = "bi_not_found";
            e["error"] = kind + " 不存在: " + name;
            resp.status(404).json_str(e.dump());
            resp.end();
            return;
          }
          nlohmann::json item;
          item["kind"] = kind;
          item["name"] = name;
          item["spec"] = spec;
          item["updated_at_ms"] = ts;
          nlohmann::json out;
          out["ok"] = true;
          out["item"] = item;
          resp.json_str(out.dump());
          resp.end();
          return;
        }
        auto items = bi_.list(kind);
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& b : items) {
          nlohmann::json o;
          o["kind"] = b.kind;
          o["name"] = b.name;
          o["spec"] = b.spec;
          o["updated_at_ms"] = b.updated_at_ms;
          arr.push_back(std::move(o));
        }
        nlohmann::json out;
        out["ok"] = true;
        out["kind"] = kind;
        out["count"] = items.size();
        out["items"] = std::move(arr);
        resp.json_str(out.dump());
        resp.end();
      });

      app_.post(list_path, [this, kind](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next) {
        nlohmann::json doc;
        try {
          doc = nlohmann::json::parse(std::string(req.body_data(),
                                                  req.body_size()));
        } catch (const std::exception& e) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
              json_escape(e.what()) + "\"}");
          resp.end();
          return;
        }
        auto bad = [&resp](const std::string& msg) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
          resp.end();
        };
        if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
        auto nit = doc.find("name");
        auto sit = doc.find("spec");
        if (nit == doc.end() || !nit->is_string()) { bad("缺少 name"); return; }
        if (sit == doc.end() || !sit->is_object()) { bad("缺少 spec 或 spec 不是对象"); return; }
        std::string err;
        if (!bi_.upsert(kind, nit->get<std::string>(), *sit, &err)) {
          bad(err);
          return;
        }
        nlohmann::json out;
        out["ok"] = true;
        out["kind"] = kind;
        out["name"] = nit->get<std::string>();
        resp.json_str(out.dump());
        resp.end();
      });

      app_.post(del_path, [this, kind](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next) {
        nlohmann::json doc;
        try {
          doc = nlohmann::json::parse(std::string(req.body_data(),
                                                  req.body_size()));
        } catch (...) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
          resp.end();
          return;
        }
        auto nit = doc.is_object() ? doc.find("name") : doc.end();
        if (!doc.is_object() || nit == doc.end() || !nit->is_string()) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"缺少 name\"}");
          resp.end();
          return;
        }
        bool removed = false;
        std::string err;
        if (!bi_.remove(kind, nit->get<std::string>(), &removed, &err)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
          resp.end();
          return;
        }
        nlohmann::json out;
        out["ok"] = true;
        out["kind"] = kind;
        out["name"] = nit->get<std::string>();
        out["removed"] = removed;
        resp.json_str(out.dump());
        resp.end();
      });
    };
    register_kind("charts", "/api/bi/charts", "/api/bi/charts/delete");
    register_kind("dashboards", "/api/bi/dashboards", "/api/bi/dashboards/delete");

    app_.post("/api/bi/query", [this](uvcpp_web_request& req,
                                      uvcpp_web_response& resp,
                                      uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto idit = doc.find("connection_id");
      if (idit == doc.end() || !idit->is_string() ||
          idit->get<std::string>().empty()) { bad("缺少 connection_id"); return; }
      const std::string id = idit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);
      nlohmann::json chart;
      auto cit = doc.find("chart");
      if (cit != doc.end()) {
        if (!cit->is_object()) { bad("chart 必须是 JSON 对象"); return; }
        chart = *cit;
      } else {
        auto cnit = doc.find("chart_name");
        if (cnit == doc.end() || !cnit->is_string() ||
            cnit->get<std::string>().empty()) {
          bad("缺少 chart 或 chart_name");
          return;
        }
        if (!bi_.get("charts", cnit->get<std::string>(), &chart)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "bi_not_found";
          e["error"] = "图表不存在: " + cnit->get<std::string>();
          resp.status(404).json_str(e.dump());
          resp.end();
          return;
        }
      }
      long long req_limit = -1;
      auto lit = doc.find("limit");
      if (lit != doc.end()) {
        if (lit->is_number_integer()) req_limit = lit->get<long long>();
        else if (lit->is_number_unsigned())
          req_limit = static_cast<long long>(lit->get<unsigned long long>());
        else { bad("limit 必须是整数"); return; }
        if (req_limit < 1 || req_limit > 5000) { bad("limit 必须在 1..5000 之间"); return; }
      }
      std::string raw_sql;
      QueryBuildOptions opt;
      auto sit = chart.find("sql");
      if (sit != chart.end()) {
        if (!sit->is_string() || sit->get<std::string>().empty()) {
          bad("chart.sql 必须是非空字符串"); return;
        }
        raw_sql = sit->get<std::string>();
      } else {
        std::string schema;
        auto sch = chart.find("schema");
        if (sch != chart.end()) {
          if (!sch->is_string()) { bad("chart.schema 必须是字符串"); return; }
          schema = sch->get<std::string>();
        }
        if (schema.empty())
          schema = (kind == DbKind::SQLite) ? "main" : sess->database_name();
        std::string table;
        auto tab = chart.find("table");
        if (tab != chart.end()) {
          if (!tab->is_string()) { bad("chart.table 必须是字符串"); return; }
          table = tab->get<std::string>();
        }
        if (table.empty()) { bad("chart 需要 table 或 sql"); return; }
        opt.schema = schema;
        QueryBuildTable bt;
        bt.schema = schema;
        bt.table = table;
        opt.tables = {bt};
        auto gb = chart.find("group_by");
        if (gb != chart.end()) {
          if (!gb->is_array()) { bad("chart.group_by 必须是字符串数组"); return; }
          for (const auto& g : *gb) {
            if (!g.is_string()) { bad("chart.group_by 必须是字符串数组"); return; }
            QueryBuildColumn c;
            c.column = g.get<std::string>();
            opt.columns.push_back(c);
            opt.group_by.push_back(g.get<std::string>());
          }
        }
        auto mt = chart.find("metrics");
        if (mt != chart.end()) {
          if (!mt->is_array()) { bad("chart.metrics 必须是对象数组"); return; }
          for (const auto& m : *mt) {
            if (!m.is_object()) { bad("chart.metrics 的项必须是对象"); return; }
            auto fn = m.find("function");
            if (fn == m.end() || !fn->is_string()) {
              bad("metric 缺少 function"); return;
            }
            std::string f = fn->get<std::string>();
            for (char& c : f) c = (char)std::toupper((unsigned char)c);
            if (f != "COUNT" && f != "SUM" && f != "AVG" && f != "MIN" &&
                f != "MAX") {
              bad("不支持的聚合函数: " + f); return;
            }
            QueryBuildColumn col;
            col.function = f;
            auto mc = m.find("column");
            if (mc != m.end()) {
              if (!mc->is_string()) { bad("metric.column 必须是字符串"); return; }
              col.column = mc->get<std::string>();
            }
            if (col.column.empty() && f == "COUNT") col.column = "*";
            if (col.column.empty()) { bad("metric 需要 column"); return; }
            auto ma = m.find("alias");
            if (ma != m.end()) {
              if (!ma->is_string()) { bad("metric.alias 必须是字符串"); return; }
              col.alias = ma->get<std::string>();
            }
            auto md = m.find("distinct");
            if (md != m.end()) {
              if (!md->is_boolean()) { bad("metric.distinct 必须是布尔值"); return; }
              col.distinct = md->get<bool>();
            }
            opt.columns.push_back(std::move(col));
          }
        }
        if (opt.columns.empty()) { bad("chart 需要 group_by 或 metrics"); return; }
        auto wt = chart.find("where");
        if (wt != chart.end()) {
          if (!wt->is_array()) { bad("chart.where 必须是数组"); return; }
          for (const auto& w : *wt) {
            if (!w.is_object()) { bad("chart.where 的项必须是对象"); return; }
            auto wc = w.find("column");
            auto wo = w.find("op");
            if (wc == w.end() || !wc->is_string() || wo == w.end() ||
                !wo->is_string()) {
              bad("where 条件需要 column 与 op"); return;
            }
            QueryBuildCondition cond;
            cond.column = wc->get<std::string>();
            cond.op = wo->get<std::string>();
            for (char& c : cond.op) c = (char)std::toupper((unsigned char)c);
            static const char* ops[] = {"=", "!=", "<>", "<", "<=", ">", ">=",
                                        "LIKE", "NOT LIKE", "IN", "NOT IN",
                                        "IS NULL", "IS NOT NULL", "BETWEEN"};
            bool okop = false;
            for (const char* o : ops) if (cond.op == o) okop = true;
            if (!okop) { bad("不支持的 where op: " + cond.op); return; }
            auto val_to_qb = [&bad](const nlohmann::json& v,
                                    QueryBuildValue* out) -> bool {
              if (v.is_string()) {
                out->type = QueryBuildValue::String;
                out->text = v.get<std::string>();
              } else if (v.is_number()) {
                out->type = QueryBuildValue::Number;
                out->text = v.dump();
              } else if (v.is_boolean()) {
                out->type = QueryBuildValue::Bool;
                out->text = v.get<bool>() ? "true" : "false";
              } else if (v.is_null()) {
                out->type = QueryBuildValue::Null;
                out->text = "NULL";
              } else {
                bad("where value 必须是字符串/数字/布尔/null");
                return false;
              }
              return true;
            };
            auto v = w.find("value");
            if (v != w.end()) {
              if (!val_to_qb(*v, &cond.value)) return;
            }
            auto ct = w.find("compare_to");
            if (ct != w.end() && ct->is_string())
              cond.compare_to = ct->get<std::string>();
            auto vs = w.find("values");
            if (vs != w.end()) {
              if (!vs->is_array()) { bad("where.values 必须是数组"); return; }
              for (const auto& x : *vs) {
                QueryBuildValue qv;
                if (!val_to_qb(x, &qv)) return;
                cond.values.push_back(qv);
              }
            }
            opt.where.push_back(std::move(cond));
          }
        }
        auto ot = chart.find("order_by");
        if (ot != chart.end()) {
          if (!ot->is_array()) { bad("chart.order_by 必须是数组"); return; }
          for (const auto& o : *ot) {
            QueryBuildOrder qo;
            if (o.is_string()) {
              qo.column = o.get<std::string>();
            } else if (o.is_object()) {
              auto oc = o.find("column");
              if (oc == o.end() || !oc->is_string()) {
                bad("order_by 需要 column"); return;
              }
              qo.column = oc->get<std::string>();
              auto od = o.find("dir");
              if (od != o.end()) {
                if (!od->is_string()) { bad("order_by.dir 必须是字符串"); return; }
                qo.dir = od->get<std::string>();
                for (char& c : qo.dir) c = (char)std::toupper((unsigned char)c);
                if (qo.dir != "ASC" && qo.dir != "DESC") {
                  bad("order_by.dir 只支持 ASC/DESC"); return;
                }
              }
            } else {
              bad("order_by 的项必须是字符串或对象"); return;
            }
            opt.order_by.push_back(std::move(qo));
          }
        }
        auto dit = chart.find("distinct");
        if (dit != chart.end()) {
          if (!dit->is_boolean()) { bad("chart.distinct 必须是布尔值"); return; }
          opt.distinct = dit->get<bool>();
        }
        long long lim = req_limit;
        if (lim < 0) {
          lim = 500;
          auto cl = chart.find("limit");
          if (cl != chart.end()) {
            if (cl->is_number_integer()) lim = cl->get<long long>();
            else if (cl->is_number_unsigned())
              lim = static_cast<long long>(cl->get<unsigned long long>());
            else { bad("chart.limit 必须是整数"); return; }
          }
        }
        if (lim < 1 || lim > 5000) { bad("limit 必须在 1..5000 之间"); return; }
        opt.limit = static_cast<uint64_t>(lim);
      }
      if (!raw_sql.empty()) {
        std::string pcode, pmsg;
        if (!sql_permissions_ok(auth_for(req), raw_sql, &pcode, &pmsg)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = pcode;
          e["error"] = pmsg;
          resp.status(403).json_str(e.dump());
          resp.end();
          return;
        }
      }
      run_async_status(resp, next, [sess, kind, raw_sql, opt, req_limit](
                                        std::string* out) -> int {
        auto meta = make_metadata_provider(kind, *sess);
        nlohmann::json j;
        if (!meta) {
          j["ok"] = false;
          j["code"] = "unsupported";
          j["error"] = "该后端不支持 BI 图表查询";
          *out = j.dump();
          return 200;
        }
        std::string sql = raw_sql, err;
        if (sql.empty()) {
          if (!build_query_sql(kind, *meta, opt, &sql, &err)) {
            j["ok"] = false;
            j["code"] = "invalid_chart";
            j["error"] = sanitize_error(err);
            *out = j.dump();
            return 400;
          }
        }
        ResultSet rs = sess->query(sql);
        if (!rs.ok) {
          j["ok"] = false;
          j["code"] = "query_failed";
          j["error"] = sanitize_error(rs.error);
          j["sql"] = sql;
          j["elapsed_ms"] = rs.elapsed_ms;
          *out = j.dump();
          return 200;
        }
        nlohmann::json cols = nlohmann::json::array();
        for (const auto& c : rs.columns) {
          nlohmann::json o;
          o["name"] = c.name;
          o["type"] = c.type;
          if (!c.type_name.empty()) o["type_name"] = c.type_name;
          cols.push_back(std::move(o));
        }
        nlohmann::json rows = nlohmann::json::array();
        for (const auto& row : rs.rows) {
          nlohmann::json rr = nlohmann::json::array();
          for (const auto& cell : row) rr.push_back(cell);
          rows.push_back(std::move(rr));
        }
        j["ok"] = true;
        j["sql"] = sql;
        j["columns"] = std::move(cols);
        j["rows"] = std::move(rows);
        j["count"] = rs.rows.size();
        j["elapsed_ms"] = rs.elapsed_ms;
        if (req_limit > 0) j["limit"] = req_limit;
        *out = j.dump();
        return 200;
      });
    });
  }

  /// 数据模型（Model）存储 + 逆向/正向工程
  void register_model_routes() {
    app_.get("/api/models", [this](uvcpp_web_request& req,
                                   uvcpp_web_response& resp,
                                   uvcpp_web_next) {
      const std::string name = qparam(req, "name");
      if (!name.empty()) {
        nlohmann::json model;
        long long ts = 0;
        if (!models_.get(name, &model, &ts)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "model_not_found";
          e["error"] = "模型不存在: " + name;
          resp.status(404).json_str(e.dump());
          resp.end();
          return;
        }
        nlohmann::json item;
        item["name"] = name;
        item["model"] = model;
        item["updated_at_ms"] = ts;
        nlohmann::json out;
        out["ok"] = true;
        out["item"] = item;
        resp.json_str(out.dump());
        resp.end();
        return;
      }
      auto items = models_.list();
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& m : items) {
        nlohmann::json o;
        o["name"] = m.name;
        o["model"] = m.model;
        o["updated_at_ms"] = m.updated_at_ms;
        arr.push_back(std::move(o));
      }
      nlohmann::json out;
      out["ok"] = true;
      out["count"] = items.size();
      out["items"] = std::move(arr);
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/models", [this](uvcpp_web_request& req,
                                    uvcpp_web_response& resp,
                                    uvcpp_web_next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto nit = doc.find("name");
      auto mit = doc.find("model");
      if (nit == doc.end() || !nit->is_string()) { bad("缺少 name"); return; }
      if (mit == doc.end() || !mit->is_object()) { bad("缺少 model 或 model 不是对象"); return; }
      std::string err;
      if (!models_.upsert(nit->get<std::string>(), *mit, &err)) {
        bad(err);
        return;
      }
      nlohmann::json out;
      out["ok"] = true;
      out["name"] = nit->get<std::string>();
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/models/delete", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (...) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end();
        return;
      }
      auto nit = doc.is_object() ? doc.find("name") : doc.end();
      if (!doc.is_object() || nit == doc.end() || !nit->is_string()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 name\"}");
        resp.end();
        return;
      }
      bool removed = false;
      std::string err;
      if (!models_.remove(nit->get<std::string>(), &removed, &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        resp.end();
        return;
      }
      nlohmann::json out;
      out["ok"] = true;
      out["name"] = nit->get<std::string>();
      out["removed"] = removed;
      resp.json_str(out.dump());
      resp.end();
    });

    app_.post("/api/models/reverse", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto idit = doc.find("connection_id");
      auto sit = doc.find("schema");
      if (idit == doc.end() || !idit->is_string() ||
          idit->get<std::string>().empty()) { bad("缺少 connection_id"); return; }
      if (sit == doc.end() || !sit->is_string() ||
          sit->get<std::string>().empty()) { bad("缺少 schema"); return; }
      std::string save_name;
      auto nit = doc.find("name");
      if (nit != doc.end()) {
        if (!nit->is_string()) { bad("name 必须是字符串"); return; }
        save_name = nit->get<std::string>();
      }
      const std::string id = idit->get<std::string>();
      const std::string schema = sit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);
      auto* store = &models_;
      run_async(resp, next, [sess, kind, schema, save_name, store](
                                std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        nlohmann::json j;
        if (!meta) {
          j["ok"] = false;
          j["code"] = "unsupported";
          j["error"] = "该后端不支持模型逆向工程";
          *out = j.dump();
          return true;
        }
        nlohmann::json model;
        std::string err;
        if (!model_from_database(*meta, schema, &model, &err)) {
          j["ok"] = false;
          j["code"] = "failed";
          j["error"] = sanitize_error(err);
          *out = j.dump();
          return true;
        }
        j["ok"] = true;
        j["schema"] = schema;
        j["model"] = model;
        if (!save_name.empty()) {
          std::string serr;
          if (!store->upsert(save_name, model, &serr)) {
            j["saved"] = false;
            j["save_error"] = sanitize_error(serr);
          } else {
            j["saved"] = true;
            j["name"] = save_name;
          }
        }
        *out = j.dump();
        return true;
      });
    });

    app_.post("/api/models/forward", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON: " +
            json_escape(e.what()) + "\"}");
        resp.end();
        return;
      }
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      if (!doc.is_object()) { bad("请求体必须是 JSON 对象"); return; }
      auto idit = doc.find("connection_id");
      if (idit == doc.end() || !idit->is_string() ||
          idit->get<std::string>().empty()) { bad("缺少 connection_id"); return; }
      const std::string id = idit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);
      nlohmann::json model;
      auto mit = doc.find("model");
      if (mit != doc.end()) {
        if (!mit->is_object()) { bad("model 必须是 JSON 对象"); return; }
        model = *mit;
      } else {
        auto nit = doc.find("name");
        if (nit == doc.end() || !nit->is_string() ||
            nit->get<std::string>().empty()) {
          bad("缺少 model 或 name");
          return;
        }
        if (!models_.get(nit->get<std::string>(), &model)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "model_not_found";
          e["error"] = "模型不存在: " + nit->get<std::string>();
          resp.status(404).json_str(e.dump());
          resp.end();
          return;
        }
      }
      std::string schema;
      auto sit = doc.find("schema");
      if (sit != doc.end()) {
        if (!sit->is_string()) { bad("schema 必须是字符串"); return; }
        schema = sit->get<std::string>();
      }
      bool preview = false;
      auto pit = doc.find("preview");
      if (pit != doc.end()) {
        if (!pit->is_boolean()) { bad("preview 必须是布尔值"); return; }
        preview = pit->get<bool>();
      }
      run_async_status(resp, next, [sess, kind, model, schema, preview](
                                        std::string* out) -> int {
        auto meta = make_metadata_provider(kind, *sess);
        nlohmann::json j;
        if (!meta) {
          j["ok"] = false;
          j["code"] = "unsupported";
          j["error"] = "该后端不支持模型正向工程";
          *out = j.dump();
          return 200;
        }
        ModelForwardResult r =
            model_to_ddl(*sess, *meta, model, schema, !preview);
        j["ok"] = r.ok;
        j["preview"] = preview;
        j["sql"] = r.sql;
        if (!r.ok) {
          if (!r.code.empty()) j["code"] = r.code;
          j["error"] = sanitize_error(r.error);
        }
        *out = j.dump();
        return 200;
      });
    });
  }

  void register_snippet_routes() {
    auto to_lower = [](std::string s) {
      for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
      }
      return s;
    };
    auto snippet_json = [](const Snippet& s) -> nlohmann::json {
      nlohmann::json o;
      o["id"] = s.id;
      o["name"] = s.name;
      o["kind"] = s.kind;
      o["label"] = s.label;
      o["remarks"] = s.remarks;
      o["code"] = s.code;
      o["placeholders"] = s.placeholders;
      o["builtin"] = s.builtin;
      return o;
    };
    auto is_builtin_id = [](const std::string& id) {
      for (const auto& b : builtin_snippets()) {
        if (b.id == id) return true;
      }
      return false;
    };
    auto err_json = [](int status, uvcpp_web_response& resp,
                       const std::string& code, const std::string& msg) {
      nlohmann::json r;
      r["ok"] = false;
      if (!code.empty()) r["code"] = code;
      r["error"] = msg;
      resp.status(status).json_str(r.dump());
      resp.end();
    };

    app_.get("/api/snippets", [this, snippet_json, to_lower](
                                  uvcpp_web_request& req,
                                  uvcpp_web_response& resp,
                                  uvcpp_web_next) {
      const std::string id = qparam(req, "id");
      if (!id.empty()) {
        Snippet sn;
        bool found = snippets_.find(id, &sn);
        if (!found) {
          for (const auto& b : builtin_snippets()) {
            if (b.id == id) { sn = b; found = true; break; }
          }
        }
        if (!found) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "not_found";
          r["error"] = "片段不存在: " + id;
          resp.status(404).json_str(r.dump());
          resp.end();
          return;
        }
        nlohmann::json r;
        r["ok"] = true;
        r["snippet"] = snippet_json(sn);
        resp.json_str(r.dump());
        resp.end();
        return;
      }
      const std::string q = qparam(req, "q");
      const std::string kind = normalize_snippet_kind(qparam(req, "kind"));
      const std::string label = qparam(req, "label");
      const std::string bparam = qparam(req, "builtin");
      int bfilter = -1;
      if (!bparam.empty()) {
        const std::string low = [&bparam]() {
          std::string s = bparam;
          for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
          }
          return s;
        }();
        if (low == "true" || low == "1" || low == "yes") bfilter = 1;
        else if (low == "false" || low == "0" || low == "no") bfilter = 0;
        else {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "bad_request";
          r["error"] = "builtin 只支持 true/false";
          resp.status(400).json_str(r.dump());
          resp.end();
          return;
        }
      }
      const std::string qlow = [&to_lower, &q]() { return to_lower(q); }();
      const std::string lablow = to_lower(label);
      std::vector<Snippet> all = builtin_snippets();
      auto custom = snippets_.list();
      all.insert(all.end(), custom.begin(), custom.end());
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& s : all) {
        if (!kind.empty() && !(s.kind == kind || s.kind == "all")) continue;
        if (!label.empty() && to_lower(s.label) != lablow) continue;
        if (bfilter == 1 && !s.builtin) continue;
        if (bfilter == 0 && s.builtin) continue;
        if (!qlow.empty()) {
          const std::string hay =
              to_lower(s.name + "\n" + s.label + "\n" + s.remarks + "\n" +
                       s.code);
          if (hay.find(qlow) == std::string::npos) continue;
        }
        arr.push_back(snippet_json(s));
      }
      nlohmann::json r;
      r["ok"] = true;
      r["count"] = arr.size();
      r["snippets"] = std::move(arr);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/snippets", [this, snippet_json, is_builtin_id, err_json](
                                   uvcpp_web_request& req,
                                   uvcpp_web_response& resp,
                                   uvcpp_web_next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        err_json(400, resp, "bad_request",
                 std::string("请求体不是合法 JSON: ") + e.what());
        return;
      }
      if (!doc.is_object()) {
        err_json(400, resp, "bad_request", "请求体必须是 JSON 对象");
        return;
      }
      auto str_field = [&doc, &err_json, &resp](const char* key,
                                                std::string* out,
                                                const std::string& who) -> bool {
        auto it = doc.find(key);
        if (it == doc.end()) return true;  // 未提供，由调用方保留/默认
        if (!it->is_string()) {
          err_json(400, resp, "bad_request",
                   who + key + " 必须是字符串");
          return false;
        }
        *out = it->get<std::string>();
        return true;
      };
      std::string id;
      if (doc.find("id") != doc.end()) {
        auto it = doc.find("id");
        if (!it->is_string()) {
          err_json(400, resp, "bad_request", "id 必须是字符串");
          return;
        }
        id = it->get<std::string>();
      }
      bool have_ph = doc.find("placeholders") != doc.end();
      std::vector<std::string> ph;
      if (have_ph) {
        auto it = doc.find("placeholders");
        if (!it->is_array()) {
          err_json(400, resp, "bad_request", "placeholders 必须是字符串数组");
          return;
        }
        for (const auto& v : *it) {
          if (!v.is_string()) {
            err_json(400, resp, "bad_request",
                     "placeholders 必须是字符串数组");
            return;
          }
          ph.push_back(v.get<std::string>());
        }
      }

      auto apply_fields = [&](Snippet* s) -> bool {
        if (doc.find("name") != doc.end()) {
          if (!str_field("name", &s->name, "")) return false;
        }
        if (doc.find("kind") != doc.end()) {
          if (!str_field("kind", &s->kind, "")) return false;
        }
        if (doc.find("label") != doc.end()) {
          if (!str_field("label", &s->label, "")) return false;
        }
        if (doc.find("remarks") != doc.end()) {
          if (!str_field("remarks", &s->remarks, "")) return false;
        }
        if (doc.find("code") != doc.end()) {
          if (!str_field("code", &s->code, "")) return false;
        }
        if (have_ph) s->placeholders = ph;
        return true;
      };

      SnippetResult res;
      if (!id.empty()) {
        if (is_builtin_id(id)) {
          err_json(400, resp, "readonly", "内置片段不可修改");
          return;
        }
        Snippet cur;
        if (!snippets_.find(id, &cur)) {
          err_json(400, resp, "not_found", "片段不存在: " + id);
          return;
        }
        if (!apply_fields(&cur)) return;
        res = snippets_.update(cur);
      } else {
        Snippet s;
        if (!apply_fields(&s)) return;
        if (s.kind.empty()) s.kind = "all";
        res = snippets_.add(s);
      }
      if (!res.ok) {
        err_json(400, resp, res.code, res.error);
        return;
      }
      Snippet saved;
      if (!snippets_.find(res.id, &saved)) {
        err_json(400, resp, "failed", "片段保存后读取失败: " + res.id);
        return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["id"] = res.id;
      r["snippet"] = snippet_json(saved);
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/snippets/delete",
              [this, is_builtin_id, err_json](uvcpp_web_request& req,
                                                uvcpp_web_response& resp,
                                                uvcpp_web_next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
      } catch (const std::exception& e) {
        err_json(400, resp, "bad_request",
                 std::string("请求体不是合法 JSON: ") + e.what());
        return;
      }
      if (!doc.is_object()) {
        err_json(400, resp, "bad_request", "请求体必须是 JSON 对象");
        return;
      }
      auto it = doc.find("id");
      if (it == doc.end() || !it->is_string() || it->get<std::string>().empty()) {
        err_json(400, resp, "bad_request", "缺少 id");
        return;
      }
      const std::string id = it->get<std::string>();
      if (is_builtin_id(id)) {
        err_json(400, resp, "readonly", "内置片段不可删除");
        return;
      }
      SnippetResult res = snippets_.remove(id);
      if (!res.ok) {
        err_json(400, resp, res.code, res.error);
        return;
      }
      nlohmann::json r;
      r["ok"] = true;
      r["deleted"] = id;
      resp.json_str(r.dump());
      resp.end();
    });

    // POST /api/generate/table
    //   {"connection_id":"c1","schema":"uvcat_test","table":"users",
    //    "rows":100,"truncate":false,"dry_run":false,"seed":0,
    //    "columns":[{"name":"id","generator":"sequence","start":1,"step":1},
    //               {"name":"email","generator":"email"},
    //               {"name":"age","generator":"number","min":18,"max":60},
    //               {"name":"status","generator":"enum","values":["a","b"]}],
    //    "batch_size":200,"sample_limit":10,"use_transaction":true,
    //    "continue_on_error":false}
    //
    // 往表里批量插入合成数据；columns 省略时按列类型/列名自动选择生成器。
    // 写入走 execute_batch 参数化批写；truncate 在事务内可随失败回滚；
    // non-SQL 后端如实回 unsupported。
    app_.post("/api/generate/table", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto apply_profile = [this, &doc, &resp, &bad400](const char* kind) -> bool {
        auto pit = doc.find("profile");
        if (pit == doc.end()) return true;
        if (!pit->is_string() || pit->get<std::string>().empty()) {
          bad400("profile 必须是字符串");
          return false;
        }
        const std::string pname = pit->get<std::string>();
        nlohmann::json spec;
        if (!profiles_.get(kind, pname, &spec)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "profile_not_found";
          e["error"] = std::string("profile 不存在: ") + pname;
          resp.status(404).json_str(e.dump());
          resp.end();
          return false;
        }
        nlohmann::json merged = spec.is_object() ? spec : nlohmann::json::object();
        for (auto it = doc.begin(); it != doc.end(); ++it)
          if (it.key() != "profile") merged[it.key()] = it.value();
        doc = merged;
        return true;
      };
      auto get_str = [](const nlohmann::json& j, const char* key,
                        const std::string& def, bool* ok) -> std::string {
        auto it = j.find(key);
        if (it == j.end()) return def;
        if (!it->is_string()) { *ok = false; return def; }
        return it->get<std::string>();
      };
      auto get_bool = [](const nlohmann::json& j, const char* key, bool def,
                         bool* ok) -> bool {
        auto it = j.find(key);
        if (it == j.end()) return def;
        if (!it->is_boolean()) { *ok = false; return def; }
        return it->get<bool>();
      };
      auto get_int = [](const nlohmann::json& j, const char* key,
                        long long def, bool* ok) -> long long {
        auto it = j.find(key);
        if (it == j.end()) return def;
        if (it->is_number_integer()) return it->get<long long>();
        if (it->is_number_unsigned()) {
          return static_cast<long long>(it->get<unsigned long long>());
        }
        *ok = false;
        return def;
      };
      auto get_num = [](const nlohmann::json& j, const char* key, double def,
                        bool* ok) -> double {
        auto it = j.find(key);
        if (it == j.end()) return def;
        if (it->is_number()) return it->get<double>();
        *ok = false;
        return def;
      };

      if (!apply_profile("generate")) return;
      bool tok = true;
      std::string id = get_str(doc, "connection_id", "", &tok);
      if (!tok) { bad400("connection_id 必须是字符串"); return; }
      if (id.empty()) { bad400("缺少 connection_id"); return; }
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(id);

      GenOptions opt;
      opt.schema = get_str(doc, "schema", "", &tok);
      if (!tok) { bad400("schema 必须是字符串"); return; }
      opt.table = get_str(doc, "table", "", &tok);
      if (!tok) { bad400("table 必须是字符串"); return; }
      if (opt.table.empty()) { bad400("缺少 table"); return; }
      if (opt.schema.empty()) opt.schema = sess->database_name();

      long long iv = 0;
      iv = get_int(doc, "rows", 100, &tok);
      if (!tok) { bad400("rows 必须是整数"); return; }
      if (iv < 1 || iv > 100000) { bad400("rows 必须在 1..100000 之间"); return; }
      opt.rows = static_cast<uint64_t>(iv);
      iv = get_int(doc, "batch_size", 200, &tok);
      if (!tok) { bad400("batch_size 必须是整数"); return; }
      if (iv < 1 || iv > 5000) { bad400("batch_size 必须在 1..5000 之间"); return; }
      opt.batch_size = static_cast<size_t>(iv);
      iv = get_int(doc, "sample_limit", 10, &tok);
      if (!tok) { bad400("sample_limit 必须是整数"); return; }
      if (iv < 0 || iv > 100) { bad400("sample_limit 必须在 0..100 之间"); return; }
      opt.sample_limit = static_cast<size_t>(iv);
      iv = get_int(doc, "seed", 0, &tok);
      if (!tok) { bad400("seed 必须是整数"); return; }
      if (iv < 0) { bad400("seed 不能为负数"); return; }
      opt.seed = static_cast<uint64_t>(iv);
      opt.truncate = get_bool(doc, "truncate", false, &tok);
      if (!tok) { bad400("truncate 必须是布尔值"); return; }
      opt.dry_run = get_bool(doc, "dry_run", false, &tok);
      if (!tok) { bad400("dry_run 必须是布尔值"); return; }
      opt.use_transaction = get_bool(doc, "use_transaction", true, &tok);
      if (!tok) { bad400("use_transaction 必须是布尔值"); return; }
      opt.continue_on_error = get_bool(doc, "continue_on_error", false, &tok);
      if (!tok) { bad400("continue_on_error 必须是布尔值"); return; }

      auto cit = doc.find("columns");
      if (cit != doc.end()) {
        if (!cit->is_array()) { bad400("columns 必须是数组"); return; }
        size_t ci = 0;
        for (const auto& item : *cit) {
          const std::string w = "columns[" + std::to_string(ci++) + "].";
          if (!item.is_object()) { bad400(w + "必须是对象"); return; }
          bool cok = true;
          GenColumnOptions mc;
          mc.name = get_str(item, "name", "", &cok);
          if (!cok) { bad400(w + "name 必须是字符串"); return; }
          if (mc.name.empty()) { bad400(w + "缺少 name"); return; }
          mc.generator = get_str(item, "generator", "", &cok);
          if (!cok) { bad400(w + "generator 必须是字符串"); return; }
          mc.min = get_num(item, "min", 1, &cok);
          if (!cok) { bad400(w + "min 必须是数字"); return; }
          mc.max = get_num(item, "max", 10000, &cok);
          if (!cok) { bad400(w + "max 必须是数字"); return; }
          long long dflt_dec = mc.generator == "decimal" ? 2 : 0;
          iv = get_int(item, "decimals", dflt_dec, &cok);
          if (!cok) { bad400(w + "decimals 必须是整数"); return; }
          if (iv < -100000 || iv > 100000) {
            bad400(w + "decimals 超出范围");
            return;
          }
          mc.decimals = static_cast<int>(iv);
          if (mc.generator == "sequence") {
            iv = get_int(item, "start", 1, &cok);
            if (!cok) { bad400(w + "start 必须是整数"); return; }
            mc.start = iv;
            iv = get_int(item, "step", 1, &cok);
            if (!cok) { bad400(w + "step 必须是整数"); return; }
            mc.step = iv;
          } else if (item.find("start") != item.end()) {
            mc.start_date = get_str(item, "start", "2020-01-01", &cok);
            if (!cok) { bad400(w + "start 必须是字符串日期"); return; }
          }
          iv = get_int(item, "length", 0, &cok);
          if (!cok) { bad400(w + "length 必须是整数"); return; }
          mc.length = static_cast<int>(iv);
          mc.charset = get_str(item, "charset", "alnum", &cok);
          if (!cok) { bad400(w + "charset 必须是字符串"); return; }
          // 日期范围允许 start_date/end_date 或 start/end 两种写法
          if (item.find("start_date") != item.end()) {
            mc.start_date = get_str(item, "start_date", "2020-01-01", &cok);
            if (!cok) { bad400(w + "start_date 必须是字符串"); return; }
          }
          if (item.find("end_date") != item.end()) {
            mc.end_date = get_str(item, "end_date", "2024-12-31", &cok);
            if (!cok) { bad400(w + "end_date 必须是字符串"); return; }
          } else if (item.find("end") != item.end()) {
            mc.end_date = get_str(item, "end", "2024-12-31", &cok);
            if (!cok) { bad400(w + "end 必须是字符串"); return; }
          }
          auto vit = item.find("values");
          if (vit != item.end()) {
            if (!vit->is_array()) {
              bad400(w + "values 必须是字符串数组");
              return;
            }
            for (const auto& v : *vit) {
              if (!v.is_string()) {
                bad400(w + "values 必须是字符串数组");
                return;
              }
              mc.values.push_back(v.get<std::string>());
            }
          }
          mc.style = get_str(item, "style", "int", &cok);
          if (!cok) { bad400(w + "style 必须是字符串"); return; }
          mc.value = get_str(item, "value", "", &cok);
          if (!cok) { bad400(w + "value 必须是字符串"); return; }
          mc.null_percent = get_num(item, "null_percent", 0, &cok);
          if (!cok) { bad400(w + "null_percent 必须是数字"); return; }
          mc.unique = get_bool(item, "unique", false, &cok);
          if (!cok) { bad400(w + "unique 必须是布尔值"); return; }
          mc.case_convert = get_str(item, "case_convert", "", &cok);
          if (!cok) { bad400(w + "case_convert 必须是字符串"); return; }
          opt.columns.push_back(std::move(mc));
        }
      }

      run_async(resp, next, [sess, kind, opt](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "unsupported";
          r["error"] = "该后端没有关系表，无法生成测试数据";
          *out = r.dump();
          return true;
        }
        GenResult gr = generate_rows(kind, *sess, *meta, opt);
        nlohmann::json r;
        r["ok"] = gr.ok;
        r["schema"] = gr.schema;
        r["table"] = gr.table;
        r["dry_run"] = gr.dry_run;
        r["elapsed_ms"] = gr.elapsed_ms;
        if (!gr.ok) {
          if (!gr.code.empty()) r["code"] = gr.code;
          r["error"] = sanitize_error(gr.error);
        } else {
          r["rows_requested"] = gr.rows_requested;
          r["rows_inserted"] = gr.rows_inserted;
          r["columns"] = gr.columns;
          r["column_names"] = gr.column_names;
        }
        nlohmann::json errs = nlohmann::json::array();
        for (const auto& e : gr.errors) errs.push_back(sanitize_error(e));
        r["errors"] = std::move(errs);
        nlohmann::json sample = nlohmann::json::array();
        for (const auto& cells : gr.sample) {
          nlohmann::json row = nlohmann::json::object();
          for (size_t i = 0; i < gr.column_names.size() && i < cells.size(); ++i) {
            if (cells[i].is_null) row[gr.column_names[i]] = nullptr;
            else row[gr.column_names[i]] = cells[i].value;
          }
          sample.push_back(std::move(row));
        }
        r["sample"] = std::move(sample);
        *out = r.dump();
        return true;
      });
    });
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
      t.sql = json_get(body, "sql");
      t.table = json_get(body, "table");
      t.file = json_get(body, "file");
      t.target_schema = json_get(body, "target_schema");
      t.template_name = json_get(body, "template_name");
      t.include_deletes = json_get_bool(body, "include_deletes", false);
      t.include_drops = json_get_bool(body, "include_drops", false);
      t.has_header = json_get_bool(body, "has_header", true);
      t.interval_sec = (int)json_get_num(body, "interval_sec", 60);
      t.enabled = json_get_bool(body, "enabled", true);
      const std::string sched_mode = json_get(body, "mode");
      const bool has_structured =
          !sched_mode.empty() || json_has_key(body, "interval_value") ||
          json_has_key(body, "interval_unit") ||
          json_has_key(body, "weekdays") || json_has_key(body, "time") ||
          json_has_key(body, "date") || json_has_key(body, "max_runs");
      t.mode = sched_mode;
      if (json_has_key(body, "interval_value"))
        t.interval_value = json_get_num(body, "interval_value", 0);
      t.interval_unit = json_get(body, "interval_unit");
      t.max_runs = (int)json_get_num(body, "max_runs", 0);
      t.runs_done = 0;
      if (json_has_key(body, "weekdays")) {
        const std::vector<long long> wd = json_get_num_array(body, "weekdays");
        for (size_t i = 0; i < wd.size(); ++i)
          t.weekdays.push_back((int)wd[i]);
      }
      t.time = json_get(body, "time");
      t.date = json_get(body, "date");
      if (has_structured && t.mode.empty() &&
          json_has_key(body, "interval_value"))
        t.mode = kScheduleModeInterval;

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

      // 也接受已保存连接的 connection_id / target_connection_id：口令保存在
      // 服务端 ConnectionStore 里，前端拿不到明文口令，只传连接名。
      const std::string saved_cid = json_get(body, "connection_id");
      if (!saved_cid.empty()) {
        ConnectionSpec saved;
        if (!connections_.get(saved_cid, &saved)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"连接不存在：" +
              json_escape(saved_cid) + "\"}");
          resp.end();
          return;
        }
        t.connection = saved;
      }

      // 目标连接（sync_data / sync_structure / transfer）
      const std::string tgt = json_get_object(body, "target");
      if (!tgt.empty()) {
        t.has_target = true;
        const std::string tk = json_get(tgt, "kind");
        t.target.kind = db_kind_from_string(tk.empty() ? "mysql" : tk);
        t.target.host = json_get(tgt, "host");
        t.target.user = json_get(tgt, "user");
        t.target.password = json_get(tgt, "password");
        t.target.database = json_get(tgt, "database");
        t.target.port = (uint16_t)json_get_num(tgt, "port",
                                               t.target.default_port());
        const std::string tps = json_get(tgt, "port");
        if (!tps.empty()) {
          try { t.target.port = (uint16_t)std::stoul(tps); } catch (...) {}
        }
        if (t.target.host.empty()) {
          if (t.target.kind != DbKind::SQLite) t.target.host = "127.0.0.1";
        }
      }
      const std::string saved_tcid = json_get(body, "target_connection_id");
      if (!saved_tcid.empty()) {
        ConnectionSpec saved_t;
        if (!connections_.get(saved_tcid, &saved_t)) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"目标连接不存在：" +
              json_escape(saved_tcid) + "\"}");
          resp.end();
          return;
        }
        t.target = saved_t;
        t.has_target = true;
      }
      if (t.schema.empty() && t.kind != "transfer_template")
        t.schema = t.connection.database;
      if (t.kind == "sync_data" || t.kind == "sync_structure" ||
          t.kind == "transfer") {
        if (t.has_target && t.target_schema.empty() &&
            !t.target.database.empty())
          t.target_schema = t.target.database;
      }

      std::string err;
      const bool known_kind =
          t.kind == "schema" || t.kind == "dump_sql" || t.kind == "native" ||
          t.kind == "query" || t.kind == "export" || t.kind == "sync_data" ||
          t.kind == "sync_structure" || t.kind == "transfer" ||
          t.kind == "transfer_template" || t.kind == "import";
      const int64_t sched_now = schedule_now_epoch();
      if (!known_kind) {
        err = "kind 必须是 schema / dump_sql / native / query / export / "
              "sync_data / sync_structure / transfer / transfer_template / import";
      } else if (!has_structured) {
        // 旧请求：只给 interval_sec，保持 >=60 秒周期语义。
        if (t.interval_sec < 60) {
          err = "interval_sec 不能小于 60";
        } else {
          t.mode = kScheduleModeInterval;
          t.interval_value = t.interval_sec;
          t.interval_unit = "second";
          t.max_runs = 0;
          t.runs_done = 0;
          t.next_due = sched_now;  // 与旧行为一致：新增后立即评估一次
        }
      } else {
        ScheduleSpec sp;
        sp.mode = t.mode;
        sp.interval_value = t.interval_value;
        sp.interval_unit = t.interval_unit;
        sp.interval_sec = t.interval_sec;
        sp.weekdays = t.weekdays;
        sp.time = t.time;
        sp.date = t.date;
        sp.runs_done = 0;
        sp.max_runs = t.max_runs;
        std::string serr;
        if (!validate_schedule_spec(&sp, sched_now, &serr)) {
          err = serr;
        } else {
          t.mode = sp.mode;
          t.interval_value = sp.interval_value;
          t.interval_unit = sp.interval_unit;
          t.interval_sec = sp.interval_sec > 2147483647LL
                              ? 2147483647
                              : (int)sp.interval_sec;
          t.weekdays = sp.weekdays;
          t.time = sp.time;
          t.date = sp.date;
          t.max_runs = sp.max_runs;
          t.runs_done = 0;
          t.next_due = compute_next_due(sp, sched_now, false);
          if (t.next_due == 0) err = "无法计算下一次执行时间";
        }
      }
      if (err.empty()) {
        if (t.schema.empty() && t.kind != "transfer_template")
          err = "缺少 schema（或 connection.database）";
        else if ((t.kind == "query" || t.kind == "export") && t.sql.empty())
          err = t.kind + " 任务需要 sql";
        else if (t.kind == "export" && t.format == "sql" && t.table.empty())
          err = "export format=sql 需要 table";
        else if (t.kind == "sync_data" || t.kind == "sync_structure" ||
                 t.kind == "transfer" || t.kind == "transfer_template") {
          if (!t.has_target)
            err = t.kind + " 任务需要 target 连接";
          else if (t.kind == "transfer_template") {
            if (t.template_name.empty())
              err = "transfer_template 任务需要 template_name";
          } else if (t.target_schema.empty())
            err = t.kind + " 任务需要 target_schema 或 target.database";
        } else if (t.kind == "import") {
          if (t.file.empty()) err = "import 任务需要 file";
          else if (t.format != "sql" && t.table.empty())
            err = "import 任务需要 table";
        }
      }
      if (err.empty() && t.out_dir.empty()) {
        if (t.kind == "schema" || t.kind == "dump_sql" || t.kind == "native")
          t.out_dir = cfg_.data_dir + "/backup-" + t.schema;
        else
          t.out_dir = cfg_.data_dir + "/schedule-" + t.kind +
                      (t.schema.empty() ? "" : "-" + t.schema);
      }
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

    // ---- 任务运行历史 ----
    //
    // schedule 里每个任务只留最后一次 last_run/last_status/last_error；要回答
    // 「昨晚那次备份为什么失败」需要历次记录。
    //
    // GET  /api/tasks/runs?task_id=&status=&source=&limit=&before_id=&offset=
    //   按 id 倒序（最新在前）。before_id 是游标：只回 id < before_id，
    //   响应带 next_before_id 供下一页用。
    // POST /api/tasks/runs/clear   清空（内存 + 文件）
    app_.get("/api/tasks/runs", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next) {
      TaskRunFilter f;
      f.task_id = qparam(req, "task_id");
      f.status = qparam(req, "status");
      f.source = qparam(req, "source");
      auto size_param = [&req](const char* name, size_t fallback) -> size_t {
        const std::string* v = req.query(name);
        if (!v || v->empty()) return fallback;
        try { return static_cast<size_t>(std::stoull(*v)); } catch (...) {
          return fallback;
        }
      };
      f.limit = size_param("limit", 50);
      if (f.limit == 0) f.limit = 50;
      if (f.limit > 1000) f.limit = 1000;
      f.offset = size_param("offset", 0);
      const size_t before = size_param("before_id", 0);
      if (before > 0) { f.has_before_id = true; f.before_id = before; }
      if (!f.status.empty() && f.status != "ok" && f.status != "error" &&
          f.status != "skipped") {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"status 只能是 ok / error / skipped\"}");
        resp.end();
        return;
      }
      if (!f.source.empty() && f.source != "timer" && f.source != "manual") {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"source 只能是 timer / manual\"}");
        resp.end();
        return;
      }

      bool truncated = false;
      const auto runs = task_runs_.list(f, &truncated);
      std::ostringstream o;
      o << "{\"ok\":true,\"count\":" << runs.size()
        << ",\"capacity\":" << task_runs_.capacity()
        << ",\"total\":" << task_runs_.size()
        << ",\"has_more\":" << (truncated ? "true" : "false")
        << ",\"next_before_id\":"
        << (runs.empty() ? 0 : runs.back().id) << ",\"runs\":[";
      for (size_t i = 0; i < runs.size(); ++i) {
        const TaskRunRecord& r = runs[i];
        if (i) o << ',';
        o << "{\"id\":" << r.id
          << ",\"ts\":\"" << json_escape(r.ts) << "\""
          << ",\"duration_ms\":" << r.duration_ms
          << ",\"task_id\":\"" << json_escape(r.task_id) << "\""
          << ",\"task_name\":\"" << json_escape(r.task_name) << "\""
          << ",\"kind\":\"" << json_escape(r.kind) << "\""
          << ",\"schema\":\"" << json_escape(r.schema) << "\""
          << ",\"status\":\"" << json_escape(r.status) << "\""
          << ",\"source\":\"" << json_escape(r.source) << "\""
          << ",\"output\":\"" << json_escape(r.output) << "\"";
        if (!r.error.empty())
          o << ",\"error\":\"" << json_escape(sanitize_error(r.error)) << '"';
        o << "}";
      }
      o << "]}";
      resp.json_str(o.str());
      resp.end();
    });

    app_.post("/api/tasks/runs/clear", [this](uvcpp_web_request&,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next) {
      if (!task_runs_.clear()) {
        resp.status(500).json_str(
            "{\"ok\":false,\"error\":\"清空 task_runs.jsonl 失败\"}");
        resp.end();
        return;
      }
      resp.json_str("{\"ok\":true,\"cleared\":true,\"total\":0}");
      resp.end();
    });
  }

  /// 单表/多表导出 SQL（结构 / 数据 / 结构+数据），按引擎方言生成，返回文件内容。
  /// POST /api/table/export_sql
  ///   { connection_id, schema, table?, tables?, mode: structure|data|both,
  ///     drop: true|false, preview: true|false, max_preview_rows?: 12 }
  void register_table_export_sql_route() {
    app_.post("/api/table/export_sql", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string mode = json_get(body, "mode");
      if (mode.empty()) mode = "both";
      const bool drop = json_get_bool(body, "drop", true);
      const bool preview = json_get_bool(body, "preview", false);
      if (id.empty() || schema.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id 或 schema\"}");
        resp.end(); return;
      }
      if (mode != "structure" && mode != "data" && mode != "both") {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"mode 只能是 structure / data / both\"}");
        resp.end(); return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      std::vector<std::string> wanted;
      try {
        nlohmann::json j = nlohmann::json::parse(body);
        if (j.contains("tables") && j["tables"].is_array()) {
          for (const auto& x : j["tables"]) if (x.is_string()) wanted.push_back(x.get<std::string>());
        }
        if (j.contains("table") && j["table"].is_string() && j["table"].get<std::string>().size())
          wanted.push_back(j["table"].get<std::string>());
      } catch (...) {}
      const size_t max_preview_rows = preview ? 12u : 0u;
      run_async(resp, next, [sess, kind, schema, mode, drop, preview, wanted, max_preview_rows](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        const std::string backend = to_string(kind);
        if (backend == "mongodb" || backend == "redis") {
          nlohmann::json e; e["ok"] = false; e["code"] = "UNSUPPORTED";
          e["error"] = backend + " 不支持 SQL 导出（集合/键请使用脚本导出）";
          *out = e.dump(); return true;
        }
        const std::string ts = QueryHistory::now_iso8601_ms();
        const bool want_struct = (mode == "structure" || mode == "both");
        const bool want_data = (mode == "data" || mode == "both");
        std::string err;
        std::vector<TableInfo> all;
        if (!meta->list_tables(schema, &all, &err)) {
          nlohmann::json e; e["ok"] = false; e["error"] = "读取表列表失败：" + err;
          *out = e.dump(); return true;
        }
        std::vector<TableInfo> chosen;
        if (wanted.empty()) {
          for (const auto& t : all) if (t.type == "BASE TABLE") chosen.push_back(t);
        } else {
          for (const auto& w : wanted) {
            bool found = false;
            for (const auto& t : all) {
              bool eq = t.name == w;
              if (!eq) {
                std::string lw = w, ln = t.name;
                std::transform(lw.begin(), lw.end(), lw.begin(), ::tolower);
                std::transform(ln.begin(), ln.end(), ln.begin(), ::tolower);
                eq = (lw == ln);
              }
              if (eq) { chosen.push_back(t); found = true; break; }
            }
            if (!found) {
              nlohmann::json e; e["ok"] = false; e["error"] = "表不存在：" + w;
              *out = e.dump(); return true;
            }
          }
        }
        // 预览有界：单表最多 12 行（max_preview_rows），总 content 预算 512 KiB，
        // 并跳过二进制/LOB 列（文本列在 SQL 层截断），避免把数百 MB 的 LOB 原值
        // 塞进 JSON 响应。下载（preview=false）仍走 SELECT *，保持完整列与原值。
        const size_t kPreviewByteLimit = 512u * 1024u;
        const size_t kPreviewReserve = 1024u;
        const size_t kPreviewTruncateAt = kPreviewByteLimit - kPreviewReserve;
        const size_t kPreviewTextChars = 256;
        const size_t kPreviewMaxValueBytes = 4096;

        auto is_one_of = [](const std::string& key, std::initializer_list<const char*> list) {
          for (const char* s : list) if (key == s) return true;
          return false;
        };
        // 列类型归一化：取 data_type（缺失时 column_type），去掉括号参数与空白并转大写。
        // 例：longblob / LONG RAW / character varying(64) → LONGBLOB / LONGRAW / CHARACTERVARYING。
        auto type_key = [](const ColumnInfo& c) -> std::string {
          std::string t = c.data_type.empty() ? c.column_type : c.data_type;
          if (t.empty()) t = c.column_type;
          std::string out;
          int depth = 0;
          for (size_t i = 0; i < t.size(); ++i) {
            char ch = t[i];
            if (ch == '(') { ++depth; continue; }
            if (ch == ')') { if (depth > 0) --depth; continue; }
            if (depth > 0) continue;
            if (std::isspace(static_cast<unsigned char>(ch))) continue;
            out.push_back(static_cast<char>(
                std::toupper(static_cast<unsigned char>(ch))));
          }
          return out;
        };
        auto is_array_type = [](const std::string& key) {
          return key.size() > 2 && key.compare(key.size() - 2, 2, "[]") == 0;
        };
        auto is_binary_lob = [&](const std::string& key) {
          if (is_array_type(key)) return false;
          if (is_one_of(key, {"BLOB", "TINYBLOB", "MEDIUMBLOB", "LONGBLOB",
                              "BYTEA", "BINARY", "VARBINARY", "RAW", "LONGRAW",
                              "IMAGE", "BFILE", "LONG", "XMLTYPE", "GEOMETRY",
                              "POINT", "LINESTRING", "POLYGON", "MULTIPOINT",
                              "MULTILINESTRING", "MULTIPOLYGON",
                              "GEOMETRYCOLLECTION", "GEOMCOLLECTION"})) {
            return true;
          }
          // SQL Server 的 timestamp 是 rowversion 二进制，MySQL 的 timestamp 是时间。
          return backend == "sqlserver" && key == "TIMESTAMP";
        };
        auto is_text_col = [&](const std::string& key) {
          if (is_array_type(key)) return true;
          return is_one_of(key, {"CHAR", "CHARACTER", "VARCHAR", "CHARACTERVARYING",
                                 "NCHAR", "NVARCHAR", "NVARCHAR2", "VARCHAR2",
                                 "TEXT", "TINYTEXT", "MEDIUMTEXT", "LONGTEXT",
                                 "CLOB", "NCLOB", "NTEXT", "XML", "JSON", "JSONB",
                                 "CITEXT", "BPCHAR"});
        };
        auto preview_select_expr = [&](const ColumnInfo& c,
                                       const std::string& key) -> std::string {
          const std::string ident = meta->quote_ident(c.name);
          if (!is_text_col(key)) return ident;
          const std::string n = std::to_string(kPreviewTextChars);
          if (backend == "mysql" || backend == "mariadb")
            return "LEFT(" + ident + ", " + n + ")";
          if (backend == "postgres")
            return "LEFT(CAST(" + ident + " AS TEXT), " + n + ")";
          if (backend == "sqlserver")
            return "LEFT(CAST(" + ident + " AS NVARCHAR(MAX)), " + n + ")";
          if (backend == "oracle") {
            if (key == "CLOB" || key == "NCLOB")
              return "DBMS_LOB.SUBSTR(" + ident + ", " + n + ", 1)";
            return "SUBSTR(" + ident + ", 1, " + n + ")";
          }
          if (backend == "sqlite")
            return "SUBSTR(" + ident + ", 1, " + n + ")";
          return ident;
        };
        auto join_names = [](const std::vector<std::string>& v) -> std::string {
          std::string s;
          for (size_t i = 0; i < v.size(); ++i) {
            if (i) s += ", ";
            s += v[i];
          }
          return s;
        };

        std::string content;
        content.reserve(8192);
        content += "-- uvcat SQL export\n";
        content += "-- engine: " + backend + "\n";
        content += "-- schema: " + schema + "\n";
        content += "-- mode: " + mode + "\n";
        content += "-- generated_at: " + ts + "\n";
        if (preview) content += "-- preview: 每表最多 " + std::to_string(max_preview_rows) + " 行数据\n";
        content += "\n";
        if (backend == "mysql" || backend == "mariadb") {
          content += "SET NAMES utf8mb4;\n";
          content += "SET FOREIGN_KEY_CHECKS = 0;\n\n";
        } else if (backend == "sqlserver") {
          content += "SET NOCOUNT ON;\nGO\n\n";
        }
        // rows = 本次响应 content 中实际输出的 INSERT 数据行数：
        // 下载时是完整行数；预览时受每表 12 行、总字节预算和跳列影响。
        uint64_t total_rows = 0;
        uint64_t exported_tables = 0;
        bool preview_truncated = false;
        size_t preview_skipped_tables = 0;
        std::vector<std::string> preview_skipped_columns;
        std::vector<std::string> preview_truncated_columns;
        std::string failed;
        auto qualified = [&](const TableInfo& t) {
          return meta->quote_ident(schema) + "." + meta->quote_ident(t.name);
        };
        std::vector<const TableInfo*> base_tables;
        for (const auto& t : chosen) if (t.type == "BASE TABLE") base_tables.push_back(&t);
        for (size_t bi = 0; bi < base_tables.size(); ++bi) {
          const TableInfo& t = *base_tables[bi];
          if (preview && content.size() > kPreviewTruncateAt) {
            preview_truncated = true;
            preview_skipped_tables = base_tables.size() - bi;
            break;
          }
          const size_t table_mark = content.size();
          const std::string qname = qualified(t);
          if (want_struct) {
            if (drop) {
              if (backend == "oracle") content += "DROP TABLE " + qname + ";\n";
              else content += "DROP TABLE IF EXISTS " + qname + ";\n";
            }
            std::string ddl;
            if (!meta->show_create_table(schema, t.name, &ddl, &err)) {
              failed = t.name + ": " + err; break;
            }
            content += ddl;
            if (ddl.empty() || (ddl.back() != ';' && ddl.back() != '\n')) content += ";\n";
            content += "\n";
          }
          if (preview && content.size() > kPreviewTruncateAt) {
            content.resize(table_mark);
            preview_truncated = true;
            preview_skipped_tables = base_tables.size() - bi;
            break;
          }
          ++exported_tables;
          bool stop_after_table = false;
          if (want_data) {
            std::vector<ColumnInfo> cols;
            if (!meta->list_columns(schema, t.name, &cols, &err)) { failed = t.name + ": " + err; break; }
            if (preview) {
              const size_t skipped_before = preview_skipped_columns.size();
              const size_t trunc_before = preview_truncated_columns.size();
              std::vector<size_t> kept;
              std::vector<bool> kept_is_text;
              std::vector<std::string> sel_exprs;
              std::vector<std::string> skipped_cols;
              for (size_t i = 0; i < cols.size(); ++i) {
                const std::string key = type_key(cols[i]);
                if (is_binary_lob(key)) {
                  skipped_cols.push_back(cols[i].name);
                  preview_skipped_columns.push_back(t.name + "." + cols[i].name);
                  continue;
                }
                kept.push_back(i);
                kept_is_text.push_back(is_text_col(key));
                sel_exprs.push_back(preview_select_expr(cols[i], key));
              }
              if (!skipped_cols.empty()) {
                content += "-- 预览已跳过二进制/大字段列: " +
                           join_names(skipped_cols) + "\n";
              }
              if (kept.empty()) {
                if (!skipped_cols.empty())
                  content += "-- 预览跳过该表数据：所有列均为二进制/大字段\n\n";
                continue;
              }
              if (content.size() > kPreviewTruncateAt) {
                content.resize(table_mark);
                --exported_tables;
                preview_skipped_columns.resize(skipped_before);
                preview_truncated_columns.resize(trunc_before);
                preview_truncated = true;
                preview_skipped_tables = base_tables.size() - bi;
                break;
              }
              std::string select_list = join_names(sel_exprs);
              std::string col_list;
              for (size_t k = 0; k < kept.size(); ++k) {
                if (k) col_list += ", ";
                col_list += meta->quote_ident(cols[kept[k]].name);
              }
              std::string sql;
              if (max_preview_rows > 0) {
                if (backend == "sqlserver")
                  sql = "SELECT TOP " + std::to_string(max_preview_rows) + " " +
                        select_list + " FROM " + qname;
                else if (backend == "oracle")
                  sql = "SELECT " + select_list + " FROM " + qname +
                        " WHERE ROWNUM <= " + std::to_string(max_preview_rows);
                else
                  sql = "SELECT " + select_list + " FROM " + qname +
                        " LIMIT " + std::to_string(max_preview_rows);
              } else {
                sql = "SELECT " + select_list + " FROM " + qname;
              }
              ResultSet rs = sess->query(sql);
              if (!rs.ok) { failed = t.name + ": " + rs.error; break; }
              // 只有真的截到了上限的文本列才提示，避免普通小表出现多余注释。
              std::vector<bool> text_cut(kept.size(), false);
              bool any_text_cut = false;
              for (const auto& row : rs.rows) {
                const size_t n = std::min(row.size(), kept.size());
                for (size_t k = 0; k < n; ++k) {
                  if (!kept_is_text[k] || row[k] == "\\N") continue;
                  size_t chars = 0;
                  for (size_t ci = 0; ci < row[k].size(); ++ci) {
                    if ((static_cast<unsigned char>(row[k][ci]) & 0xC0) != 0x80) ++chars;
                  }
                  if (chars >= kPreviewTextChars) {
                    if (!text_cut[k]) any_text_cut = true;
                    text_cut[k] = true;
                  }
                }
              }
              if (any_text_cut) {
                std::vector<std::string> cut_cols;
                for (size_t k = 0; k < kept.size(); ++k) {
                  if (text_cut[k]) {
                    cut_cols.push_back(cols[kept[k]].name);
                    preview_truncated_columns.push_back(
                        t.name + "." + cols[kept[k]].name);
                  }
                }
                std::string note = "-- 预览已截断大文本列（最多 " +
                                   std::to_string(kPreviewTextChars) + " 字符）: " +
                                   join_names(cut_cols) + "\n";
                if (content.size() + note.size() > kPreviewTruncateAt) {
                  content.resize(table_mark);
                  --exported_tables;
                  preview_skipped_columns.resize(skipped_before);
                  preview_truncated_columns.resize(trunc_before);
                  preview_truncated = true;
                  preview_skipped_tables = base_tables.size() - bi;
                  break;
                }
                content += note;
              }
              bool row_budget_cut = false;
              for (const auto& row : rs.rows) {
                std::string row_sql = "INSERT INTO " + qname + " (" + col_list + ") VALUES (";
                const size_t n = std::min(row.size(), kept.size());
                for (size_t k = 0; k < n; ++k) {
                  if (k) row_sql += ", ";
                  if (row[k] == "\\N") {
                    row_sql += "NULL";
                  } else {
                    std::string val = row[k];
                    if (val.size() > kPreviewMaxValueBytes) val.resize(kPreviewMaxValueBytes);
                    row_sql += meta->quote_literal(val);
                  }
                }
                row_sql += ");\n";
                if (content.size() + row_sql.size() > kPreviewTruncateAt) {
                  row_budget_cut = true;
                  break;
                }
                content += row_sql;
                ++total_rows;
              }
              if (row_budget_cut) {
                content += "-- 预览已截断：当前表仅展示部分行（超出预览总量上限）\n";
                stop_after_table = true;
              } else if (!rs.rows.empty()) {
                content += "\n";
              }
            } else {
              // 下载：完整列、完整值，行为与本次修复前保持一致。
              std::string sql = "SELECT * FROM " + qname;
              ResultSet rs = sess->query(sql);
              if (!rs.ok) { failed = t.name + ": " + rs.error; break; }
              std::string col_list;
              for (size_t i = 0; i < cols.size(); ++i) {
                if (i) col_list += ", ";
                col_list += meta->quote_ident(cols[i].name);
              }
              for (const auto& row : rs.rows) {
                content += "INSERT INTO " + qname + " (" + col_list + ") VALUES (";
                const size_t n = std::min(row.size(), cols.size());
                for (size_t i = 0; i < n; ++i) {
                  if (i) content += ", ";
                  if (row[i] == "\\N") content += "NULL";
                  else content += meta->quote_literal(row[i]);
                }
                content += ");\n";
                ++total_rows;
              }
              if (!rs.rows.empty()) content += "\n";
            }
          }
          if (stop_after_table) {
            preview_truncated = true;
            preview_skipped_tables = base_tables.size() - bi - 1;
            break;
          }
        }
        if (backend == "mysql" || backend == "mariadb") content += "SET FOREIGN_KEY_CHECKS = 1;\n";
        if (backend == "sqlserver") content += "GO\n";
        if (preview && preview_truncated) {
          content += "-- 预览已截断：剩余 " +
                     std::to_string(preview_skipped_tables) +
                     " 张表未在预览中展示；下载文件包含完整内容\n";
        }
        // JSON 字符串必须是合法 UTF-8；二进制/非 UTF-8 列值若原样写入
        // content 会让 nlohmann::json::dump() 抛 type_error.316 直接终止进程。
        auto utf8_safe = [](const std::string& s) {
          std::string o;
          o.reserve(s.size());
          size_t i = 0;
          while (i < s.size()) {
            unsigned char c = (unsigned char)s[i];
            size_t len = 0;
            if (c < 0x80) len = 1;
            else if ((c & 0xE0) == 0xC0) len = 2;
            else if ((c & 0xF0) == 0xE0) len = 3;
            else if ((c & 0xF8) == 0xF0) len = 4;
            bool ok = len > 0 && i + len <= s.size();
            if (ok) {
              for (size_t k = 1; k < len; ++k) {
                unsigned char cc = (unsigned char)s[i + k];
                if ((cc & 0xC0) != 0x80) { ok = false; break; }
              }
              if (ok && len == 2 && c < 0xC2) ok = false;
              if (ok && len == 3) {
                unsigned char c1 = (unsigned char)s[i + 1];
                if ((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 >= 0xA0)) ok = false;
              }
              if (ok && len == 4) {
                unsigned char c1 = (unsigned char)s[i + 1];
                if (c > 0xF4 || (c == 0xF0 && c1 < 0x90) || (c == 0xF4 && c1 >= 0x90)) ok = false;
              }
            }
            if (ok) { o.append(s, i, len); i += len; }
            else { o.push_back('?'); ++i; }
          }
          return o;
        };
        nlohmann::json r;
        r["ok"] = failed.empty();
        if (!failed.empty()) r["error"] = utf8_safe(failed);
        r["engine"] = backend;
        r["schema"] = schema;
        r["mode"] = mode;
        r["preview"] = preview;
        r["generated_at"] = ts;
        r["content"] = utf8_safe(content);
        r["bytes"] = content.size();
        r["tables"] = exported_tables;
        r["rows"] = total_rows;
        if (preview) {
          r["preview_rows_per_table"] = max_preview_rows;
          r["preview_truncated"] = preview_truncated;
          r["preview_skipped_tables"] = preview_skipped_tables;
          r["preview_max_bytes"] = static_cast<unsigned long long>(kPreviewByteLimit);
          nlohmann::json skipped = nlohmann::json::array();
          for (size_t i = 0; i < preview_skipped_columns.size(); ++i)
            skipped.push_back(preview_skipped_columns[i]);
          r["preview_skipped_columns"] = skipped;
          nlohmann::json trunc_cols = nlohmann::json::array();
          for (size_t i = 0; i < preview_truncated_columns.size(); ++i)
            trunc_cols.push_back(preview_truncated_columns[i]);
          r["preview_truncated_columns"] = trunc_cols;
        }
        *out = r.dump();
        return true;
      });
    });
  }

  // ---- 备份任务（持久化 / 暂停继续停止 / 压缩） ----
  std::string backup_jobs_path() const {
    return bk_jobs_dir(cfg_.data_dir);
  }

  void ensure_backup_jobs_loaded() {
    std::lock_guard<std::mutex> lk(backup_jobs_mu_);
    if (backup_jobs_loaded_) return;
    backup_jobs_loaded_ = true;
    const std::string dir = backup_jobs_path();
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != nullptr) {
      std::string name = e->d_name;
      if (name.size() < 6 ||
          name.compare(name.size() - 5, 5, ".json") != 0)
        continue;
      std::string raw;
      if (!tf_read_file(dir + "/" + name, &raw)) continue;
      nlohmann::json j;
      try { j = nlohmann::json::parse(raw); } catch (...) { continue; }
      bool changed = false;
      auto job = BackupJob::from_json(j, &changed);
      if (!job) continue;
      if (backup_jobs_.count(job->id()) == 0) backup_jobs_[job->id()] = job;
      if (changed) bk_persist(dir, job);
    }
    closedir(d);
  }

  std::shared_ptr<BackupJob> backup_job_create(const std::string& kind) {
    ensure_backup_jobs_loaded();
    std::lock_guard<std::mutex> lk(backup_jobs_mu_);
    const std::string dir = backup_jobs_path();
    const uint64_t now = tf_wall_ms();
    std::string id;
    for (int tries = 0; tries < 1000; ++tries) {
      const uint64_t n = ++backup_job_seq_;
      id = "bk" + std::to_string(now) + "-" + std::to_string(n);
      if (backup_jobs_.find(id) == backup_jobs_.end() &&
          access((dir + "/" + id + ".json").c_str(), F_OK) != 0)
        break;
      id.clear();
    }
    if (id.empty()) {
      id = "bk" + std::to_string(now) + "-x" +
           std::to_string(++backup_job_seq_);
    }
    auto job = std::make_shared<BackupJob>(id, kind);
    backup_jobs_[id] = job;
    return job;
  }

  std::shared_ptr<BackupJob> backup_job_lookup(const std::string& id) {
    if (!tf_valid_job_id(id)) return std::shared_ptr<BackupJob>();
    ensure_backup_jobs_loaded();
    std::lock_guard<std::mutex> lk(backup_jobs_mu_);
    auto it = backup_jobs_.find(id);
    if (it != backup_jobs_.end()) return it->second;
    return std::shared_ptr<BackupJob>();
  }

  void backup_job_persist(const std::shared_ptr<BackupJob>& job) {
    const std::string dir = backup_jobs_path();
    bk_mkdir_p(dir);
    bk_persist(dir, job);
    bk_prune_jobs(dir, 50);
  }

  nlohmann::json backup_jobs_list_json(bool include_logs) {
    ensure_backup_jobs_loaded();
    std::vector<std::shared_ptr<BackupJob>> jobs;
    {
      std::lock_guard<std::mutex> lk(backup_jobs_mu_);
      for (auto it = backup_jobs_.begin(); it != backup_jobs_.end(); ++it)
        jobs.push_back(it->second);
    }
    struct Row {
      nlohmann::json j;
      uint64_t started;
      int active;
    };
    std::vector<Row> rows;
    for (size_t i = 0; i < jobs.size(); ++i) {
      nlohmann::json j = jobs[i]->to_json(include_logs);
      Row r;
      r.started = static_cast<uint64_t>(
          std::max<long long>(0, tf_num(j, "started_at_ms", 0)));
      const std::string st = tf_str(j, "state", "");
      r.active = (st == "running" || st == "paused") ? 1 : 0;
      r.j = j;
      rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
      if (a.active != b.active) return a.active > b.active;
      return a.started > b.started;
    });
    nlohmann::json arr = nlohmann::json::array();
    for (size_t i = 0; i < rows.size(); ++i) arr.push_back(rows[i].j);
    return arr;
  }

  static bool bk_allowed_input(const std::string& data_dir,
                               const std::string& abs,
                               std::string* resolved, std::string* err) {
    char rbuf[PATH_MAX];
    if (!realpath(abs.c_str(), rbuf)) {
      if (err) *err = "文件不存在或路径非法";
      return false;
    }
    const std::string rp = rbuf;
    char dbuf[PATH_MAX];
    if (!realpath(data_dir.c_str(), dbuf)) {
      if (err) *err = "数据目录不可用";
      return false;
    }
    const std::string rd = dbuf;
    const std::string backups = rd + "/backups/";
    const std::string exports = rd + "/exports/";
    bool allowed = false;
    if (rp.compare(0, backups.size(), backups) == 0) {
      allowed = true;
    } else if (rp.compare(0, exports.size(), exports) == 0) {
      allowed = true;
    } else if (rp.compare(0, rd.size() + 1, rd + "/") == 0) {
      const size_t slash = rp.find('/', rd.size() + 1);
      if (slash == std::string::npos) {
        // data_dir 根目录下的文件：只允许常见备份/导出扩展名，排除配置/安全 JSON
        const std::string base = bk_basename(rp);
        const size_t dot = base.rfind('.');
        std::string ext = dot == std::string::npos ? "" : base.substr(dot + 1);
        for (size_t i = 0; i < ext.size(); ++i)
          ext[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(ext[i])));
        if (ext == "sql" || ext == "uvb" || ext == "uvbak" || ext == "nb3" ||
            ext == "dump" || ext == "bak" || ext == "db" || ext == "rdb" ||
            ext == "zip")
          allowed = true;
      } else {
        const std::string top =
            rp.substr(rd.size() + 1, slash - rd.size() - 1);
        if (top.rfind("backup-", 0) == 0) allowed = true;
      }
    }
    if (!allowed) {
      if (err) *err = "只允许压缩备份目录或已生成导出目录内的文件";
      return false;
    }
    struct stat st;
    if (::stat(rp.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
      if (err) *err = "输入路径不是普通文件";
      return false;
    }
    if (resolved) *resolved = rp;
    return true;
  }

  static std::string bk_unique_zip_path(const std::string& input) {
    struct stat st;
    const std::string base = input + ".zip";
    if (::stat(base.c_str(), &st) != 0) return base;
    for (int i = 1; i < 1000; ++i) {
      const std::string cand = input + "." + std::to_string(i) + ".zip";
      if (::stat(cand.c_str(), &st) != 0) return cand;
    }
    return input + "." + std::to_string(tf_wall_ms()) + ".zip";
  }

  void start_backup_job_worker(std::shared_ptr<BackupJob> job,
                               BackupJobRequest req) {
    const std::string jobs_dir = backup_jobs_path();
    const std::string data_dir = cfg_.data_dir;
    DbSession* sess =
        (req.kind == "compress") ? nullptr : sessions_.get(req.connection_id);
    bk_mkdir_p(jobs_dir);
    auto* w = new uvcpp_work();
    w->init();
    w->queue_work(
        app_.loop(),
        [job, req, jobs_dir, data_dir, sess](uvcpp::uvcpp_work*) {
          auto on_progress = bk_progress_cb(job, jobs_dir);
          auto persist = [&]() { bk_persist(jobs_dir, job); };
          auto prune = [&]() { bk_prune_jobs(jobs_dir, 50); };
          std::vector<std::string> cleanup_paths;
          auto fail_job = [&](const std::string& err) {
            for (size_t i = 0; i < cleanup_paths.size(); ++i)
              bk_remove_path(cleanup_paths[i]);
            job->finish_failed(err);
            persist();
            prune();
          };
          auto cancel_job = [&]() {
            for (size_t i = 0; i < cleanup_paths.size(); ++i)
              bk_remove_path(cleanup_paths[i]);
            job->finish_cancelled("已取消");
            persist();
            prune();
          };
          auto item_add_rel = [&](nlohmann::json& item, const std::string& p,
                                  const char* key) {
            const std::string rel = bk_rel_if_backups(data_dir, p);
            if (!rel.empty()) item[key] = rel;
          };

          // ---------- 压缩 ZIP ----------
          if (req.kind == "compress") {
            cleanup_paths.push_back(req.zip_path);
            struct stat ist;
            uint64_t total_in = 0;
            if (::stat(req.input_path.c_str(), &ist) == 0)
              total_in = static_cast<uint64_t>(ist.st_size);
            {
              TaskProgress p;
              p.percent = total_in > 0 ? 0 : -1;
              p.phase = "compressing";
              p.processed_bytes = 0;
              p.total_bytes = total_in;
              p.message = "正在压缩 " + bk_basename(req.input_path);
              on_progress(p);
            }
            std::shared_ptr<uint64_t> last_save = std::make_shared<uint64_t>(0);
            auto zcb = [&](uint64_t processed, uint64_t total) {
              TaskProgress p;
              p.phase = "compressing";
              p.processed_bytes = processed;
              p.total_bytes = total;
              p.percent = total > 0 ? static_cast<int>(processed * 100 / total) : -1;
              if (p.percent > 99 && processed < total) p.percent = 99;
              p.message = "正在压缩 " + bk_basename(req.input_path);
              job->set_progress(p);
              const uint64_t now = tf_steady_ms();
              if (now - *last_save >= 200) {
                *last_save = now;
                persist();
              }
            };
            ZipWriteResult zr;
            std::string zerr;
            const bool ok = zip_single_file(req.input_path, req.zip_path,
                                            job->control(), zcb, &zr, &zerr);
            if (ok) {
              cleanup_paths.clear();
              nlohmann::json item;
              item["kind"] = "compress";
              item["file"] = bk_basename(req.zip_path);
              item["name"] = bk_basename(req.zip_path);
              item["path"] = req.zip_path;
              item_add_rel(item, req.zip_path, "rel");
              item["bytes"] = zr.output_bytes;
              item["source_file"] = bk_basename(req.input_path);
              item["source_path"] = req.input_path;
              item["source_bytes"] = zr.input_bytes;
              item_add_rel(item, req.input_path, "source_rel");
              nlohmann::json res;
              res["ok"] = true;
              res["kind"] = "compress";
              res["zip_path"] = req.zip_path;
              res["zip_file"] = item["file"];
              res["zip_bytes"] = zr.output_bytes;
              res["source_path"] = req.input_path;
              res["source_bytes"] = zr.input_bytes;
              if (item.contains("rel")) {
                res["zip_rel"] = item["rel"];
                res["rel"] = item["rel"];
              }
              res["file"] = item["file"];
              res["bytes"] = zr.output_bytes;
              nlohmann::json items = nlohmann::json::array();
              items.push_back(item);
              res["items"] = items;
              job->finish_done(res);
              persist();
              prune();
            } else if (zr.cancelled || job->control()->is_cancelled()) {
              cancel_job();
            } else {
              fail_job(zerr.empty() ? (zr.error.empty() ? "压缩失败" : zr.error)
                                    : zerr);
            }
            return;
          }

          if (!sess) {
            fail_job("连接不存在或已断开");
            return;
          }
          const bool want_uvb = (req.kind == "uvb" || req.kind == "both");
          const bool want_native = (req.kind == "native" || req.kind == "both");
          const bool want_sql = (req.kind == "sql");
          if (want_uvb) cleanup_paths.push_back(req.uvb_path);
          if (want_native) cleanup_paths.push_back(req.native_path);
          if (want_sql) cleanup_paths.push_back(req.sql_path);
          nlohmann::json items = nlohmann::json::array();

          // ---------- UVB ----------
          if (!job->control()->checkpoint()) { cancel_job(); return; }
          if (want_uvb) {
            auto meta = make_metadata_provider(req.dbkind, *sess);
            if (!meta) { fail_job("该后端暂不支持元数据浏览"); return; }
            Nb3Writer wr(*sess, *meta);
            Nb3WriteOptions opt;
            opt.include_routines = req.include_routines;
            opt.include_data = req.include_data;
            opt.tables = req.tables;
            opt.control = job->control();
            opt.on_progress = on_progress;
            if (req.do_mask) {
              MaskRuntime rt = req.mask_rt;
              std::string sch = req.schema;
              opt.mask_value = [rt, sch](const std::string& table,
                                         const std::string& column,
                                         const std::string& val) {
                return rt.mask_cell(sch, table, column, val);
              };
            }
            Nb3WriteReport rep;
            std::string err;
            const bool ok = wr.write_schema(req.schema, req.uvb_path, opt,
                                            &rep, &err);
            if (!ok) {
              if (rep.cancelled || job->control()->is_cancelled()) {
                cancel_job();
              } else {
                fail_job(err.empty() ? "UVB 备份失败" : err);
              }
              return;
            }
            if (job->control()->is_cancelled()) { cancel_job(); return; }
            nlohmann::json item;
            item["kind"] = "uvb";
            item["file"] = bk_basename(req.uvb_path);
            item["path"] = req.uvb_path;
            item_add_rel(item, req.uvb_path, "rel");
            item["bytes"] = rep.bytes;
            item["objects"] = rep.objects;
            item["rows"] = rep.rows;
            nlohmann::json warns = nlohmann::json::array();
            for (size_t i = 0; i < rep.warnings.size(); ++i)
              warns.push_back(sanitize_error(rep.warnings[i]));
            item["warnings"] = warns;
            items.push_back(item);
          }

          // ---------- 原生工具 ----------
          if (!job->control()->checkpoint()) { cancel_job(); return; }
          if (want_native) {
            NativeBackupService svc(*sess, req.spec);
            NativeBackupOptions nopt;
            nopt.format = bk_parse_native_format(req.native_format);
            nopt.output = req.native_path;
            nopt.tables = req.tables;
            nopt.with_schema = req.include_schema;
            nopt.with_data = req.include_data;
            nopt.with_routines = req.include_routines;
            nopt.extra_opts = req.extra_opts;
            nopt.dump_tool = req.dump_tool;
            nopt.control = job->control();
            nopt.on_progress = on_progress;
            {
              TaskProgress p;
              p.phase = "preparing";
              p.percent = -1;
              p.tables_total = 0;
              p.message = "正在准备原生备份工具";
              on_progress(p);
            }
            NativeResult r = svc.backup(req.schema, nopt);
            if (!r.ok) {
              if (r.cancelled || job->control()->is_cancelled()) {
                cancel_job();
              } else {
                fail_job(r.error.empty() ? "原生工具备份失败" : r.error);
              }
              return;
            }
            if (job->control()->is_cancelled()) { cancel_job(); return; }
            nlohmann::json item;
            item["kind"] = "native";
            item["file"] = bk_basename(r.output.empty() ? req.native_path : r.output);
            item["path"] = r.output.empty() ? req.native_path : r.output;
            item_add_rel(item, item["path"].get<std::string>(), "rel");
            item["bytes"] = r.bytes;
            item["command"] = sanitize_error(r.command);
            item["stderr"] = sanitize_error(r.stderr_tail);
            items.push_back(item);
          }

          // ---------- SQL 导出 ----------
          if (!job->control()->checkpoint()) { cancel_job(); return; }
          if (want_sql) {
            auto meta = make_metadata_provider(req.dbkind, *sess);
            if (!meta) { fail_job("该后端暂不支持元数据浏览"); return; }
            BackupService bs(*sess, *meta);
            BackupOptions bopt;
            bopt.include_data = req.include_data;
            bopt.include_schema = req.include_schema;
            bopt.max_rows_per_table = req.max_rows_per_table;
            bopt.control = job->control();
            bopt.on_progress = on_progress;
            if (req.do_mask) {
              MaskRuntime rt = req.mask_rt;
              std::string sch = req.schema;
              bopt.mask_value = [rt, sch](const std::string& table,
                                          const std::string& column,
                                          const std::string& val) {
                return rt.mask_cell(sch, table, column, val);
              };
            }
            BackupReport rep;
            std::string err;
            const bool ok = bs.dump_sql(req.schema, req.sql_path, bopt, &rep,
                                        &err);
            if (!ok) {
              if (rep.cancelled || job->control()->is_cancelled()) {
                cancel_job();
              } else {
                fail_job(err.empty() ? "SQL 导出失败" : err);
              }
              return;
            }
            if (job->control()->is_cancelled()) { cancel_job(); return; }
            struct stat st;
            uint64_t bytes = 0;
            if (::stat(req.sql_path.c_str(), &st) == 0)
              bytes = static_cast<uint64_t>(st.st_size);
            nlohmann::json item;
            item["kind"] = "sql";
            item["file"] = bk_basename(req.sql_path);
            item["path"] = req.sql_path;
            item["output_file"] = req.sql_path;
            item_add_rel(item, req.sql_path, "rel");
            item["bytes"] = bytes;
            item["tables"] = rep.tables;
            item["rows"] = rep.total_rows;
            items.push_back(item);
          }

          if (job->control()->is_cancelled()) { cancel_job(); return; }
          cleanup_paths.clear();
          nlohmann::json res;
          res["ok"] = true;
          res["kind"] = req.kind;
          res["items"] = items;
          nlohmann::json files = nlohmann::json::array();
          for (auto it = items.begin(); it != items.end(); ++it)
            if (it->is_object() && it->contains("file"))
              files.push_back((*it)["file"]);
          res["files"] = files;
          if (items.size() == 1 && items[0].is_object()) {
            const nlohmann::json& it = items[0];
            static const char* kCopy[] = {
                "file", "path", "rel", "bytes", "objects", "rows", "tables",
                "output_file", "warnings", "command", "stderr", nullptr};
            for (int i = 0; kCopy[i]; ++i)
              if (it.contains(kCopy[i])) res[kCopy[i]] = it[kCopy[i]];
            if (it.contains("path")) res["output_path"] = it["path"];
          }
          job->finish_done(res);
          persist();
          prune();
        },
        [w](uvcpp::uvcpp_work*, int) { delete w; });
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
      const bool req_masked = json_get_bool(body, "masked", false);
      const std::string req_mask_template = json_get(body, "mask_template");
      if (out_dir.empty()) out_dir = cfg_.data_dir + "/backup-" + schema;
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      const AuthInfo auth = auth_for(req);
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (!resolve_mask_runtime(auth, req_mask_template, req_masked, true,
                                &mask_rt, &mask_tname, &do_mask, &mcode, &merr)) {
        nlohmann::json e;
        e["ok"] = false; e["code"] = mcode; e["error"] = merr;
        resp.status(400).json_str(e.dump()); resp.end(); return;
      }
      run_async(resp, next, [sess, kind, schema, out_dir, mask_rt, do_mask](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        BackupService bs(*sess, *meta);
        BackupOptions opt;
        if (do_mask) {
          MaskRuntime rt = mask_rt;
          std::string sch = schema;
          opt.mask_value = [rt, sch](const std::string& table,
                                     const std::string& column,
                                     const std::string& val) {
            return rt.mask_cell(sch, table, column, val);
          };
        }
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
      const bool req_masked = json_get_bool(body, "masked", false);
      const std::string req_mask_template = json_get(body, "mask_template");
      if (out_file.empty()) out_file = cfg_.data_dir + "/" + schema + ".sql";
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      const AuthInfo auth = auth_for(req);
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (!resolve_mask_runtime(auth, req_mask_template, req_masked, true,
                                &mask_rt, &mask_tname, &do_mask, &mcode, &merr)) {
        nlohmann::json e;
        e["ok"] = false; e["code"] = mcode; e["error"] = merr;
        resp.status(400).json_str(e.dump()); resp.end(); return;
      }
      run_async(resp, next, [sess, kind, schema, out_file, mask_rt, do_mask](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        BackupService bs(*sess, *meta);
        BackupOptions opt;
        if (do_mask) {
          MaskRuntime rt = mask_rt;
          std::string sch = schema;
          opt.mask_value = [rt, sch](const std::string& table,
                                     const std::string& column,
                                     const std::string& val) {
            return rt.mask_cell(sch, table, column, val);
          };
        }
        BackupReport rep; std::string err;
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

    // 整库/整 schema SQL 备份：工作线程直接写到临时文件，再以 chunked send_file
    // 下发给浏览器。避免把数百 MB 的 SQL 放进 JSON 字符串（既慢又可能触发
    // nlohmann::json::dump() 的 UTF-8 / 内存问题）。
    app_.post("/api/backup/sql_stream", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      bool include_data = json_get_bool(body, "include_data", true);
      bool include_schema = json_get_bool(body, "include_schema", true);
      long long max_rows = json_get_num(body, "max_rows_per_table", 0);
      if (max_rows < 0) max_rows = 0;
      if (id.empty() || schema.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id 或 schema\"}");
        resp.end(); return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      if (kind == DbKind::MongoDB || kind == DbKind::Redis) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"该后端暂不支持 SQL 备份\"}");
        resp.end(); return;
      }
      char tmpl[] = "/tmp/uvcat-backup-XXXXXX";
      const int fd = mkstemp(tmpl);
      if (fd < 0) { resp.status(500).json_str("{\"ok\":false,\"error\":\"无法创建临时文件\"}"); resp.end(); return; }
      ::close(fd);
      std::string path = tmpl;
      std::string safe_schema = schema;
      for (char& ch : safe_schema) {
        if (!(std::isalnum((unsigned char)ch) || ch == '_' || ch == '-' || ch == '.')) ch = '_';
      }
      std::string filename = "backup-" + safe_schema + ".sql";
      struct BkJob {
        int status = 200;
        std::string error;
        uint64_t tables = 0;
        uint64_t rows = 0;
        uint64_t bytes = 0;
      };
      auto* job = new BkJob();
      auto* w = new uvcpp_work();
      w->init();
      uvcpp_web_next n = next;
      uvcpp_web_response* rp = &resp;
      w->queue_work(app_.loop(),
        [sess, kind, schema, path, include_data, include_schema, max_rows, job](uvcpp_work*) {
          auto meta = make_metadata_provider(kind, *sess);
          if (!meta) { job->status = 400; job->error = "该后端暂不支持 SQL 备份"; ::unlink(path.c_str()); return; }
          BackupService bs(*sess, *meta);
          BackupOptions opt;
          opt.include_data = include_data;
          opt.include_schema = include_schema;
          opt.max_rows_per_table = static_cast<size_t>(max_rows);
          BackupReport rep;
          std::string err;
          bool ok = bs.dump_sql(schema, path, opt, &rep, &err);
          if (!ok) {
            job->status = 400;
            job->error = err.empty() ? "备份失败" : err;
            ::unlink(path.c_str());
            return;
          }
          struct stat st;
          if (::stat(path.c_str(), &st) == 0) job->bytes = (uint64_t)st.st_size;
          job->tables = rep.tables;
          job->rows = rep.total_rows;
        },
        [rp, n, job, w, filename, path](uvcpp_work*, int) {
          if (!job->error.empty()) {
            rp->status(job->status).json_str(
                "{\"ok\":false,\"error\":\"" + json_escape(job->error) + "\"}");
            rp->end();
            n();
            delete job;
            delete w;
            return;
          }
          rp->set_header("Content-Type", "application/sql; charset=utf-8");
          rp->set_header("Content-Disposition", "attachment; filename=\"" + filename + "\"");
          rp->set_header("X-Uvcat-Tables", std::to_string(job->tables));
          rp->set_header("X-Uvcat-Rows", std::to_string(job->rows));
          rp->set_header("X-Uvcat-Bytes", std::to_string(job->bytes));
          rp->send_file(path, static_cast<int64_t>(-1),
                        [path](int, uint64_t) { ::unlink(path.c_str()); });
          n();
          delete job;
          delete w;
        });
    });

    // ---- 备份文件服务端存储：列表 / 下载 / 删除 / UVB 还原 ----
    app_.get("/api/backup/list", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next) {
      (void)req;
      std::string root = cfg_.data_dir + "/backups";
      std::string cur;
      for (size_t i = 0; i < root.size(); ++i) {
        if (root[i] == '/' && i > 0) ::mkdir(cur.c_str(), 0755);
        cur += root[i];
      }
      ::mkdir(cur.c_str(), 0755);
      struct Item { nlohmann::json j; long long ts; };
      std::vector<Item> vec;
      DIR* d = opendir(root.c_str());
      if (d) {
        struct dirent* e;
        while ((e = readdir(d)) != nullptr) {
          std::string name = e->d_name;
          if (name == "." || name == "..") continue;
          std::string abs = root + "/" + name;
          struct stat st;
          if (::lstat(abs.c_str(), &st) != 0) continue;
          std::string fmt;
          if (S_ISDIR(st.st_mode)) {
            struct stat mst;
            if (::stat((abs + "/manifest.json").c_str(), &mst) == 0) fmt = "dir";
            else continue;
          } else if (S_ISREG(st.st_mode)) {
            std::string low = name;
            for (char& c : low) c = (char)std::tolower((unsigned char)c);
            size_t dot = low.rfind('.');
            std::string ext = dot == std::string::npos ? std::string() : low.substr(dot + 1);
            if (ext == "uvb" || ext == "uvbak") fmt = "uvb";
            else if (ext == "sql" && name.find("__native__") != std::string::npos) fmt = "native";
            else if (ext == "sql") fmt = "sql";
            else fmt = "native";
          } else {
            continue;
          }
          char tbuf[32] = {0};
          time_t tt = st.st_mtime;
          struct tm tmv;
          localtime_r(&tt, &tmv);
          strftime(tbuf, sizeof tbuf, "%Y-%m-%d %H:%M:%S", &tmv);
          nlohmann::json it;
          it["name"] = name;
          it["rel"] = name;
          it["abs"] = abs;
          it["format"] = fmt;
          it["size"] = (long long)st.st_size;
          it["mtime_ms"] = (long long)st.st_mtime * 1000LL;
          it["mtime"] = tbuf;
          vec.push_back(Item{it, (long long)st.st_mtime});
        }
        closedir(d);
      }
      std::sort(vec.begin(), vec.end(), [](const Item& a, const Item& b) { return a.ts > b.ts; });
      nlohmann::json arr = nlohmann::json::array();
      for (auto& it : vec) arr.push_back(it.j);
      nlohmann::json r;
      r["ok"] = true;
      r["dir"] = root;
      r["count"] = arr.size();
      r["items"] = arr;
      resp.json_str(r.dump());
      resp.end();
    });

    app_.post("/api/backup/download", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string rel = json_get(body, "rel");
      if (rel.empty()) rel = json_get(body, "path");
      if (rel.empty() || rel.find('/') != std::string::npos ||
          rel.find("..") != std::string::npos) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"非法备份文件名\"}");
        resp.end(); next(); return;
      }
      std::string abs = cfg_.data_dir + "/backups/" + rel;
      struct stat st;
      if (::stat(abs.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"备份文件不存在\"}");
        resp.end(); next(); return;
      }
      resp.set_header("Content-Type", "application/octet-stream");
      resp.set_header("Content-Disposition", "attachment; filename=\"" + rel + "\"");
      resp.send_file(abs, (int64_t)st.st_size, [](int, uint64_t) {});
      resp.end();
      next();
    });

    app_.post("/api/backup/delete", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string rel = json_get(body, "rel");
      if (rel.empty()) rel = json_get(body, "path");
      if (rel.empty() || rel.find('/') != std::string::npos ||
          rel.find("..") != std::string::npos) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"非法备份文件名\"}");
        resp.end(); return;
      }
      std::string abs = cfg_.data_dir + "/backups/" + rel;
      struct stat st;
      if (::stat(abs.c_str(), &st) != 0) {
        resp.status(404).json_str("{\"ok\":false,\"error\":\"备份文件不存在\"}");
        resp.end(); return;
      }
      bool ok = true;
      if (S_ISDIR(st.st_mode)) {
        // 仅支持删除备份根目录下的目录型备份（manifest.json 存在）
        if (::stat((abs + "/manifest.json").c_str(), &st) != 0) ok = false;
        else {
          std::function<bool(const std::string&)> rm_all =
              [&rm_all](const std::string& p) -> bool {
            struct stat ps;
            if (::lstat(p.c_str(), &ps) != 0) return false;
            if (!S_ISDIR(ps.st_mode)) return ::unlink(p.c_str()) == 0;
            DIR* dd = opendir(p.c_str());
            if (!dd) return false;
            bool good = true;
            struct dirent* de;
            while ((de = readdir(dd)) != nullptr) {
              std::string n = de->d_name;
              if (n == "." || n == "..") continue;
              if (!rm_all(p + "/" + n)) good = false;
            }
            closedir(dd);
            return good && ::rmdir(p.c_str()) == 0;
          };
          ok = rm_all(abs);
        }
      } else {
        ok = (::unlink(abs.c_str()) == 0);
      }
      if (!ok) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"删除备份失败\"}");
        resp.end(); return;
      }
      resp.json_str("{\"ok\":true,\"deleted\":true,\"name\":\"" + json_escape(rel) + "\"}");
      resp.end();
    });

    app_.get("/api/backup/tools", [](uvcpp_web_request& req,
                                     uvcpp_web_response& resp,
                                     uvcpp_web_next) {
      nlohmann::json j;
      j["ok"] = true;
      j["tool_dir"] = NativeBackupService::tool_dir();
      nlohmann::json tools = nlohmann::json::object();
      const char* names[] = {"mysqldump", "mysql", "pg_dump", "pg_restore",
                             "sqlite3", "tsql", "mongodump", "mongorestore",
                             "cp", "expdp", "impdp", "redis-cli"};
      for (const char* n : names)
        tools[n] = NativeBackupService::tool_available(n);
      j["tools"] = tools;
      // ?check=/abs/path1,/abs/path2 —— 校验自定义工具路径是否可执行（供前端「已找到/未找到」）
      const std::string* chk = req.query("check");
      if (chk && !chk->empty()) {
        nlohmann::json checks = nlohmann::json::object();
        std::string cur;
        for (size_t i = 0; i <= chk->size(); ++i) {
          if (i == chk->size() || (*chk)[i] == ',') {
            if (!cur.empty())
              checks[cur] = (access(cur.c_str(), X_OK) == 0);
            cur.clear();
          } else {
            cur.push_back((*chk)[i]);
          }
        }
        j["checks"] = checks;
      }
      resp.json_str(j.dump());
      resp.end();
    });

    app_.post("/api/backup/uvb/restore", [this](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string path = json_get(body, "path");
      std::string rel = json_get(body, "rel");
      std::string target_schema = json_get(body, "target_schema");
      bool dry_run = json_get_bool(body, "dry_run", false);
      bool overwrite = json_get_bool(body, "overwrite", false);
      if (path.empty() && !rel.empty()) path = cfg_.data_dir + "/backups/" + rel;
      if (id.empty() || path.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 connection_id 或 path\"}");
        resp.end(); return;
      }
      if (path.find("..") != std::string::npos) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"非法备份路径\"}");
        resp.end(); return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, path, target_schema, dry_run, overwrite](std::string* out) {
        auto t0 = std::chrono::steady_clock::now();
        Nb3Reader rd;
        Nb3Backup bk;
        std::string err;
        if (!rd.read_metadata(path, &bk, &err)) {
          nlohmann::json e; e["ok"] = false; e["format"] = "uvb";
          e["error"] = "读取 UVB 失败: " + err;
          *out = e.dump(); return true;
        }
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) { *out = kNoMetaJson; return true; }
        const std::string tschema = target_schema.empty() ? bk.schema : target_schema;
        nlohmann::json errors = nlohmann::json::array();
        uint64_t statements = 0, rows = 0, objects = 0;
        auto exec_sql = [&](const std::string& sql) -> bool {
          if (dry_run) { ++statements; return true; }
          ResultSet rs = sess->query(sql);
          if (!rs.ok) {
            errors.push_back(sql.substr(0, 160) + " => " + rs.error);
            return false;
          }
          ++statements;
          return true;
        };
        // 让未限定的 DDL 落到目标 schema（MySQL USE / PostgreSQL search_path）
        if (!dry_run) {
          const std::string be = sess->backend();
          if (be == "mysql" || be == "mariadb") {
            sess->query("USE " + meta->quote_ident(tschema));
          } else if (be == "postgres") {
            sess->query("SET search_path TO " + meta->quote_ident(tschema));
          }
        }
        // 先建表并灌数据，再建索引/触发器；视图/例程/事件最后
        for (const auto& obj : bk.objects) {
          if (obj.type != "Table") continue;
          ++objects;
          if (overwrite && !dry_run) {
            ResultSet dr = sess->query("DROP TABLE IF EXISTS " +
                                       meta->quote_ident(tschema) + "." +
                                       meta->quote_ident(obj.name));
            (void)dr;
          }
          if (!obj.ddl.empty()) exec_sql(obj.ddl);
          if (!obj.data_files.empty()) {
            std::vector<std::string> data_rows;
            std::string derr;
            if (!rd.read_object_data(path, obj, &data_rows, &derr)) {
              errors.push_back(obj.name + " 数据读取失败: " + derr);
            } else if (dry_run) {
              rows += data_rows.size();
              statements += data_rows.size();
            } else {
              std::vector<std::string> inserts;
              std::string terr;
              if (!Nb3Reader::to_inserts(obj, tschema, data_rows, &inserts, &terr)) {
                errors.push_back(obj.name + " 生成 INSERT 失败: " + terr);
              } else {
                for (const auto& ins : inserts) {
                  if (exec_sql(ins)) ++rows;
                }
              }
            }
          }
          for (const auto& d : obj.index_ddl) exec_sql(d);
          for (const auto& d : obj.trigger_ddl) exec_sql(d);
        }
        for (const auto& obj : bk.objects) {
          if (obj.type == "Table" || obj.type == "Index" || obj.type == "Trigger") continue;
          if (obj.ddl.empty()) continue;
          ++objects;
          exec_sql(obj.ddl);
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0).count();
        nlohmann::json r;
        r["ok"] = errors.empty();
        r["format"] = "uvb";
        r["dry_run"] = dry_run;
        r["target_schema"] = tschema;
        r["objects"] = objects;
        r["rows"] = rows;
        r["statements"] = statements;
        r["errors"] = errors;
        r["elapsed_ms"] = (long long)ms;
        if (!errors.empty()) r["error"] = errors[0];
        *out = r.dump();
        return true;
      });
    });

    // ---- `.uvb` 备份读写 ----
    //
    // `.uvbak` / `.uvb` 与 `.nb3` 同构：同一套 tar + gzip + JSON 归档，本工具对外产出的
    // 扩展名是 `.uvbak`（`.uvb` 为历史后缀、`.nb3` 为兼容协议名，均可读取）。
    // `/api/backup/uvb/*` 是正式路由；`/api/backup/nb3/*` 保留为历史别名，
    // 转发到同一处理函数。读取只按内容判断，不校验扩展名（两种都接受）。
    auto uvb_read = [](uvcpp_web_request& req, uvcpp_web_response& resp,
                       uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string path = json_get(body, "path");
      Nb3Reader rd; Nb3Backup bk; std::string err;
      if (!rd.read_metadata(path, &bk, &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"format\":\"uvb\",\"error\":\"" +
            json_escape(err) + "\"}");
        resp.end();
        return;
      }
      std::ostringstream o;
      o << "{\"ok\":true,\"format\":\"uvb\""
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
    };

    auto uvb_data = [](uvcpp_web_request& req, uvcpp_web_response& resp,
                       uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string path = json_get(body, "path");
      std::string name = json_get(body, "name");
      Nb3Reader rd; Nb3Backup bk; std::string err;
      if (!rd.read_metadata(path, &bk, &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"format\":\"uvb\",\"error\":\"" +
            json_escape(err) + "\"}");
        resp.end(); return;
      }
      const Nb3Object* target = nullptr;
      for (const auto& ob : bk.objects) if (ob.name == name) target = &ob;
      if (!target) {
        resp.status(404).json_str(
            "{\"ok\":false,\"format\":\"uvb\",\"error\":\"object not found\"}");
        resp.end(); return;
      }
      std::vector<std::string> rows;
      if (!rd.read_object_data(path, *target, &rows, &err)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"format\":\"uvb\",\"error\":\"" +
            json_escape(err) + "\"}");
        resp.end(); return;
      }
      std::ostringstream o;
      o << "{\"ok\":true,\"format\":\"uvb\",\"name\":\""
        << json_escape(name) << "\",\"fields\":[";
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
    };

    // 生成 `.uvbak`（与 `.uvb` / `.nb3` 同构，可被同类工具读取）。
    auto uvb_write = [this](uvcpp_web_request& req, uvcpp_web_response& resp,
                            uvcpp_web_next next) {
      std::string body(req.body_data(), req.body_size());
      std::string id = json_get(body, "connection_id");
      std::string schema = json_get(body, "schema");
      std::string out_path = json_get(body, "output_path");
      const bool req_masked = json_get_bool(body, "masked", false);
      const std::string req_mask_template = json_get(body, "mask_template");
      // 默认产物落到 `<schema>.uvbak`；显式给出的 output_path 原样使用。
      if (out_path.empty()) out_path = cfg_.data_dir + "/" + schema + ".uvbak";
      bool no_routines = !json_get_bool(body, "include_routines", true);
      bool include_data = json_get_bool(body, "include_data", true);
      auto want_tables = json_get_array(body, "tables");
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str(
            "{\"ok\":false,\"format\":\"uvb\",\"error\":\"unknown connection\"}");
        resp.end(); return;
      }
      const DbKind kind = sessions_.kind_of(id);
      const AuthInfo auth = auth_for(req);
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (!resolve_mask_runtime(auth, req_mask_template, req_masked, true,
                                &mask_rt, &mask_tname, &do_mask, &mcode, &merr)) {
        nlohmann::json e;
        e["ok"] = false; e["format"] = "uvb";
        e["code"] = mcode; e["error"] = merr;
        resp.status(400).json_str(e.dump()); resp.end(); return;
      }
      run_async(resp, next, [sess, kind, schema, out_path, no_routines,
                             include_data, want_tables,
                             mask_rt, do_mask](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          *out = "{\"ok\":false,\"format\":\"uvb\","
                 "\"error\":\"该后端暂不支持元数据浏览\"}";
          return true;
        }
        Nb3Writer w(*sess, *meta);
        Nb3WriteOptions opt;
        opt.include_routines = !no_routines;
        opt.include_data = include_data;
        opt.tables = want_tables;
        if (do_mask) {
          MaskRuntime rt = mask_rt;
          std::string sch = schema;
          opt.mask_value = [rt, sch](const std::string& table,
                                     const std::string& column,
                                     const std::string& val) {
            return rt.mask_cell(sch, table, column, val);
          };
        }
        Nb3WriteReport rep;
        std::string err;
        bool ok = w.write_schema(schema, out_path, opt, &rep, &err);
        std::ostringstream o;
        o << "{\"ok\":" << (ok ? "true" : "false")
          << ",\"format\":\"uvb\""
          << ",\"output_path\":\"" << json_escape(rep.output_path) << "\""
          << ",\"path\":\"" << json_escape(rep.output_path) << "\""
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
    };

    auto uvb_verify = [](uvcpp_web_request& req, uvcpp_web_response& resp,
                         uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      std::string path = json_get(body, "path");
      Nb3Reader rd;
      std::vector<std::string> fails;
      std::string err;
      bool ok = rd.verify_checksums(path, &fails, &err);
      std::ostringstream o;
      o << "{\"ok\":" << (ok ? "true" : "false")
        << ",\"format\":\"uvb\""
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
    };

    // 正式路由 + 历史别名（同一处理函数）。
    for (const char* prefix : {"/api/backup/uvb", "/api/backup/nb3"}) {
      const std::string base(prefix);
      app_.post(base + "/read", uvb_read);
      app_.post(base + "/data", uvb_data);
      app_.post(base + "/write", uvb_write);
      app_.post(base + "/verify", uvb_verify);
    }

    // ---- 备份任务：立即返回 job_id，后台线程执行；状态落盘、可暂停/继续/停止 ----
    auto do_compress = [this](const nlohmann::json& doc,
                              uvcpp_web_response& resp) {
      auto doc_str = [&doc](const char* k, const std::string& def) -> std::string {
        auto it = doc.find(k);
        if (it != doc.end() && it->is_string()) return it->get<std::string>();
        return def;
      };
      const std::string rel = doc_str("rel", "");
      std::string path = doc_str("path", "");
      if (path.empty()) path = doc_str("input_path", "");
      if (path.empty()) path = doc_str("file", "");
      std::string abs;
      if (!rel.empty()) {
        if (rel.find('/') != std::string::npos ||
            rel.find("..") != std::string::npos) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"非法备份文件名\"}");
          resp.end();
          return;
        }
        abs = cfg_.data_dir + "/backups/" + rel;
      } else if (!path.empty()) {
        abs = path;
      } else {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少待压缩文件 path 或 rel\"}");
        resp.end();
        return;
      }
      std::string resolved, perr;
      if (!bk_allowed_input(cfg_.data_dir, abs, &resolved, &perr)) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = "forbidden_path";
        e["error"] = perr;
        resp.status(400).json_str(e.dump(-1, ' ', false,
                                         nlohmann::json::error_handler_t::replace));
        resp.end();
        return;
      }
      const std::string zip_path = bk_unique_zip_path(resolved);
      auto job = backup_job_create("compress");
      const std::string cid = doc_str("connection_id", "");
      std::string cname = doc_str("connection_name", "");
      if (cname.empty()) cname = doc_str("connection", "");
      const std::string schema = doc_str("schema", "");
      job->set_meta(cid, cname, schema, "file");
      job->set_paths(resolved, zip_path);
      job->set_pausable(true);
      TaskProgress init;
      init.phase = "preparing";
      init.percent = 0;
      init.message = "准备压缩 " + bk_basename(resolved);
      job->set_progress(init);
      job->add_log("开始压缩任务: " + bk_basename(resolved));
      BackupJobRequest jr;
      jr.kind = "compress";
      jr.connection_id = cid;
      jr.connection_name = cname;
      jr.schema = schema;
      jr.scope = "file";
      jr.input_path = resolved;
      jr.zip_path = zip_path;
      backup_job_persist(job);
      start_backup_job_worker(job, jr);
      nlohmann::json out;
      out["ok"] = true;
      out["job_id"] = job->id();
      out["state"] = "running";
      out["job"] = job->to_json(true);
      resp.json_str(out.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
      resp.end();
    };

    app_.post("/api/backup/job/start", [this, do_compress](
        uvcpp_web_request& req, uvcpp_web_response& resp, uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (...) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end();
        return;
      }
      if (!doc.is_object()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体必须是 JSON 对象\"}");
        resp.end();
        return;
      }
      auto doc_str = [&doc](const char* k, const std::string& def) -> std::string {
        auto it = doc.find(k);
        if (it != doc.end() && it->is_string()) return it->get<std::string>();
        return def;
      };
      auto doc_bool = [&doc](const char* k, bool def) -> bool {
        auto it = doc.find(k);
        if (it != doc.end() && it->is_boolean()) return it->get<bool>();
        return def;
      };
      auto doc_num = [&doc](const char* k, long long def) -> long long {
        auto it = doc.find(k);
        if (it != doc.end() && it->is_number()) return it->get<long long>();
        return def;
      };

      std::string kind = doc_str("kind", "");
      if (kind == "dump_sql" || kind == "sql_stream") kind = "sql";
      if (kind.empty()) kind = "uvb";
      if (kind == "compress") { do_compress(doc, resp); return; }
      if (kind != "uvb" && kind != "native" && kind != "both" &&
          kind != "sql") {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"kind 必须是 uvb / native / both / sql / compress\"}");
        resp.end();
        return;
      }
      const std::string id = doc_str("connection_id", "");
      std::string schema = doc_str("schema", "");
      if (id.empty() || schema.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 connection_id 或 schema\"}");
        resp.end();
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"unknown connection\"}");
        resp.end();
        return;
      }
      const DbKind dbkind = sessions_.kind_of(id);
      const ConnectionSpec spec = sessions_.spec_of(id);
      const AuthInfo auth = auth_for(req);
      const bool req_masked = doc_bool("masked", false);
      const std::string req_mask_template = doc_str("mask_template", "");
      if (kind != "uvb" && kind != "sql" &&
          (req_masked || !req_mask_template.empty())) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"unsupported\",\"error\":"
            "\"官方工具备份不支持脱敏，请使用 /api/backup/dump_sql 或 /api/backup/uvb/write\"}");
        resp.end();
        return;
      }
      MaskRuntime mask_rt;
      std::string mask_tname, mcode, merr;
      bool do_mask = false;
      if (kind == "uvb" || kind == "sql") {
        if (!resolve_mask_runtime(auth, req_mask_template, req_masked, true,
                                  &mask_rt, &mask_tname, &do_mask, &mcode,
                                  &merr)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = mcode;
          e["error"] = merr;
          resp.status(400).json_str(e.dump());
          resp.end();
          return;
        }
      }
      std::string scope = doc_str("scope", "full");
      if (scope != "full" && scope != "structure" && scope != "tables")
        scope = "full";
      const bool include_data = doc_bool("include_data", scope != "structure");
      const bool include_schema = doc_bool("include_schema", true);
      const bool include_routines = doc_bool("include_routines", true);
      long long max_rows_ll = doc_num("max_rows_per_table", 0);
      if (max_rows_ll < 0) max_rows_ll = 0;
      const size_t max_rows = static_cast<size_t>(max_rows_ll);
      std::vector<std::string> tables;
      auto tit = doc.find("tables");
      if (tit != doc.end() && tit->is_array()) {
        for (auto it = tit->begin(); it != tit->end(); ++it)
          if (it->is_string()) tables.push_back(it->get<std::string>());
      }

      const std::string backups_dir = cfg_.data_dir + "/backups";
      bk_mkdir_p(backups_dir);
      std::string conn_name = spec.name.empty() ? id : spec.name;
      const std::string conn_tok = bk_safe_token(conn_name);
      const std::string schema_tok = bk_safe_token(schema);
      const std::string ts = std::to_string(tf_wall_ms());
      auto first_key = [&doc_str](const std::vector<std::string>& keys,
                                  const std::string& def) -> std::string {
        for (size_t i = 0; i < keys.size(); ++i) {
          const std::string v = doc_str(keys[i].c_str(), "");
          if (!v.empty()) return v;
        }
        return def;
      };
      const std::string native_format = doc_str(
          "native_format", doc_str("format", ""));
      auto native_ext = [&](const std::string& fmt) -> std::string {
        if (fmt == "pg_custom") return "dump";
        if (fmt == "mssql_bak") return "bak";
        if (fmt == "mongo_archive") return "archive";
        if (fmt == "mongo_dir") return "dir";
        if (fmt == "sqlite_file") return "db";
        const std::string be = to_string(dbkind);
        if (be == "postgres") return "sql";
        if (be == "sqlserver") return "bak";
        if (be == "mongodb") return "archive";
        if (be == "sqlite") return "db";
        if (be == "oracle") return "dmp";
        if (be == "redis") return "rdb";
        return "sql";
      };
      const std::string uvb_path = first_key(
          {"output_path", "uvb_path", "uvb_output", "path", "output"},
          backups_dir + "/" + conn_tok + "__" + schema_tok + "__uvb__" + ts +
              ".uvbak");
      const std::string native_path = first_key(
          {"native_output", "native_path", "output", "path"},
          backups_dir + "/" + conn_tok + "__" + schema_tok + "__native__" + ts +
              "." + native_ext(native_format));
      const std::string sql_path = first_key(
          {"output_file", "sql_path", "output_path", "path"},
          backups_dir + "/" + conn_tok + "__" + schema_tok + "__sql__" + ts +
              ".sql");

      auto job = backup_job_create(kind);
      job->set_meta(id, conn_name, schema, scope);
      std::string primary_out = uvb_path;
      if (kind == "native") primary_out = native_path;
      else if (kind == "sql") primary_out = sql_path;
      job->set_paths("", primary_out);
      job->set_pausable(true);
      TaskProgress init;
      init.phase = "preparing";
      init.percent = 0;
      init.message = "任务已创建，等待工作线程";
      job->set_progress(init);
      job->add_log("创建备份任务: kind=" + kind + " schema=" + schema);

      BackupJobRequest jr;
      jr.kind = kind;
      jr.dbkind = dbkind;
      jr.spec = spec;
      jr.connection_id = id;
      jr.connection_name = conn_name;
      jr.schema = schema;
      jr.scope = scope;
      jr.include_data = include_data;
      jr.include_schema = include_schema;
      jr.include_routines = include_routines;
      jr.max_rows_per_table = max_rows;
      jr.tables = tables;
      jr.uvb_path = uvb_path;
      jr.native_path = native_path;
      jr.sql_path = sql_path;
      jr.extra_opts = doc_str("extra_opts", doc_str("args", ""));
      jr.dump_tool = doc_str("dump_tool", "");
      jr.native_format = native_format;
      jr.do_mask = do_mask;
      jr.mask_rt = mask_rt;
      backup_job_persist(job);
      start_backup_job_worker(job, jr);

      nlohmann::json out;
      out["ok"] = true;
      out["job_id"] = job->id();
      out["state"] = "running";
      out["job"] = job->to_json(true);
      resp.json_str(out.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    app_.get("/api/backup/jobs", [this](uvcpp_web_request&,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next) {
      nlohmann::json arr = backup_jobs_list_json(false);
      nlohmann::json out;
      out["ok"] = true;
      out["count"] = arr.size();
      out["jobs"] = arr;
      resp.json_str(out.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    app_.get("/api/backup/job", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next) {
      std::string id = qparam(req, "id");
      if (id.empty()) id = qparam(req, "job_id");
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 id\"}");
        resp.end();
        return;
      }
      auto job = backup_job_lookup(id);
      if (!job) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"未知的 job_id\"}");
        resp.end();
        return;
      }
      nlohmann::json j = job->to_json(true);
      nlohmann::json out = j;
      out["ok"] = true;
      out["job"] = j;
      resp.json_str(out.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
      resp.end();
    });

    auto job_action = [this](uvcpp_web_request& req,
                             uvcpp_web_response& resp,
                             const std::string& action) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (...) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end();
        return;
      }
      std::string id;
      if (doc.is_object()) {
        if (doc.contains("id") && doc["id"].is_string())
          id = doc["id"].get<std::string>();
        else if (doc.contains("job_id") && doc["job_id"].is_string())
          id = doc["job_id"].get<std::string>();
      }
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 id 或 job_id\"}");
        resp.end();
        return;
      }
      auto job = backup_job_lookup(id);
      if (!job) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"未知的 job_id\"}");
        resp.end();
        return;
      }
      bool already = false;
      if (job->is_finished()) already = true;
      if (!already) {
        if (action == "pause") {
          bool not_pausable = false;
          const bool ok = job->request_pause(&already, &not_pausable);
          if (!ok && not_pausable) {
            nlohmann::json out;
            out["ok"] = false;
            out["code"] = "not_pausable";
            out["error"] = "该任务不支持暂停";
            out["job_id"] = id;
            out["job"] = job->to_json(true);
            resp.status(400).json_str(out.dump(-1, ' ', false,
                nlohmann::json::error_handler_t::replace));
            resp.end();
            return;
          }
        } else if (action == "resume") {
          job->request_resume(&already);
        } else if (action == "stop") {
          job->request_cancel(&already);
          // 给 worker 一小段时间完成清理并落盘 cancelled
          for (int i = 0; i < 25 && !job->is_finished(); ++i)
            ::usleep(20000);
        }
      }
      backup_job_persist(job);
      nlohmann::json j = job->to_json(true);
      const std::string state = tf_str(j, "state", "");
      if (already && (state == "done" || state == "failed" ||
                      state == "cancelled")) {
        nlohmann::json out;
        out["ok"] = true;
        out["job_id"] = id;
        out["state"] = state;
        out["already_finished"] = true;
        out["job"] = j;
        resp.json_str(out.dump(-1, ' ', false,
                               nlohmann::json::error_handler_t::replace));
        resp.end();
        return;
      }
      nlohmann::json out;
      out["ok"] = true;
      out["job_id"] = id;
      out["state"] = state;
      out["already_finished"] = false;
      out["cancel_requested"] = tf_bool(j, "cancel_requested", false);
      out["job"] = j;
      resp.json_str(out.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
      resp.end();
    };
    app_.post("/api/backup/job/pause", [this, job_action](
        uvcpp_web_request& req, uvcpp_web_response& resp, uvcpp_web_next) {
      job_action(req, resp, "pause");
    });
    app_.post("/api/backup/job/resume", [this, job_action](
        uvcpp_web_request& req, uvcpp_web_response& resp, uvcpp_web_next) {
      job_action(req, resp, "resume");
    });
    app_.post("/api/backup/job/stop", [this, job_action](
        uvcpp_web_request& req, uvcpp_web_response& resp, uvcpp_web_next) {
      job_action(req, resp, "stop");
    });

    app_.post("/api/backup/compress", [this, do_compress](
        uvcpp_web_request& req, uvcpp_web_response& resp, uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try { doc = nlohmann::json::parse(body); }
      catch (...) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end();
        return;
      }
      if (!doc.is_object()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体必须是 JSON 对象\"}");
        resp.end();
        return;
      }
      do_compress(doc, resp);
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
    //
    // `disk_path` 非空 = 请求体已经落盘（流式收体时不再整包留在内存），
    // 空 = 用 `q.text` 内联文本。`cleanup_path` 非空时工作线程结束后删除它。
    auto dispatch = [this, fail](uvcpp_web_response& resp, const ImportRequest& q,
                                 bool is_csv, const std::string& disk_path,
                                 const std::string& username) {
      // 先登记任务：参数校验失败也要能通过 status 查到（state=failed），
      // 客户端轮询 `import_id` 时不会拿到 404。
      const std::string import_id =
          q.import_id.empty() ? import_jobs_.create()
                              : import_jobs_.createNamed(q.import_id)->id();
      auto job = import_jobs_.get(import_id);
      auto bad = [&](const std::string& msg) {
        job->fail(msg);
        std::string body = "{\"ok\":false,\"import_id\":\"" +
                           json_escape(import_id) + "\",\"error\":\"" +
                           json_escape(msg) + "\"}";
        if (!disk_path.empty()) ::unlink(disk_path.c_str());
        resp.status(400).json_str(body);
        resp.end();
      };
      if (q.connection_id.empty()) { bad("缺少 connection_id"); return; }
      if (q.text.empty() && q.file.empty() && disk_path.empty()) {
        bad(is_csv ? "缺少 csv（或 file）" : "缺少 sql（或 file）");
        return;
      }
      if (is_csv && (q.schema.empty() || q.table.empty())) {
        bad("缺少 schema 或 table");
        return;
      }
      std::string file_err;
      if (!q.file.empty() && !validate_import_file(q.file, &file_err)) {
        bad(file_err);
        return;
      }
      auto* sess = sessions_.get(q.connection_id);
      if (!sess) {
        import_jobs_.erase(import_id);  // 连任务都没有：不留 404 之后的记录
        std::string body = "{\"ok\":false,\"import_id\":\"" +
                           json_escape(import_id) +
                           "\",\"error\":\"unknown connection\"}";
        if (!disk_path.empty()) ::unlink(disk_path.c_str());
        resp.status(400).json_str(body);
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(q.connection_id);
      const std::string conn_name = sessions_.saved_name_of(q.connection_id);

      // 两种模式：
      //
      //   - **同步（默认）**：沿用既有契约，响应里带 rows / skipped / errors
      //     等完整结果。适合中小文件；大文件在框架 idle 超时（默认 60 s）内
      //     导不完就会被关连接。
      //   - **异步（`async:true`）**：立刻回 `{ok:true, accepted:true,
      //     import_id}`，导入在工作线程里继续跑，客户端轮询
      //     `GET /api/import/status?id=`。300 MB 级导入必须用这个 ——
      //     长挂响应会撞上 idle 超时，这也正是 `import_id` 存在的理由。
      const bool async_mode = q.async;
      if (async_mode) {
        std::string accepted =
            "{\"ok\":true,\"accepted\":true,\"import_id\":\"" +
            json_escape(import_id) + "\"}";
        resp.json_str(accepted);
        resp.end();
      } else {
        resp.begin_chunked("application/json; charset=utf-8");
      }
      auto* rp = &resp;
      auto result = std::make_shared<std::string>();
      auto* w = new uvcpp_work();
      w->init();
      // 导入在后台继续；同步模式把最终 JSON 写回响应，异步模式只进 ImportJob。
      std::string cleanup = disk_path.empty() ? std::string() : disk_path;
      QueryHistory* hist = &history_;
      w->queue_work(
          app_.loop(),
          [sess, kind, q, is_csv, hist, conn_name, job, cleanup,
           disk_path, result, import_id, username](uvcpp_work*) {
            auto meta = make_metadata_provider(kind, *sess);
            ImportReport rep;
            if (!meta) {
              rep.error = "该后端暂不支持导入（需要表结构与参数化插入）";
            } else if (!has_cap(sess->capabilities(), DbCapability::Sql)) {
              rep.error = "该后端不支持 SQL 导入";
            } else {
              ImportService svc(*sess, *meta);
              ImportOptions opt = q.opt;
              const std::string conn_id = q.connection_id;
              const std::string conn_kind = sess->backend();
              const std::string db_name = sess->database_name();
              // SQL 导入逐条记录历史（CSV 导入不经过这里，也不记录）。
              opt.on_statement = [hist, conn_id, conn_name, conn_kind,
                                  db_name, username](const StatementOutcome& so) {
                QueryHistoryEntry he;
                he.ts = QueryHistory::now_iso8601_ms();
                he.username = username;
                he.connection_id = conn_id;
                he.connection_name = conn_name;
                he.connection_kind = conn_kind;
                he.database = db_name;
                he.sql = so.sql;
                he.elapsed_ms = so.elapsed_ms;
                he.ok = so.ok;
                if (!so.ok) {
                  he.error = sanitize_error(so.error);
                  he.error_code = "failed";
                }
                he.rows = 0;
                he.source = "import";
                hist->record(std::move(he));
              };
              const std::string path = !disk_path.empty() ? disk_path : q.file;
              if (!path.empty()) {
                if (is_csv) {
                  rep = svc.import_csv_file(q.schema, q.table, path, opt, job.get());
                } else {
                  rep = svc.import_sql_file(path, opt, job.get());
                }
              } else {
                rep = is_csv ? svc.import_csv(q.schema, q.table, q.text, opt, job.get())
                             : svc.import_sql(q.text, opt, job.get());
              }
            }
            job->finish(rep);
            *result = import_report_json_with_id(rep, import_id);
            if (!cleanup.empty()) ::unlink(cleanup.c_str());
          },
          [w, rp, result, async_mode](uvcpp_work*, int) {
            if (!async_mode) {
              rp->write_chunk(*result);
              rp->end();
            }
            delete w;
          });
    };

    auto on_oversize = [this, fail](uvcpp_web_response& resp, bool is_csv) {
      fail(resp, 413,
           std::string("请求体超过 max_body（") +
               std::to_string(cfg_.max_body) +
               " 字节），请改用 file 参数让服务端按块读文件，或分片导入：把 " +
               (is_csv ? "CSV 按行" : "脚本按语句") +
               "拆成多个请求，每次不超过 max_rows " + (is_csv ? "行" : "条语句"));
    };

    auto register_one = [this, dispatch, fail, on_oversize](const char* path,
                                                      bool is_csv) {
      app_.post_stream(
          path,
          [this, dispatch, fail, on_oversize, is_csv](uvcpp_web_request& req,
                                                      uvcpp_web_response& resp,
                                                      uvcpp_web_next) {
            // text/plain：body 直接是脚本文本，连接/库表等参数放查询串。
            // `text/plain` 请求的 body 不可能同时是 JSON 与脚本文本，所以按
            // Content-Type 二选一；其余 Content-Type 一律按 JSON 解析。
            const bool plain = req.content_type().rfind("text/plain", 0) == 0;
            const AuthInfo import_auth = auth_for(req);
            const std::string import_user = import_auth.username;
            uvcpp_web_stream* s = req.stream();
            if (!s) {  // 理论上不会走到；兜底按普通请求体处理
              std::string raw(req.body_data(), req.body_size());
              ImportRequest q = parse_import_request(raw, is_csv ? "csv" : "sql");
              if (!q.error.empty()) {
                resp.status(400).json_str(
                    "{\"ok\":false,\"error\":\"" + json_escape(q.error) + "\"}");
                resp.end();
                return;
              }
              dispatch(resp, q, is_csv, std::string(), import_user);
              return;
            }
            // 流式收体：超过 max_body 的请求不再累积，直接回可读的 JSON。
            // **大文件走 `file` 参数**（服务端按块读，body 只是兜底）。
            //
            // body 一边收一边落盘（`/tmp/uvcat-import-*.csv|.sql`），导入器
            // 再从盘上按块读 —— 整包请求体不会在内存里留第二份。
            const size_t limit = cfg_.max_body;
            auto received_total = std::make_shared<size_t>(0);
            auto over = std::make_shared<bool>(false);
            auto tmp = std::make_shared<ImportTempFile>();
            {
              std::string terr;
              if (!tmp->open(is_csv ? ".csv" : ".sql", &terr)) {
                fail(resp, 500, terr);
                return;
              }
            }
            auto write_failed = std::make_shared<bool>(false);
            s->on_data([tmp, over, limit, received_total, write_failed](
                           const char* d, size_t n) -> bool {
              if (*over || *write_failed) return true;
              if (limit > 0 && *received_total + n > limit) {
                *over = true;
                tmp->remove();
                return true;
              }
              *received_total += n;
              if (!tmp->write(d, n)) *write_failed = true;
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
              if (const std::string* v = req.query("file")) doc["file"] = *v;
              if (const std::string* v = req.query("import_id")) doc["import_id"] = *v;
              auto b = [&](const char* n) -> nlohmann::json {
                const std::string* v = req.query(n);
                return (v && (*v == "1" || *v == "true"));
              };
              for (const char* n : {"has_header", "null_as_empty", "dry_run",
                                    "stop_on_error", "strict"}) {
                if (req.query(n)) doc[n] = b(n);
              }
              for (const char* n : {"commit_batch", "max_rows", "batch_rows",
                                    "chunk_bytes"}) {
                if (const std::string* v = req.query(n)) {
                  try { doc[n] = std::stoll(*v); } catch (...) {}
                }
              }
              return doc.dump();
            };
            s->on_end([this, dispatch, fail, on_oversize, tmp, over, write_failed,
                       &resp, is_csv, plain, plain_params, import_user]() {
              if (*over) {
                on_oversize(resp, is_csv);
                return;
              }
              if (*write_failed) {
                fail(resp, 500, "写入导入临时文件失败");
                return;
              }
              tmp->close();
              ImportRequest q;
              if (plain) {
                nlohmann::json doc = nlohmann::json::parse(plain_params());
                q = parse_import_request(doc.dump(), is_csv ? "csv" : "sql");
                if (!q.error.empty()) {
                  resp.status(400).json_str(
                      "{\"ok\":false,\"error\":\"" + json_escape(q.error) +
                      "\"}");
                  resp.end();
                  return;
                }
                if (q.file.empty()) {
                  // 文本在盘上，导入器按块读 —— 不读回内存。
                  dispatch(resp, q, is_csv, tmp->release(), import_user);
                  return;
                }
                dispatch(resp, q, is_csv, std::string(), import_user);
                return;
              } else {
                // JSON 请求体必须整份解析（nlohmann 没有流式解析）。
                std::string body;
                {
                  std::FILE* f = std::fopen(tmp->path().c_str(), "rb");
                  if (f) {
                    char buf[64 * 1024];
                    size_t n;
                    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
                      body.append(buf, n);
                    std::fclose(f);
                  }
                }
                q = parse_import_request(body, is_csv ? "csv" : "sql");
              }
              if (!q.error.empty()) {
                resp.status(400).json_str(
                    "{\"ok\":false,\"error\":\"" + json_escape(q.error) +
                    "\"}");
                resp.end();
                return;
              }
              dispatch(resp, q, is_csv, std::string(), import_user);
            });
          });
    };

    register_one("/api/import/csv", true);
    register_one("/api/import/sql", false);

    // POST /api/import/json
    //   {"connection_id":"c1","schema":"uvcat_test","table":"t",
    //    "data":[{"id":1,"name":"a"}, ...],   // 也可 data 为 JSON 文本字符串
    //    "file":"/path/to.json",              // 或服务端文件（数组 / NDJSON）
    //    "columns":["id","name"],             // 可选：显式列顺序/子集
    //    "dry_run":false,"batch_rows":1000,"max_rows":100000,
    //    "chunk_bytes":1048576,"strict":false,"async":false,"import_id":"..."}
    //
    // JSON 导入：对象数组或 NDJSON/连续对象流，按块扫描、批量参数化写入。
    // 值映射：null→NULL，字符串原样，数字原文，布尔→"1"/"0"，对象/数组→紧凑
    // JSON 文本。响应/进度/取消与 CSV / SQL 导入一致。
    app_.post("/api/import/json", [this, fail](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next) {
      std::string raw(req.body_data(), req.body_size());
      nlohmann::ordered_json doc;
      try {
        doc = nlohmann::ordered_json::parse(raw);
      } catch (const std::exception& e) {
        fail(resp, 400, std::string("请求体不是合法 JSON: ") + e.what());
        return;
      }
      if (!doc.is_object()) {
        fail(resp, 400, "请求体必须是 JSON 对象");
        return;
      }
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string()) ? it->get<std::string>()
                                                    : std::string();
      };
      auto bool_of = [&doc](const char* key, bool fallback, bool* ok) -> bool {
        auto it = doc.find(key);
        if (it == doc.end()) return fallback;
        if (!it->is_boolean()) { *ok = false; return fallback; }
        return it->get<bool>();
      };
      auto int_of = [&doc](const char* key, long long fallback,
                           bool* ok) -> long long {
        auto it = doc.find(key);
        if (it == doc.end()) return fallback;
        if (it->is_number_integer()) return it->get<long long>();
        if (it->is_number_unsigned()) {
          return static_cast<long long>(it->get<unsigned long long>());
        }
        *ok = false;
        return fallback;
      };
      bool ok = true;
      ImportRequest q;
      q.connection_id = str_of("connection_id");
      q.schema = str_of("schema");
      q.table = str_of("table");
      q.file = str_of("file");
      q.import_id = str_of("import_id");
      std::string text_field = str_of("data");
      auto dfield = doc.find("data");
      if (dfield != doc.end()) {
        if (dfield->is_string()) {
          q.text = dfield->get<std::string>();
        } else {
          q.text = dfield->dump();
        }
      } else if (doc.find("json") != doc.end()) {
        auto jf = doc.find("json");
        q.text = jf->is_string() ? jf->get<std::string>() : jf->dump();
      }
      (void)text_field;
      q.opt.dry_run = bool_of("dry_run", false, &ok);
      q.opt.strict = bool_of("strict", false, &ok);
      q.async = bool_of("async", false, &ok);
      q.opt.stop_on_error = bool_of("stop_on_error", true, &ok);
      long long iv = int_of("batch_rows", 1000, &ok);
      if (iv < 0) ok = false;
      q.opt.batch_rows = static_cast<size_t>(iv < 0 ? 0 : iv);
      iv = int_of("commit_batch", 500, &ok);
      if (iv < 0) ok = false;
      q.opt.commit_batch = static_cast<size_t>(iv < 0 ? 0 : iv);
      iv = int_of("chunk_bytes", 1024 * 1024, &ok);
      if (iv <= 0) ok = false;
      q.opt.chunk_bytes = static_cast<size_t>(iv <= 0 ? 1024 * 1024 : iv);
      iv = int_of("max_rows", 100000, &ok);
      if (iv < 0) ok = false;
      q.opt.max_rows = static_cast<size_t>(iv < 0 ? 0 : iv);
      if (!ok) { fail(resp, 400, "dry_run/strict/async 必须是布尔值，batch_rows/chunk_bytes/max_rows 必须是非负整数"); return; }
      auto cit = doc.find("columns");
      if (cit != doc.end()) {
        if (!cit->is_array()) { fail(resp, 400, "columns 必须是字符串数组"); return; }
        std::set<std::string> seen;
        for (const auto& v : *cit) {
          if (!v.is_string() || v.get<std::string>().empty()) {
            fail(resp, 400, "columns 必须是非空字符串数组");
            return;
          }
          const std::string cn = v.get<std::string>();
          if (!seen.insert(cn).second) {
            fail(resp, 400, "columns 里有重复列: " + cn);
            return;
          }
          q.columns.push_back(cn);
        }
      }
      if (q.connection_id.empty()) { fail(resp, 400, "缺少 connection_id"); return; }
      if (q.schema.empty() || q.table.empty()) { fail(resp, 400, "缺少 schema 或 table"); return; }
      if (q.text.empty() && q.file.empty()) {
        fail(resp, 400, "缺少 data（或 file）");
        return;
      }
      if (!q.text.empty() && !q.file.empty()) {
        fail(resp, 400, "data 与 file 只能二选一");
        return;
      }
      std::string file_err;
      if (!q.file.empty() && !validate_import_file(q.file, &file_err)) {
        fail(resp, 400, file_err);
        return;
      }
      auto* sess = sessions_.get(q.connection_id);
      if (!sess) {
        fail(resp, 400, "unknown connection");
        return;
      }
      const DbKind kind = sessions_.kind_of(q.connection_id);
      const std::string import_id =
          q.import_id.empty() ? import_jobs_.create()
                              : import_jobs_.createNamed(q.import_id)->id();
      auto job = import_jobs_.get(import_id);
      const bool async_mode = q.async;
      if (async_mode) {
        resp.json_str("{\"ok\":true,\"accepted\":true,\"import_id\":\"" +
                      json_escape(import_id) + "\"}");
        resp.end();
      } else {
        resp.begin_chunked("application/json; charset=utf-8");
      }
      auto* rp = &resp;
      auto result = std::make_shared<std::string>();
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [sess, kind, q, job, result, import_id](uvcpp_work*) {
            auto meta = make_metadata_provider(kind, *sess);
            ImportReport rep;
            if (!meta) {
              rep.error = "该后端暂不支持导入（需要表结构与参数化插入）";
            } else if (!has_cap(sess->capabilities(), DbCapability::Sql)) {
              rep.error = "该后端不支持 SQL 导入";
            } else {
              ImportService svc(*sess, *meta);
              if (!q.file.empty()) {
                rep = svc.import_json_file(q.schema, q.table, q.file, q.columns,
                                           q.opt, job.get());
              } else {
                rep = svc.import_json(q.schema, q.table, q.text, q.columns,
                                      q.opt, job.get());
              }
            }
            job->finish(rep);
            *result = import_report_json_with_id(rep, import_id);
          },
          [w, rp, result, async_mode](uvcpp_work*, int) {
            if (!async_mode) {
              rp->write_chunk(*result);
              rp->end();
            }
            delete w;
          });
    });

    // 把请求体解析为 TXT / XML 导入参数（与 JSON 导入同风格）
    auto parse_tabular_import = [&](const std::string& raw, bool is_txt,
                                    ImportRequest* q) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(raw);
      } catch (const std::exception& e) {
        q->error = std::string("请求体不是合法 JSON: ") + e.what();
        return;
      }
      if (!doc.is_object()) { q->error = "请求体必须是 JSON 对象"; return; }
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string()) ? it->get<std::string>()
                                                    : std::string();
      };
      auto bool_of = [&doc](const char* key, bool fallback, bool* ok) {
        auto it = doc.find(key);
        if (it == doc.end()) return fallback;
        if (!it->is_boolean()) { *ok = false; return fallback; }
        return it->get<bool>();
      };
      auto int_of = [&doc](const char* key, long long fallback, bool* ok) {
        auto it = doc.find(key);
        if (it == doc.end()) return fallback;
        if (it->is_number_integer()) return it->get<long long>();
        if (it->is_number_unsigned())
          return static_cast<long long>(it->get<unsigned long long>());
        *ok = false;
        return fallback;
      };
      bool ok = true;
      q->connection_id = str_of("connection_id");
      q->schema = str_of("schema");
      q->table = str_of("table");
      q->file = str_of("file");
      auto dit = doc.find("data");
      auto tit = doc.find(is_txt ? "text" : "xml");
      if (dit != doc.end()) {
        if (!dit->is_string()) { q->error = "data 必须是字符串"; return; }
        q->text = dit->get<std::string>();
      } else if (tit != doc.end()) {
        if (!tit->is_string()) { q->error = std::string(is_txt ? "text" : "xml") + " 必须是字符串"; return; }
        q->text = tit->get<std::string>();
      }
      q->opt.has_header = bool_of("has_header", true, &ok);
      q->opt.null_as_empty = bool_of("null_as_empty", false, &ok);
      q->opt.dry_run = bool_of("dry_run", false, &ok);
      q->opt.strict = bool_of("strict", false, &ok);
      long long iv = int_of("batch_rows", 1000, &ok);
      if (iv < 0) ok = false;
      q->opt.batch_rows = static_cast<size_t>(iv < 0 ? 0 : iv);
      iv = int_of("max_rows", 100000, &ok);
      if (iv < 0) ok = false;
      q->opt.max_rows = static_cast<size_t>(iv < 0 ? 0 : iv);
      if (!ok) { q->error = "布尔/整数参数类型非法"; return; }
      if (is_txt) {
        std::string ds = str_of("delimiter");
        if (ds.empty()) ds = "\t";
        if (ds == "\\t") ds = "\t";
        if (ds.size() != 1 || ds[0] == '\\r' || ds[0] == '\\n' ||
            ds[0] == '"' || ds[0] == '\\0') {
          q->error = "delimiter 必须是单个字符（不能是引号/换行）";
          return;
        }
        q->opt.csv_delimiter = ds[0];
      } else {
        auto cit = doc.find("columns");
        if (cit != doc.end()) {
          if (!cit->is_array()) { q->error = "columns 必须是字符串数组"; return; }
          std::set<std::string> seen;
          for (const auto& v : *cit) {
            if (!v.is_string() || v.get<std::string>().empty()) {
              q->error = "columns 必须是非空字符串数组"; return;
            }
            const std::string cn = v.get<std::string>();
            if (!seen.insert(cn).second) {
              q->error = "columns 里有重复列: " + cn; return;
            }
            q->columns.push_back(cn);
          }
        }
      }
    };

    auto register_text_import = [this, fail, &parse_tabular_import](
                                    const char* path, bool is_txt) {
      app_.post(path, [this, fail, is_txt, &parse_tabular_import](
                          uvcpp_web_request& req, uvcpp_web_response& resp,
                          uvcpp_web_next next) {
        ImportRequest q;
        parse_tabular_import(std::string(req.body_data(), req.body_size()),
                             is_txt, &q);
        if (!q.error.empty()) { fail(resp, 400, q.error); return; }
        if (q.connection_id.empty()) { fail(resp, 400, "缺少 connection_id"); return; }
        if (q.schema.empty() || q.table.empty()) {
          fail(resp, 400, "缺少 schema 或 table"); return;
        }
        if (q.text.empty() && q.file.empty()) {
          fail(resp, 400, is_txt ? "缺少 data/text（或 file）"
                                 : "缺少 data/xml（或 file）");
          return;
        }
        if (!q.file.empty()) {
          std::string ferr;
          if (!validate_import_file(q.file, &ferr)) { fail(resp, 400, ferr); return; }
        }
        auto* sess = sessions_.get(q.connection_id);
        if (!sess) { fail(resp, 400, "unknown connection"); return; }
        const DbKind kind = sessions_.kind_of(q.connection_id);
        if (!has_cap(sess->capabilities(), DbCapability::Sql) ||
            !has_cap(sess->capabilities(), DbCapability::Tables)) {
          nlohmann::json e;
          e["ok"] = false;
          e["code"] = "unsupported";
          e["error"] = "该后端不支持 " + std::string(is_txt ? "TXT" : "XML") +
                       " 导入（需要 SQL 表）";
          resp.status(400).json_str(e.dump());
          resp.end();
          return;
        }
        run_async(resp, next, [sess, kind, q, is_txt](std::string* out) {
          auto meta = make_metadata_provider(kind, *sess);
          ImportReport rep;
          if (!meta) {
            rep.error = "该后端暂不支持导入（需要表结构）";
          } else {
            ImportService svc(*sess, *meta);
            if (is_txt) {
              if (!q.file.empty())
                rep = svc.import_csv_file(q.schema, q.table, q.file, q.opt, nullptr);
              else
                rep = svc.import_csv(q.schema, q.table, q.text, q.opt, nullptr);
            } else {
              if (!q.file.empty())
                rep = svc.import_xml_file(q.schema, q.table, q.file, q.columns,
                                          q.opt, nullptr);
              else
                rep = svc.import_xml(q.schema, q.table, q.text, q.columns,
                                     q.opt, nullptr);
            }
          }
          *out = import_report_json(rep);
          return true;
        });
      });
    };
    register_text_import("/api/import/txt", true);
    register_text_import("/api/import/xml", false);

    // POST /api/import/dbf：dBase III DBF 文件导入
    //   {"connection_id":"c1","schema":"uvcat_test","table":"t",
    //    "data_base64":"...",      // 或 "file":"/path/to.dbf"
    //    "dry_run":false,"strict":false,"max_rows":100000,"batch_rows":1000}
    app_.post("/api/import/dbf", [this, fail](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next next) {
      std::string raw(req.body_data(), req.body_size());
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(raw);
      } catch (const std::exception& e) {
        fail(resp, 400, std::string("请求体不是合法 JSON: ") + e.what());
        return;
      }
      if (!doc.is_object()) { fail(resp, 400, "请求体必须是 JSON 对象"); return; }
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };
      auto bool_of = [&doc](const char* key, bool fallback, bool* ok) {
        auto it = doc.find(key);
        if (it == doc.end()) return fallback;
        if (!it->is_boolean()) { *ok = false; return fallback; }
        return it->get<bool>();
      };
      auto int_of = [&doc](const char* key, long long fallback, bool* ok) {
        auto it = doc.find(key);
        if (it == doc.end()) return fallback;
        if (it->is_number_integer()) return it->get<long long>();
        if (it->is_number_unsigned())
          return static_cast<long long>(it->get<unsigned long long>());
        *ok = false;
        return fallback;
      };
      const std::string cid = str_of("connection_id");
      const std::string schema = str_of("schema");
      const std::string table = str_of("table");
      const std::string file = str_of("file");
      const std::string b64 = str_of("data_base64");
      if (cid.empty()) { fail(resp, 400, "缺少 connection_id"); return; }
      if (schema.empty() || table.empty()) { fail(resp, 400, "缺少 schema 或 table"); return; }
      if (b64.empty() && file.empty()) {
        fail(resp, 400, "缺少 data_base64 或 file"); return;
      }
      std::string bytes;
      if (!b64.empty()) {
        std::string derr;
        if (!base64_decode(b64, &bytes, &derr)) {
          fail(resp, 400, "data_base64 无效: " + derr); return;
        }
      } else {
        std::string ferr;
        if (!validate_import_file(file, &ferr)) { fail(resp, 400, ferr); return; }
        std::ifstream in(file, std::ios::binary);
        if (!in) { fail(resp, 400, "无法打开文件: " + file); return; }
        std::ostringstream ss;
        ss << in.rdbuf();
        bytes = ss.str();
      }
      bool ok = true;
      ImportOptions io;
      io.dry_run = bool_of("dry_run", false, &ok);
      io.strict = bool_of("strict", false, &ok);
      long long iv = int_of("batch_rows", 1000, &ok);
      if (iv < 0) ok = false;
      io.batch_rows = static_cast<size_t>(iv < 0 ? 0 : iv);
      iv = int_of("max_rows", 100000, &ok);
      if (iv < 0) ok = false;
      io.max_rows = static_cast<size_t>(iv < 0 ? 0 : iv);
      if (!ok) { fail(resp, 400, "dry_run/strict 必须布尔，batch_rows/max_rows 必须非负整数"); return; }
      auto* sess = sessions_.get(cid);
      if (!sess) { fail(resp, 400, "unknown connection"); return; }
      const DbKind kind = sessions_.kind_of(cid);
      if (!has_cap(sess->capabilities(), DbCapability::Sql) ||
          !has_cap(sess->capabilities(), DbCapability::Tables)) {
        nlohmann::json e;
        e["ok"] = false;
        e["code"] = "unsupported";
        e["error"] = "该后端不支持 DBF 导入（需要 SQL 表）";
        resp.status(400).json_str(e.dump());
        resp.end();
        return;
      }
      run_async(resp, next, [sess, kind, schema, table, bytes, io](
                                std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        ImportReport rep;
        if (!meta) {
          rep.error = "该后端暂不支持导入（需要表结构）";
        } else {
          ImportService svc(*sess, *meta);
          rep = svc.import_dbf(schema, table, bytes, io, nullptr);
        }
        *out = import_report_json(rep);
        return true;
      });
    });

    // 进度查询：GET /api/import/status?id=impN
    app_.get("/api/import/status", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next) {
      std::string id = qparam(req, "id");
      if (id.empty()) id = qparam(req, "import_id");
      if (id.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 id\"}");
        resp.end();
        return;
      }
      auto job = import_jobs_.get(id);
      if (!job) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"未知的 import_id\"}");
        resp.end();
        return;
      }
      ImportJob::Snapshot sn = job->snapshot();
      std::ostringstream o;
      o << "{\"ok\":true,\"import_id\":\"" << json_escape(sn.id) << "\""
        << ",\"state\":\"" << json_escape(sn.state) << "\""
        << ",\"rows_read\":" << sn.rows_read
        << ",\"rows_written\":" << sn.rows_written
        << ",\"bytes_read\":" << sn.bytes_read
        << ",\"total_bytes\":" << sn.total_bytes
        << ",\"elapsed_ms\":" << sn.elapsed_ms
        << ",\"skipped\":" << sn.skipped
        << ",\"cancel_requested\":" << (sn.cancel_requested ? "true" : "false")
        << ",\"errors\":[";
      for (size_t i = 0; i < sn.errors.size(); ++i) {
        if (i) o << ',';
        o << "{\"line\":" << sn.errors[i].line
          << ",\"line_no\":" << sn.errors[i].line
          << ",\"reason\":\"" << json_escape(sanitize_error(sn.errors[i].reason))
          << "\"}";
      }
      o << "]";
      if (!sn.error.empty())
        o << ",\"error\":\"" << json_escape(sanitize_error(sn.error)) << '"';
      o << "}";
      resp.json_str(o.str());
      resp.end();
    });

    // 取消：POST /api/import/cancel {"id":"impN"}
    app_.post("/api/import/cancel", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next) {
      std::string body(req.body_data(), req.body_size());
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(body);
      } catch (...) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"请求体不是合法 JSON\"}");
        resp.end();
        return;
      }
      std::string id;
      if (doc.is_object()) {
        auto it = doc.find("id");
        if (it == doc.end()) it = doc.find("import_id");
        if (it != doc.end() && it->is_string()) id = it->get<std::string>();
      }
      if (id.empty()) {
        resp.status(400).json_str("{\"ok\":false,\"error\":\"缺少 id\"}");
        resp.end();
        return;
      }
      auto job = import_jobs_.get(id);
      if (!job) {
        resp.status(404).json_str(
            "{\"ok\":false,\"error\":\"未知的 import_id\"}");
        resp.end();
        return;
      }
      job->request_cancel();
      ImportJob::Snapshot sn = job->snapshot();
      std::ostringstream o;
      o << "{\"ok\":true,\"import_id\":\"" << json_escape(sn.id) << "\""
        << ",\"state\":\"" << json_escape(sn.state) << "\""
        << ",\"cancel_requested\":true}";
      resp.json_str(o.str());
      resp.end();
    });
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

    // POST /api/cell/blob
    //   {"connection_id":"c1","sql":"SELECT cover FROM t WHERE id=?",
    //    "params":["1"],"row":0,"column":"cover",   // column 可为列名或 0 基下标
    //    "format":"json"|"raw"|"hex","filename":"cover.png","max_bytes":10485760}
    //
    // 取查询结果里某一格的**原始二进制**：json 回 base64 + 元数据；raw 直接回
    // application/octet-stream（可带 Content-Disposition 文件名）；hex 回十六进制
    // 文本。NULL 单元格在 json 里 is_null=true，raw/hex 回 400 code:"null"。
    app_.post("/api/cell/blob", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };
      const std::string id = str_of("connection_id");
      const std::string sql = str_of("sql");
      if (id.empty()) { bad400("缺少 connection_id"); return; }
      if (sql.empty()) { bad400("缺少 sql"); return; }
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      if (!has_cap(sess->capabilities(), DbCapability::Sql)) {
        resp.status(400).json_str(
            "{\"ok\":false,\"code\":\"unsupported\","
            "\"error\":\"该后端不支持二进制单元格下载（需要 SQL 查询结果）\"}");
        resp.end();
        return;
      }
      std::vector<std::string> params;
      auto pit = doc.find("params");
      if (pit != doc.end()) {
        if (!pit->is_array()) { bad400("params 必须是字符串数组"); return; }
        for (const auto& v : *pit) {
          if (!v.is_string()) { bad400("params 必须是字符串数组"); return; }
          params.push_back(v.get<std::string>());
        }
      }
      long long row = 0;
      auto rit = doc.find("row");
      if (rit != doc.end()) {
        if (rit->is_number_integer()) row = rit->get<long long>();
        else if (rit->is_number_unsigned())
          row = static_cast<long long>(rit->get<unsigned long long>());
        else { bad400("row 必须是整数"); return; }
      }
      if (row < 0) { bad400("row 不能为负数"); return; }
      std::string col_name;
      long long col_idx = -1;
      auto cit = doc.find("column");
      if (cit == doc.end()) { bad400("缺少 column"); return; }
      if (cit->is_string()) {
        col_name = cit->get<std::string>();
        if (col_name.empty()) { bad400("column 不能为空"); return; }
      } else if (cit->is_number_integer()) {
        col_idx = cit->get<long long>();
        if (col_idx < 0) { bad400("column 下标不能为负数"); return; }
      } else if (cit->is_number_unsigned()) {
        col_idx = static_cast<long long>(cit->get<unsigned long long>());
      } else {
        bad400("column 必须是列名或 0 基下标");
        return;
      }
      std::string format = str_of("format");
      if (format.empty()) format = "json";
      if (format != "json" && format != "raw" && format != "hex") {
        bad400("format 只支持 json / raw / hex");
        return;
      }
      std::string filename = str_of("filename");
      long long max_bytes = 10485760;
      auto mit = doc.find("max_bytes");
      if (mit != doc.end()) {
        if (mit->is_number_integer()) max_bytes = mit->get<long long>();
        else if (mit->is_number_unsigned())
          max_bytes = static_cast<long long>(mit->get<unsigned long long>());
        else { bad400("max_bytes 必须是整数"); return; }
        if (max_bytes < 0) { bad400("max_bytes 不能为负数"); return; }
      }

      struct FetchResult {
        bool ok = false;
        int status = 400;
        std::string code;
        std::string error;
        bool is_null = false;
        std::string bytes;
        std::string column_name;
        long long column_index = -1;
        uint64_t row = 0;
      };
      auto fr = std::make_shared<FetchResult>();
      auto* rp = &resp;
      uvcpp_web_next n = next;
      auto* w = new uvcpp_work();
      w->init();
      w->queue_work(
          app_.loop(),
          [sess, sql, params, row, col_name, col_idx, max_bytes, fr](
              uvcpp_work*) {
            ResultSet rs = sess->query(sql, params);
            if (!rs.ok) {
              fr->status = 400;
              fr->code = "query_failed";
              fr->error = sanitize_error(rs.error);
              return;
            }
            if (static_cast<uint64_t>(row) >= rs.rows.size()) {
              fr->status = 404;
              fr->code = "row_out_of_range";
              fr->error = "row=" + std::to_string(row) + " 超出结果行数 " +
                          std::to_string(rs.rows.size());
              return;
            }
            size_t ci = 0;
            if (!col_name.empty()) {
              bool found = false;
              for (size_t i = 0; i < rs.columns.size(); ++i) {
                if (rs.columns[i].name == col_name) {
                  ci = i;
                  found = true;
                  break;
                }
              }
              if (!found) {
                std::string want = col_name;
                for (char& ch : want) {
                  if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
                }
                for (size_t i = 0; i < rs.columns.size(); ++i) {
                  std::string have = rs.columns[i].name;
                  for (char& ch : have) {
                    if (ch >= 'A' && ch <= 'Z')
                      ch = static_cast<char>(ch - 'A' + 'a');
                  }
                  if (have == want) { ci = i; found = true; break; }
                }
              }
              if (!found) {
                fr->status = 404;
                fr->code = "column_not_found";
                fr->error = "列不存在: " + col_name;
                return;
              }
            } else {
              if (static_cast<size_t>(col_idx) >= rs.columns.size()) {
                fr->status = 404;
                fr->code = "column_not_found";
                fr->error = "column=" + std::to_string(col_idx) +
                            " 超出列数 " + std::to_string(rs.columns.size());
                return;
              }
              ci = static_cast<size_t>(col_idx);
            }
            const std::string& cellv =
                ci < rs.rows[static_cast<size_t>(row)].size()
                    ? rs.rows[static_cast<size_t>(row)][ci]
                    : std::string();
            fr->column_name = rs.columns[ci].name;
            fr->column_index = static_cast<long long>(ci);
            fr->row = static_cast<uint64_t>(row);
            if (cellv == "\\N") {
              fr->is_null = true;
              fr->ok = true;
              return;
            }
            if (max_bytes > 0 &&
                cellv.size() > static_cast<size_t>(max_bytes)) {
              fr->status = 413;
              fr->code = "too_large";
              fr->error = "单元格大小 " + std::to_string(cellv.size()) +
                          " 字节超过 max_bytes=" +
                          std::to_string(max_bytes);
              return;
            }
            fr->bytes = cellv;
            fr->ok = true;
          },
          [w, fr, rp, n, format, filename](uvcpp_work*, int) {
            if (!fr->ok) {
              nlohmann::json e;
              e["ok"] = false;
              if (!fr->code.empty()) e["code"] = fr->code;
              e["error"] = fr->error;
              rp->status(fr->status).json_str(e.dump());
              rp->end();
              n();
              delete w;
              return;
            }
            if (format == "raw") {
              if (fr->is_null) {
                nlohmann::json e;
                e["ok"] = false;
                e["code"] = "null";
                e["error"] = "单元格为 NULL";
                rp->status(400).json_str(e.dump());
                rp->end();
                n();
                delete w;
                return;
              }
              std::string fn = filename;
              if (fn.empty()) fn = "cell.bin";
              std::string safe;
              for (char c : fn) {
                if (c == '\r' || c == '\n' || c == '"' || c == '\\') continue;
                safe.push_back(c);
              }
              if (safe.empty()) safe = "cell.bin";
              rp->set_header("Content-Type", "application/octet-stream");
              rp->set_header("Content-Disposition",
                             "attachment; filename=\"" + safe + "\"");
              rp->set_header("X-Uvcat-Cell-Size",
                             std::to_string(fr->bytes.size()));
              rp->binary(fr->bytes.data(), fr->bytes.size(),
                         "application/octet-stream");
              rp->end();
            } else if (format == "hex") {
              if (fr->is_null) {
                nlohmann::json e;
                e["ok"] = false;
                e["code"] = "null";
                e["error"] = "单元格为 NULL";
                rp->status(400).json_str(e.dump());
                rp->end();
              } else {
                rp->set_header("Content-Type", "text/plain; charset=utf-8");
                rp->text(hex_encode(fr->bytes));
                rp->end();
              }
            } else {
              nlohmann::json r;
              r["ok"] = true;
              r["row"] = fr->row;
              r["column"] = fr->column_name;
              r["column_index"] = fr->column_index;
              r["is_null"] = fr->is_null;
              r["size"] = fr->is_null ? 0 : fr->bytes.size();
              r["base64"] = fr->is_null ? std::string() : base64_encode(fr->bytes);
              rp->json_str(r.dump());
              rp->end();
            }
            n();
            delete w;
          });
    });

    // POST /api/edit/blob
    //   {"connection_id":"c1","schema":"s","table":"t","column":"cover",
    //    "key_columns":["id"],"key_values":["42"],
    //    "value_base64":"iVBORw0K...","is_null":false,"force":false,
    //    "preview":false}
    //
    // 写/清空一个二进制单元格：按定位键参数化 WHERE，二进制值用各后端原生
    // 字面量（MySQL/SQLite X'..'、PG decode、SQL Server CONVERT、Oracle HEXTORAW）。
    app_.post("/api/edit/blob", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad400 = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto str_of = [&doc](const char* key) -> std::string {
        auto it = doc.find(key);
        return (it != doc.end() && it->is_string())
                   ? it->get<std::string>() : std::string();
      };
      BlobUpdateOptions opt;
      const std::string id = str_of("connection_id");
      opt.schema = str_of("schema");
      opt.table = str_of("table");
      opt.column = str_of("column");
      if (id.empty()) { bad400("缺少 connection_id"); return; }
      if (opt.schema.empty() || opt.table.empty() || opt.column.empty()) {
        bad400("缺少 schema / table / column");
        return;
      }
      auto* sess = sessions_.get(id);
      if (!sess) { bad400("unknown connection"); return; }
      auto kct = doc.find("key_columns");
      auto kvt = doc.find("key_values");
      if (kct != doc.end()) {
        if (!kct->is_array()) { bad400("key_columns 必须是字符串数组"); return; }
        for (const auto& v : *kct) {
          if (!v.is_string()) { bad400("key_columns 必须是字符串数组"); return; }
          opt.key_columns.push_back(v.get<std::string>());
        }
      }
      if (kvt != doc.end()) {
        if (!kvt->is_array()) { bad400("key_values 必须是字符串数组"); return; }
        for (const auto& v : *kvt) {
          if (!v.is_string()) { bad400("key_values 必须是字符串数组"); return; }
          opt.key_values.push_back(v.get<std::string>());
        }
      }
      auto bool_of = [&doc, &bad400](const char* key, bool* ok) -> bool {
        auto it = doc.find(key);
        if (it == doc.end()) return false;
        if (!it->is_boolean()) { *ok = false; return false; }
        return it->get<bool>();
      };
      bool ok = true;
      opt.is_null = bool_of("is_null", &ok);
      if (!ok) { bad400("is_null 必须是布尔值"); return; }
      opt.force = bool_of("force", &ok);
      if (!ok) { bad400("force 必须是布尔值"); return; }
      opt.preview = bool_of("preview", &ok);
      if (!ok) { bad400("preview 必须是布尔值"); return; }
      if (!opt.is_null) {
        auto vbt = doc.find("value_base64");
        if (vbt == doc.end() || !vbt->is_string()) {
          bad400("缺少 value_base64（或传 is_null:true 清空）");
          return;
        }
        std::string derr;
        if (!base64_decode(vbt->get<std::string>(), &opt.bytes, &derr)) {
          bad400("value_base64 无效: " + derr);
          return;
        }
      }
      const DbKind kind = sessions_.kind_of(id);
      const std::string blob_db = str_of("database");
      run_async(resp, next, [sess, kind, opt, blob_db](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        if (!meta) {
          nlohmann::json r;
          r["ok"] = false;
          r["code"] = "unsupported";
          r["error"] = "该后端暂不支持二进制单元格";
          *out = r.dump();
          return true;
        }
        meta->set_database(blob_db);
        BlobUpdateResult br = update_blob_cell(kind, *sess, *meta, opt);
        nlohmann::json r;
        r["ok"] = br.ok;
        r["affected"] = br.affected;
        r["sql"] = br.sql;
        if (!br.ok) r["error"] = sanitize_error(br.error);
        *out = r.dump();
        return true;
      });
    });
  }

  /// 改表（ALTER 设计器）：POST /api/alter/table 与 /api/alter/table/preview
  ///
  /// 两者共用 `TableAlterer::build`：preview 只生成 SQL 数组给人核对，真正
  /// 执行走 `apply`（一个事务内完成；SQLite 重建走临表 + 数据搬迁）。
  /// 请求体：
  ///   { connection_id, schema, table,
  ///     plan: { add_columns:[{name,type,nullable,default}],
  ///             drop_columns:[], modify_columns:[{name,type,nullable,default}],
  ///             add_indexes:[{name,columns,unique}], drop_indexes:[],
  ///             rebuild:false } }
  ///
  /// 方言差异由 `alter.cpp` 显式处理；不支持的动作回
  /// `{ok:false, code:"UNSUPPORTED", error:"<后端名>: 原因"}`，不生成会失败的 SQL。
  void register_alter_routes() {
    auto add = [this](const char* path, bool preview) {
      app_.post(path, [this, preview](uvcpp_web_request& req,
                                      uvcpp_web_response& resp,
                                      uvcpp_web_next next) {
        std::string body(req.body_data(), req.body_size());
        std::string id = json_get(body, "connection_id");
        auto* sess = sessions_.get(id);
        if (!sess) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"unknown connection\"}");
          resp.end();
          return;
        }
        const DbKind kind = sessions_.kind_of(id);
        // Redis / MongoDB 没有 SQL 表结构：按能力位判定，直接回 UNSUPPORTED。
        // （MariaDB 与 MySQL 同为 SQL 表结构后端，方言统一走
        //  alter_dialect_from_backend，它认 "mariadb"。）
        const DbCapability caps = sess->capabilities();
        AlterDialect dialect;
        const bool sql_tables = has_cap(caps, DbCapability::Sql) &&
                                has_cap(caps, DbCapability::Tables);
        if (!sql_tables ||
            !alter_dialect_from_backend(to_string(kind), &dialect)) {
          resp.json_str(std::string("{\"ok\":false,\"code\":\"UNSUPPORTED\","
                                    "\"backend\":\"") +
                        json_escape(to_string(kind)) +
                        "\",\"error\":\"" + json_escape(to_string(kind)) +
                        " 不支持 SQL 表结构变更\"}");
          resp.end();
          return;
        }
        AlterPlan plan;
        std::string perr;
        if (!parse_alter_plan(body, &plan, &perr)) {
          resp.status(400).json_str(
              std::string("{\"ok\":false,\"code\":\"invalid_plan\","
                          "\"error\":\"") + json_escape(perr) + "\"}");
          resp.end();
          return;
        }
        std::string tbl = json_get(body, "table");
        std::string schema = json_get(body, "schema");
        std::string database = json_get(body, "database");
        run_async(resp, next, [this, id, sess, kind, dialect, plan, tbl,
                               schema, database, preview](std::string* out) {
          auto meta = make_metadata_provider(kind, *sess);
          if (!meta) { *out = kNoMetaJson; return true; }
          meta->set_database(database);
          TableAlterer al(*sess, *meta, dialect);
          AlterResult r = preview ? al.build(schema, tbl, plan)
                                  : al.apply(schema, tbl, plan);
          if (r.connection_unusable) {            // ODBC 驱动在事务内 DDL 失败后会把连接留在「有事务」的状态，
            // 之后的 begin 全部报嵌套。会话本身不能再用，丢掉它让客户端
            // 重连，别把坏连接继续交给下一个请求。
            sessions_.drop(id);
            std::fprintf(stderr,
                         "uvcat: alter 失败后丢弃连接 %s（%s 事务状态不可恢复）\n",
                         id.c_str(), r.dialect_name.c_str());
            r.warnings.push_back(
                "连接已因失败的 DDL 关闭，请重新连接后再操作");
          }
          *out = alter_result_json(r, preview);
          return true;
        });
      });
    };
    add("/api/alter/table/preview", true);
    add("/api/alter/table", false);
  }

  /// SQL 自动补全：POST /api/complete
  ///   { connection_id, schema, sql, cursor?, limit? }
  /// 返回 { ok, context, prefix, qualifier, truncated, items:[{text,kind,detail}] }。
  void register_complete_routes() {
    app_.post("/api/complete", [this](uvcpp_web_request& req,
                                      uvcpp_web_response& resp,
                                      uvcpp_web_next next) {
      nlohmann::json doc;
      try {
        doc = nlohmann::json::parse(std::string(req.body_data(),
                                                req.body_size()));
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
      auto bad = [&resp](const std::string& msg) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}");
        resp.end();
      };
      auto sit = doc.find("connection_id");
      if (sit == doc.end() || !sit->is_string() || sit->get<std::string>().empty()) {
        bad("缺少 connection_id");
        return;
      }
      const std::string id = sit->get<std::string>();
      auto* sess = sessions_.get(id);
      if (!sess) { bad("unknown connection"); return; }
      CompleteOptions opt;
      auto sch = doc.find("schema");
      if (sch != doc.end()) {
        if (!sch->is_string()) { bad("schema 必须是字符串"); return; }
        opt.schema = sch->get<std::string>();
      }
      auto sq = doc.find("sql");
      if (sq != doc.end()) {
        if (!sq->is_string()) { bad("sql 必须是字符串"); return; }
        opt.sql = sq->get<std::string>();
      }
      auto cur = doc.find("cursor");
      if (cur != doc.end()) {
        if (cur->is_number_integer()) opt.cursor = cur->get<int>();
        else if (cur->is_number_unsigned()) {
          const unsigned long long u = cur->get<unsigned long long>();
          if (u > 100000000ULL) { bad("cursor 超出范围"); return; }
          opt.cursor = static_cast<int>(u);
        } else { bad("cursor 必须是整数"); return; }
        if (opt.cursor < -1 || opt.cursor > static_cast<int>(opt.sql.size())) {
          bad("cursor 超出 SQL 长度范围");
          return;
        }
      }
      auto lim = doc.find("limit");
      if (lim != doc.end()) {
        if (lim->is_number_integer()) opt.limit = lim->get<int>();
        else if (lim->is_number_unsigned())
          opt.limit = static_cast<int>(lim->get<unsigned long long>());
        else { bad("limit 必须是整数"); return; }
        if (opt.limit < 0) { bad("limit 不能为负数"); return; }
      }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, opt](std::string* out) {
        auto meta = make_metadata_provider(kind, *sess);
        nlohmann::json j;
        if (!meta) {
          j["ok"] = false;
          j["code"] = "UNSUPPORTED";
          j["error"] = sess->backend() + " 不支持 SQL 自动补全";
          *out = j.dump();
          return true;
        }
        CompleteResult cr;
        if (!complete_sql(*meta, opt, &cr)) {
          j["ok"] = false;
          j["code"] = "invalid_request";
          j["error"] = sanitize_error(cr.error);
          *out = j.dump();
          return true;
        }
        j["ok"] = true;
        j["context"] = cr.context;
        j["prefix"] = cr.prefix;
        j["qualifier"] = cr.qualifier;
        j["truncated"] = cr.truncated;
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& it : cr.items) {
          nlohmann::json x;
          x["text"] = it.text;
          x["kind"] = it.kind;
          x["detail"] = it.detail;
          arr.push_back(x);
        }
        j["items"] = arr;
        *out = j.dump();
        return true;
      });
    });
  }

  /// 对象定义编辑：POST /api/alter/{view,routine,trigger,event}
  ///
  /// 请求体都是 { connection_id, schema, name, ..., preview? }；
  /// 返回 { ok, object, schema, name, sql:[...], preview, code?, error? }。
  /// 具体方言 SQL 生成与执行见 `src/db/alter_object.cpp`。
  void register_alter_object_routes() {
    const char* paths[] = {"/api/alter/view", "/api/alter/routine",
                           "/api/alter/trigger", "/api/alter/event"};
    const char* objects[] = {"view", "routine", "trigger", "event"};
    for (size_t idx = 0; idx < 4; ++idx) {
      const std::string path = paths[idx];
      const std::string obj = objects[idx];
      app_.post(path.c_str(), [this, obj](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
        nlohmann::json doc;
        try {
          doc = nlohmann::json::parse(std::string(req.body_data(),
                                                  req.body_size()));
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
        auto str_of = [&doc](const char* key) -> std::string {
          auto it = doc.find(key);
          return (it != doc.end() && it->is_string())
                     ? it->get<std::string>() : std::string();
        };
        const std::string id = str_of("connection_id");
        if (id.empty()) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"缺少 connection_id\"}");
          resp.end();
          return;
        }
        auto* sess = sessions_.get(id);
        if (!sess) {
          resp.status(400).json_str(
              "{\"ok\":false,\"error\":\"unknown connection\"}");
          resp.end();
          return;
        }
        const DbKind kind = sessions_.kind_of(id);
        bool preview = false;
        auto pv = doc.find("preview");
        if (pv != doc.end() && pv->is_boolean()) preview = pv->get<bool>();
        const std::string schema = str_of("schema");
        const std::string name = str_of("name");
        run_async(resp, next, [sess, kind, obj, schema, name, doc, preview](
                                  std::string* out) {
          auto meta = make_metadata_provider(kind, *sess);
          AlterObjectResult res;
          res.object = obj;
          res.schema = schema;
          res.name = name;
          if (!meta) {
            res.ok = false;
            res.code = "UNSUPPORTED";
            res.unsupported = true;
            res.error = sess->backend() + " 不支持对象定义编辑";
          } else {
            ObjectAlterer oa(*sess, *meta);
            auto s = [&doc](const char* key) -> std::string {
              auto it = doc.find(key);
              return (it != doc.end() && it->is_string())
                         ? it->get<std::string>() : std::string();
            };
            if (obj == "view") {
              AlterViewOptions o;
              o.schema = schema;
              o.name = name;
              o.select_sql = s("select");
              if (o.select_sql.empty()) o.select_sql = s("select_sql");
              o.preview = preview;
              res = oa.alter_view(o);
            } else if (obj == "routine") {
              AlterRoutineOptions o;
              o.schema = schema;
              o.name = name;
              o.routine_type = s("type");
              o.definition = s("definition");
              o.params = s("params");
              o.returns = s("returns");
              o.body = s("body");
              o.characteristics = s("characteristics");
              o.preview = preview;
              res = oa.alter_routine(o);
            } else if (obj == "trigger") {
              AlterTriggerOptions o;
              o.schema = schema;
              o.name = name;
              o.action = s("action");
              o.definition = s("definition");
              o.timing = s("timing");
              o.event = s("event");
              o.table = s("table");
              o.statement = s("statement");
              o.preview = preview;
              res = oa.alter_trigger(o);
            } else {
              AlterEventOptions o;
              o.schema = schema;
              o.name = name;
              o.action = s("action");
              o.definition = s("definition");
              o.schedule = s("schedule");
              o.body = s("body");
              auto cit = doc.find("comment");
              if (cit != doc.end() && cit->is_string()) {
                o.has_comment = true;
                o.comment = cit->get<std::string>();
              }
              auto eit = doc.find("enabled");
              if (eit != doc.end() && eit->is_boolean()) {
                o.has_enabled = true;
                o.enabled = eit->get<bool>();
              }
              o.preview = preview;
              res = oa.alter_event(o);
            }
          }
          nlohmann::json j;
          j["ok"] = res.ok;
          j["object"] = res.object;
          j["schema"] = res.schema;
          j["name"] = res.name;
          j["sql"] = res.sql;
          j["preview"] = preview;
          if (!res.ok) {
            if (!res.code.empty()) j["code"] = res.code;
            j["error"] = sanitize_error(res.error);
          }
          *out = j.dump();
          return true;
        });
      });
    }
  }

  /// 把 `plan` 对象解析成 AlterPlan。用 nlohmann/json，列名/类型可能带中文。
  static bool parse_alter_plan(const std::string& body, AlterPlan* plan,
                               std::string* err) {
    nlohmann::json doc;
    try {
      doc = nlohmann::json::parse(body);
    } catch (const std::exception& e) {
      *err = std::string("请求体不是合法 JSON: ") + e.what();
      return false;
    }
    if (!doc.is_object()) { *err = "请求体必须是 JSON 对象"; return false; }
    auto pit = doc.find("plan");
    if (pit == doc.end() || !pit->is_object()) {
      *err = "缺少 plan 对象";
      return false;
    }
    const nlohmann::json& p = *pit;
    auto str_array = [](const nlohmann::json& j) {
      std::vector<std::string> v;
      if (j.is_array())
        for (const auto& x : j)
          if (x.is_string()) v.push_back(x.get<std::string>());
      return v;
    };
    auto opt_bool = [](const nlohmann::json& obj, const char* key, bool fb) {
      auto it = obj.find(key);
      return (it != obj.end() && it->is_boolean()) ? it->get<bool>() : fb;
    };
    auto opt_str = [](const nlohmann::json& obj, const char* key) {
      auto it = obj.find(key);
      return (it != obj.end() && it->is_string()) ? it->get<std::string>()
                                                  : std::string();
    };
    auto has = [](const nlohmann::json& obj, const char* key) {
      return obj.find(key) != obj.end();
    };

    auto ait = p.find("add_columns");
    if (ait != p.end() && ait->is_array()) {
      for (const auto& x : *ait) {
        if (!x.is_object()) { *err = "add_columns 的项必须是对象"; return false; }
        AlterAddColumn c;
        c.name = opt_str(x, "name");
        c.type = opt_str(x, "type");
        c.nullable = opt_bool(x, "nullable", true);
        c.auto_increment = opt_bool(x, "auto_increment", false);
        auto dit = x.find("default");
        if (dit != x.end()) {
          if (dit->is_string()) {
            c.has_default = true;
            c.default_value = dit->get<std::string>();
          } else if (dit->is_number() || dit->is_boolean()) {
            c.has_default = true;
            c.default_value = dit->dump();
          } else if (!dit->is_null()) {
            *err = "add_columns." + c.name + ".default 必须是字符串/数字/布尔";
            return false;
          }
          // 显式 null 视为「没有默认值」：拼成 DEFAULT '' 会在数值列上
          // 直接失败（MySQL: Invalid default value），不如按未指定处理。
        }
        plan->add_columns.push_back(c);
      }
    }
    auto dit = p.find("drop_columns");
    if (dit != p.end()) {
      if (!dit->is_array()) { *err = "drop_columns 必须是数组"; return false; }
      plan->drop_columns = str_array(*dit);
    }
    auto mit = p.find("modify_columns");
    if (mit != p.end() && mit->is_array()) {
      for (const auto& x : *mit) {
        if (!x.is_object()) { *err = "modify_columns 的项必须是对象"; return false; }
        AlterModifyColumn c;
        c.name = opt_str(x, "name");
        c.type = opt_str(x, "type");
        if (has(x, "nullable")) {
          c.has_nullable = true;
          c.nullable = opt_bool(x, "nullable", true);
        }
        auto d = x.find("default");
        if (d != x.end()) {
          if (d->is_string()) {
            c.has_default = true;
            c.default_value = d->get<std::string>();
          } else if (d->is_number() || d->is_boolean()) {
            c.has_default = true;
            c.default_value = d->dump();
          }
          // 显式 null 视为「没有默认值」，见 add_columns 的同名说明。
        }
        plan->modify_columns.push_back(c);
      }
    }
    auto iit = p.find("add_indexes");
    if (iit != p.end() && iit->is_array()) {
      for (const auto& x : *iit) {
        if (!x.is_object()) { *err = "add_indexes 的项必须是对象"; return false; }
        AlterAddIndex ix;
        ix.name = opt_str(x, "name");
        ix.unique = opt_bool(x, "unique", false);
        auto cit = x.find("columns");
        if (cit != x.end()) ix.columns = str_array(*cit);
        plan->add_indexes.push_back(ix);
      }
    }
    auto xit = p.find("drop_indexes");
    if (xit != p.end()) {
      if (!xit->is_array()) { *err = "drop_indexes 必须是数组"; return false; }
      plan->drop_indexes = str_array(*xit);
    }
    auto str_list = [&](const nlohmann::json& obj, const char* key,
                        const std::string& path,
                        std::vector<std::string>* out) -> bool {
      auto it = obj.find(key);
      if (it == obj.end()) return true;
      if (!it->is_array()) { *err = path + "." + key + " 必须是字符串数组"; return false; }
      for (const auto& v : *it) {
        if (!v.is_string()) {
          *err = path + "." + key + " 必须是字符串数组";
          return false;
        }
        out->push_back(v.get<std::string>());
      }
      return true;
    };
    auto fkit = p.find("add_foreign_keys");
    if (fkit != p.end()) {
      if (!fkit->is_array()) { *err = "add_foreign_keys 必须是数组"; return false; }
      size_t i = 0;
      for (const auto& x : *fkit) {
        const std::string w = "add_foreign_keys[" + std::to_string(i++) + "]";
        if (!x.is_object()) { *err = w + " 必须是对象"; return false; }
        AlterAddForeignKey fk;
        fk.name = opt_str(x, "name");
        fk.ref_schema = opt_str(x, "ref_schema");
        fk.ref_table = opt_str(x, "ref_table");
        fk.on_update = opt_str(x, "on_update");
        fk.on_delete = opt_str(x, "on_delete");
        if (!str_list(x, "columns", w, &fk.columns)) return false;
        if (!str_list(x, "ref_columns", w, &fk.ref_columns)) return false;
        plan->add_foreign_keys.push_back(std::move(fk));
      }
    }
    auto dfkit = p.find("drop_foreign_keys");
    if (dfkit != p.end()) {
      if (!dfkit->is_array()) { *err = "drop_foreign_keys 必须是数组"; return false; }
      for (const auto& v : *dfkit) {
        if (!v.is_string()) { *err = "drop_foreign_keys 必须是字符串数组"; return false; }
        plan->drop_foreign_keys.push_back(v.get<std::string>());
      }
    }
    auto acit = p.find("add_constraints");
    if (acit != p.end()) {
      if (!acit->is_array()) { *err = "add_constraints 必须是数组"; return false; }
      size_t i = 0;
      for (const auto& x : *acit) {
        const std::string w = "add_constraints[" + std::to_string(i++) + "]";
        if (!x.is_object()) { *err = w + " 必须是对象"; return false; }
        AlterAddConstraint c;
        c.kind = opt_str(x, "kind");
        c.name = opt_str(x, "name");
        c.expression = opt_str(x, "expression");
        if (!str_list(x, "columns", w, &c.columns)) return false;
        plan->add_constraints.push_back(std::move(c));
      }
    }
    auto dcit = p.find("drop_constraints");
    if (dcit != p.end()) {
      if (!dcit->is_array()) { *err = "drop_constraints 必须是数组"; return false; }
      for (const auto& v : *dcit) {
        if (!v.is_string()) { *err = "drop_constraints 必须是字符串数组"; return false; }
        plan->drop_constraints.push_back(v.get<std::string>());
      }
    }
    auto tcit = p.find("table_comment");
    if (tcit != p.end()) {
      if (!tcit->is_string()) { *err = "table_comment 必须是字符串"; return false; }
      plan->has_table_comment = true;
      plan->table_comment = tcit->get<std::string>();
    }
    auto ccit = p.find("column_comments");
    if (ccit != p.end()) {
      if (!ccit->is_array()) { *err = "column_comments 必须是数组"; return false; }
      size_t i = 0;
      for (const auto& x : *ccit) {
        const std::string w = "column_comments[" + std::to_string(i++) + "]";
        if (!x.is_object()) { *err = w + " 必须是对象"; return false; }
        AlterColumnComment cc;
        cc.name = opt_str(x, "name");
        if (cc.name.empty()) cc.name = opt_str(x, "column");
        if (cc.name.empty()) { *err = w + " 缺少 name"; return false; }
        auto it = x.find("comment");
        if (it != x.end()) {
          if (!it->is_string()) { *err = w + ".comment 必须是字符串"; return false; }
          cc.comment = it->get<std::string>();
        }
        plan->column_comments.push_back(std::move(cc));
      }
    }
    plan->rebuild = opt_bool(p, "rebuild", false);
    return true;
  }

  static std::string alter_result_json(const AlterResult& r, bool preview) {
    std::ostringstream o;
    o << "{\"ok\":" << (r.ok ? "true" : "false");
    if (!r.ok) {
      if (!r.code.empty())
        o << ",\"code\":\"" << json_escape(r.code) << "\"";
      o << ",\"error\":\"" << json_escape(sanitize_error(r.error)) << "\"";
    }    o << ",\"backend\":\"" << json_escape(r.backend) << "\""
      << ",\"dialect\":\"" << json_escape(r.dialect_name) << "\"";
    if (preview) o << ",\"preview\":true";
    if (r.rebuilt) o << ",\"rebuilt\":true";
    if (r.in_outer_transaction) o << ",\"in_outer_transaction\":true";
    if (r.ddl_implicit_commit) o << ",\"ddl_implicit_commit\":true";
    o << ",\"sql\":[";
    for (size_t i = 0; i < r.steps.size(); ++i) {
      if (i) o << ',';
      o << '\"' << json_escape(r.steps[i].sql) << '\"';
    }
    o << "],\"steps\":[";
    for (size_t i = 0; i < r.steps.size(); ++i) {
      if (i) o << ',';
      o << "{\"action\":\"" << json_escape(r.steps[i].action)
        << "\",\"sql\":\"" << json_escape(r.steps[i].sql) << "\"}";
    }
    o << "],\"warnings\":[";
    for (size_t i = 0; i < r.warnings.size(); ++i) {
      if (i) o << ',';
      o << '\"' << json_escape(r.warnings[i]) << '\"';
    }
    o << "]}";
    return o.str();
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

  /// 全局本地搜索：GET/POST /api/quick_search?q=<关键词>&limit=10
  ///
  /// 只搜索本地数据（连接、已配置库名、查询历史、代码片段、服务端备份文件），
  /// **不会为搜索去连库扫描大实例**；对象树里已加载的表/视图/例程由前端合并。
  /// 所有数据源在匹配前先按当前认证主体做权限过滤（API Key 的
  /// allowed_connections / allowed_schemas、普通用户只看自己的历史、脱敏只读
  /// 角色只看连接元数据），再统一排序并截断到最多 10 条。
  void register_quick_search_routes() {
    auto run = [this](uvcpp_web_request& req, std::string raw_q, long long req_limit,
                      uvcpp_web_response& resp) {
      auto lower = [](std::string x) {
        for (size_t i = 0; i < x.size(); ++i)
          if (x[i] >= 'A' && x[i] <= 'Z')
            x[i] = static_cast<char>(x[i] - 'A' + 'a');
        return x;
      };
      auto trim = [](const std::string& x) {
        size_t b = 0, e = x.size();
        while (b < e && std::isspace(static_cast<unsigned char>(x[b]))) ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(x[e - 1]))) --e;
        return x.substr(b, e - b);
      };
      auto icontains = [&lower](const std::string& hay, const std::string& qlow) {
        if (qlow.empty()) return true;
        return lower(hay).find(qlow) != std::string::npos;
      };
      auto iquality = [&lower](const std::string& primary, const std::string& qlow) {
        if (primary.empty()) return 99;
        const std::string p = lower(primary);
        if (p == qlow) return 0;
        if (p.size() >= qlow.size() && p.compare(0, qlow.size(), qlow) == 0)
          return 1;
        if (p.find(qlow) != std::string::npos) return 2;
        return 99;
      };
      auto one_line = [](std::string x) {
        std::string o;
        bool sp = false;
        for (size_t i = 0; i < x.size(); ++i) {
          const unsigned char c = static_cast<unsigned char>(x[i]);
          if (std::isspace(c)) {
            sp = !o.empty();
            continue;
          }
          if (sp) { o.push_back(' '); sp = false; }
          o.push_back(static_cast<char>(c));
        }
        return o;
      };
      auto safe_tok = [](const std::string& s) {
        std::string out;
        for (size_t i = 0; i < s.size() && out.size() < 48; ++i) {
          const unsigned char c = static_cast<unsigned char>(s[i]);
          if (std::isalnum(c) || c == '_' || c == '-' || c == '.')
            out.push_back(static_cast<char>(c));
          else
            out.push_back('_');
        }
        return out.empty() ? std::string("x") : out;
      };

      const std::string q_trim = trim(raw_q);
      const std::string qlow = lower(q_trim);
      long long lim = req_limit;
      if (lim <= 0) lim = 10;
      if (lim > 10) lim = 10;
      const size_t kLimit = static_cast<size_t>(lim);

      const AuthInfo a = auth_for(req);
      const bool masked_view = a.authenticated && !auth_has_perm(a, "data:real");
      auto is_admin_principal = [&a]() {
        if (a.role == "admin") return true;
        for (size_t i = 0; i < a.permissions.size(); ++i)
          if (a.permissions[i] == "security:manage") return true;
        return false;
      };
      auto conn_allowed = [&a, &safe_tok](const std::string& name,
                                          const std::string& saved_name = {}) {
        if (!a.is_api_key) return true;
        if (a.allowed_connections.empty()) return true;
        for (size_t i = 0; i < a.allowed_connections.size(); ++i) {
          const std::string& v = a.allowed_connections[i];
          if (v == name || (!saved_name.empty() && v == saved_name)) return true;
          if (!name.empty() && (v == safe_tok(name) || safe_tok(v) == name))
            return true;
        }
        return false;
      };
      auto schema_allowed = [&a](const std::string& schema) {
        if (!a.is_api_key) return true;
        if (a.allowed_schemas.empty() || schema.empty()) return true;
        for (size_t i = 0; i < a.allowed_schemas.size(); ++i)
          if (a.allowed_schemas[i] == schema) return true;
        return false;
      };

      nlohmann::json out;
      out["ok"] = true;
      out["q"] = q_trim;
      out["limit"] = static_cast<long long>(kLimit);
      if (q_trim.empty()) {
        out["total"] = 0;
        out["matched_total"] = 0;
        out["items"] = nlohmann::json::array();
        out["groups"] = nlohmann::json::array();
        resp.json_str(out.dump(-1, ' ', false,
                               nlohmann::json::error_handler_t::replace));
        resp.end();
        return;
      }

      struct Cand {
        int quality = 9;
        int weight = 9;
        long long recency = 0;
        std::string stable;
        nlohmann::json item;
      };
      std::vector<Cand> cands;
      auto add_cand = [&cands](int quality, int weight, long long recency,
                               const std::string& stable, nlohmann::json item) {
        Cand c;
        c.quality = quality; c.weight = weight; c.recency = recency;
        c.stable = stable; c.item = std::move(item);
        cands.push_back(std::move(c));
      };
      const auto saved = connections_.list();

      /* ---- 连接与已配置库名（后端本地数据，不连库） ---- */
      for (size_t si = 0; si < saved.size(); ++si) {
        const ConnectionSpec& sp = saved[si].spec;
        if (!conn_allowed(sp.name)) continue;
        const std::string kind = to_string(sp.kind);
        const std::string endpoint = sp.host + (sp.port ? ":" + std::to_string(sp.port) : "");
        const int qn = iquality(sp.name, qlow);
        std::string mf;
        int qv = qn;
        if (qn <= 2) mf = "name";
        else if (icontains(kind, qlow) || icontains(endpoint, qlow)) {
          qv = 3;
          mf = icontains(kind, qlow) ? "kind" : "host";
        } else if (!sp.database.empty() && icontains(sp.database, qlow)) {
          qv = 3;
          mf = "database";
        }
        if (qv <= 3) {
          nlohmann::json it;
          it["category"] = "object";
          it["type"] = "connection";
          it["connection_id"] = sp.name;
          it["connection_name"] = sp.name;
          it["database"] = sp.database;
          it["schema"] = "";
          it["name"] = sp.name;
          it["comment"] = "";
          it["title"] = sp.name;
          it["subtitle"] = kind + " · " + endpoint;
          it["match_field"] = mf.empty() ? "name" : mf;
          it["kind"] = kind;
          it["host"] = sp.host;
          it["port"] = sp.port;
          add_cand(qv, 1, 0, "object|connection|" + sp.name, std::move(it));
        }
        if (!sp.database.empty() && schema_allowed(sp.database)) {
          const int dq = iquality(sp.database, qlow);
          if (dq <= 2) {
            nlohmann::json it;
            it["category"] = "object";
            it["type"] = "db";
            it["connection_id"] = sp.name;
            it["connection_name"] = sp.name;
            it["database"] = sp.database;
            it["schema"] = sp.database;
            it["name"] = sp.database;
            it["comment"] = "";
            it["title"] = sp.database;
            it["subtitle"] = sp.name + " · 数据库";
            it["match_field"] = "name";
            add_cand(dq, 0, 0, "object|db|" + sp.name + "|" + sp.database,
                     std::move(it));
          }
        }
      }

      /* ---- 查询历史（按主体权限过滤） ---- */
      if (!masked_view) {
        QueryHistoryFilter hf;
        hf.limit = std::max<size_t>(history_.size(), history_.capacity()) + 32;
        size_t htotal = 0;
        const std::vector<QueryHistoryRow> hrows = history_.list(hf, &htotal);
        const bool admin_principal = is_admin_principal();
        for (size_t hi = 0; hi < hrows.size(); ++hi) {
          const QueryHistoryEntry& e = hrows[hi].entry;
          if (a.is_api_key) {
            const std::string cname = sessions_.saved_name_of(e.connection_id);
            if (!conn_allowed(e.connection_id, cname) &&
                !conn_allowed(e.connection_name))
              continue;
            if (!schema_allowed(e.database)) continue;
          } else if (!admin_principal) {
            if (e.username.empty() || e.username != a.username) continue;
          }
          const int sq = iquality(e.sql, qlow);
          std::string mf;
          int qv = sq;
          if (sq <= 2) mf = "sql";
          else {
            if (!e.connection_name.empty() && icontains(e.connection_name, qlow)) {
              qv = 3; mf = "connection";
            } else if (!e.connection_id.empty() && icontains(e.connection_id, qlow)) {
              qv = 3; mf = "connection";
            } else if (!e.database.empty() && icontains(e.database, qlow)) {
              qv = 3; mf = "database";
            } else if (icontains(e.ts, qlow)) {
              qv = 3; mf = "time";
            } else {
              for (size_t ti = 0; ti < e.tables.size(); ++ti)
                if (icontains(e.tables[ti], qlow)) { qv = 3; mf = "table"; break; }
            }
          }
          if (qv > 3) continue;
          std::string one = one_line(e.sql);
          if (one.size() > 160) one = one.substr(0, 160) + "…";
          nlohmann::json it;
          it["category"] = "history";
          it["type"] = "history";
          it["id"] = e.id;
          it["sql"] = e.sql;
          it["connection_id"] = e.connection_id;
          it["connection_name"] = e.connection_name;
          it["connection_kind"] = e.connection_kind;
          it["database"] = e.database;
          it["ts"] = e.ts;
          it["ok"] = e.ok;
          it["rows"] = e.rows;
          it["elapsed_ms"] = e.elapsed_ms;
          it["source"] = e.source;
          it["title"] = one;
          std::string sub = "历史 · ";
          if (!e.ts.empty()) sub += e.ts + " · ";
          if (!e.connection_name.empty()) sub += e.connection_name;
          else if (!e.connection_id.empty()) sub += e.connection_id;
          if (!e.database.empty()) sub += " · " + e.database;
          it["subtitle"] = sub;
          it["match_field"] = mf.empty() ? "sql" : mf;
          add_cand(qv, 2, static_cast<long long>(e.id),
                   "history|" + std::to_string(e.id), std::move(it));
        }
      }

      /* ---- 代码片段（内置 + 自定义，沿用现有全局可见规则） ---- */
      if (!masked_view) {
        std::vector<Snippet> snips = builtin_snippets();
        const std::vector<Snippet> custom = snippets_.list();
        snips.insert(snips.end(), custom.begin(), custom.end());
        for (size_t i = 0; i < snips.size(); ++i) {
          const Snippet& sn = snips[i];
          const int nq = iquality(sn.name, qlow);
          std::string mf;
          int qv = nq;
          if (nq <= 2) mf = "name";
          else if (icontains(sn.label, qlow)) { qv = 3; mf = "label"; }
          else if (icontains(sn.remarks, qlow)) { qv = 3; mf = "remarks"; }
          else {
            bool ph_hit = false;
            for (size_t pi = 0; pi < sn.placeholders.size(); ++pi)
              if (icontains(sn.placeholders[pi], qlow)) { ph_hit = true; break; }
            if (ph_hit) { qv = 3; mf = "placeholders"; }
            else if (icontains(sn.code, qlow)) { qv = 3; mf = "code"; }
          }
          if (qv > 3) continue;
          nlohmann::json it;
          it["category"] = "snippet";
          it["type"] = "snippet";
          it["id"] = sn.id;
          it["name"] = sn.name;
          it["kind"] = sn.kind;
          it["label"] = sn.label;
          it["remarks"] = sn.remarks;
          it["code"] = sn.code;
          it["placeholders"] = sn.placeholders;
          it["builtin"] = sn.builtin;
          it["title"] = sn.name;
          std::string sub = "代码片段";
          if (!sn.label.empty()) sub += " · " + sn.label;
          if (!sn.kind.empty() && sn.kind != "all") sub += " · " + sn.kind;
          if (sn.builtin) sub += " · 内置";
          it["subtitle"] = sub;
          it["match_field"] = mf.empty() ? "name" : mf;
          add_cand(qv, 3, 0, "snippet|" + sn.id, std::move(it));
        }
      }

      /* ---- 备份文件（/api/backup/list 同源，按连接权限过滤） ---- */
      if (!masked_view) {
        const std::string root = cfg_.data_dir + "/backups";
        DIR* d = opendir(root.c_str());
        if (d) {
          struct dirent* ent;
          while ((ent = readdir(d)) != nullptr) {
            const std::string name = ent->d_name;
            if (name == "." || name == "..") continue;
            const std::string abs = root + "/" + name;
            struct stat st;
            if (::lstat(abs.c_str(), &st) != 0) continue;
            std::string fmt;
            if (S_ISDIR(st.st_mode)) {
              struct stat mst;
              if (::stat((abs + "/manifest.json").c_str(), &mst) == 0) fmt = "dir";
              else continue;
            } else if (S_ISREG(st.st_mode)) {
              const std::string low = lower(name);
              const size_t dot = low.rfind('.');
              const std::string ext = dot == std::string::npos ? std::string() : low.substr(dot + 1);
              if (ext == "uvb" || ext == "uvbak") fmt = "uvb";
              else if (ext == "sql" && name.find("__native__") != std::string::npos) fmt = "native";
              else if (ext == "sql") fmt = "sql";
              else fmt = "native";
            } else {
              continue;
            }
            std::string conn_part, schema_part;
            const size_t p1 = name.find("__");
            if (p1 != std::string::npos) {
              conn_part = name.substr(0, p1);
              const size_t p2 = name.find("__", p1 + 2);
              if (p2 != std::string::npos)
                schema_part = name.substr(p1 + 2, p2 - (p1 + 2));
            }
            std::string conn_name;
            for (size_t si = 0; si < saved.size(); ++si) {
              const std::string& nm = saved[si].spec.name;
              if ((!conn_part.empty() && (nm == conn_part || safe_tok(nm) == conn_part)) ||
                  (!conn_part.empty() && lower(nm) == lower(conn_part))) {
                conn_name = nm;
                break;
              }
            }
            if (a.is_api_key) {
              if (!a.allowed_connections.empty()) {
                bool ok = false;
                if (!conn_part.empty()) {
                  for (size_t ai = 0; ai < a.allowed_connections.size(); ++ai) {
                    const std::string& v = a.allowed_connections[ai];
                    if (v == conn_part || safe_tok(v) == conn_part ||
                        (!conn_name.empty() && v == conn_name))
                      ok = true;
                  }
                }
                if (!ok && !conn_name.empty()) ok = conn_allowed(conn_name);
                if (!ok) continue;
              }
              if (!a.allowed_schemas.empty()) {
                if (schema_part.empty() || !schema_allowed(schema_part)) continue;
              }
            }
            const int nq = iquality(name, qlow);
            std::string mf;
            int qv = nq;
            if (nq <= 2) mf = "name";
            else if (!conn_name.empty() && icontains(conn_name, qlow)) {
              qv = 3; mf = "connection";
            } else if (!conn_part.empty() && icontains(conn_part, qlow)) {
              qv = 3; mf = "connection";
            } else if (!schema_part.empty() && icontains(schema_part, qlow)) {
              qv = 3; mf = "database";
            } else if (icontains(fmt, qlow)) {
              qv = 3; mf = "format";
            }
            if (qv > 3) continue;
            char tbuf[32] = {0};
            time_t tt = st.st_mtime;
            struct tm tmv;
            localtime_r(&tt, &tmv);
            strftime(tbuf, sizeof tbuf, "%Y-%m-%d %H:%M:%S", &tmv);
            nlohmann::json it;
            it["category"] = "backup";
            it["type"] = "backup";
            it["name"] = name;
            it["rel"] = name;
            it["format"] = fmt;
            it["size"] = static_cast<long long>(st.st_size);
            it["mtime_ms"] = static_cast<long long>(st.st_mtime) * 1000LL;
            it["mtime"] = tbuf;
            it["connection_name"] = conn_name.empty() ? conn_part : conn_name;
            it["database"] = schema_part;
            it["title"] = name;
            std::string sub = "备份 · ";
            if (!conn_name.empty()) sub += conn_name + " · ";
            else if (!conn_part.empty()) sub += conn_part + " · ";
            if (!schema_part.empty()) sub += schema_part + " · ";
            sub += fmt;
            it["subtitle"] = sub;
            it["match_field"] = mf.empty() ? "name" : mf;
            add_cand(qv, 4, static_cast<long long>(st.st_mtime) * 1000LL,
                     "backup|" + name, std::move(it));
          }
          closedir(d);
        }
      }

      std::sort(cands.begin(), cands.end(),
                [](const Cand& x, const Cand& y) {
        if (x.quality != y.quality) return x.quality < y.quality;
        if (x.weight != y.weight) return x.weight < y.weight;
        if (x.recency != y.recency) return x.recency > y.recency;
        return x.stable < y.stable;
      });
      const size_t matched_total = cands.size();
      if (cands.size() > kLimit) cands.resize(kLimit);

      nlohmann::json flat = nlohmann::json::array();
      for (size_t i = 0; i < cands.size(); ++i) flat.push_back(cands[i].item);
      nlohmann::json groups = nlohmann::json::array();
      struct GCat { const char* key; const char* label; };
      const GCat cats[] = {{"object", "对象树"},
                           {"history", "查询历史"},
                           {"snippet", "代码片段"},
                           {"backup", "备份文件"}};
      for (int ci = 0; ci < 4; ++ci) {
        nlohmann::json items = nlohmann::json::array();
        for (size_t i = 0; i < cands.size(); ++i) {
          if (cands[i].item.value("category", "") == cats[ci].key)
            items.push_back(cands[i].item);
        }
        if (items.empty()) continue;
        nlohmann::json g;
        g["category"] = cats[ci].key;
        g["label"] = cats[ci].label;
        g["items"] = std::move(items);
        groups.push_back(std::move(g));
      }
      out["total"] = static_cast<long long>(cands.size());
      out["matched_total"] = static_cast<long long>(matched_total);
      out["items"] = std::move(flat);
      out["groups"] = std::move(groups);
      resp.json_str(out.dump(-1, ' ', false,
                             nlohmann::json::error_handler_t::replace));
      resp.end();
    };

    app_.get("/api/quick_search", [this, run](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next) {
      std::string q;
      const std::string* qp = req.query("q");
      if (qp) q = *qp;
      long long lim = 10;
      const std::string* lp = req.query("limit");
      if (lp && !lp->empty()) {
        try { lim = std::stoll(*lp); } catch (...) { lim = 10; }
      }
      run(req, q, lim, resp);
    });

    app_.post("/api/quick_search", [this, run](uvcpp_web_request& req,
                                               uvcpp_web_response& resp,
                                               uvcpp_web_next) {
      std::string q;
      long long lim = 10;
      const std::string body(req.body_data(), req.body_size());
      if (!body.empty()) {
        try {
          nlohmann::json doc = nlohmann::json::parse(body);
          if (doc.is_object()) {
            if (doc.contains("q") && doc["q"].is_string())
              q = doc["q"].get<std::string>();
            if (doc.contains("limit")) {
              if (doc["limit"].is_number_integer())
                lim = doc["limit"].get<long long>();
              else if (doc["limit"].is_string()) {
                try { lim = std::stoll(doc["limit"].get<std::string>()); } catch (...) { lim = 10; }
              }
            }
          }
        } catch (...) {}
      }
      run(req, q, lim, resp);
    });
  }

  void register_metadata_routes() {
    // B1/B2: 库列表
    // 服务器级数据库列表（SQL Server：master/tempdb/model/msdb + 用户库；系统库与用户库分组由前端呈现）
    app_.get("/api/meta/databases", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        std::vector<DatabaseInfo> v;
        std::string err;
        if (!rd->list_databases(&v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"databases\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"is_system\":" << (v[i].is_system ? "true" : "false")
            << ",\"state\":\"" << json_escape(v[i].state) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });

    app_.get("/api/meta/schemas", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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
    app_.get("/api/meta/tables", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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
          o << "{\"schema\":\"" << json_escape(v[i].schema) << "\""
            << ",\"name\":\"" << json_escape(v[i].name) << "\""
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
    app_.get("/api/meta/columns", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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
    app_.get("/api/meta/indexes", [this](uvcpp_web_request& req,
                                         uvcpp_web_response& resp,
                                         uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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
    app_.get("/api/meta/foreign_keys", [this](uvcpp_web_request& req,
                                              uvcpp_web_response& resp,
                                              uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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
    app_.get("/api/meta/relations", [this](uvcpp_web_request& req,
                                           uvcpp_web_response& resp,
                                           uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      // MySQL 的 schema 就是当前库，可省略；PG 的 schema 是命名空间，
      // 没有可靠的默认值（search_path 可能指向多者），必须显式给。
      // SQLite 由 provider 回落到 main。
      if (schema.empty() && (kind == DbKind::MySQL || kind == DbKind::MariaDB)) {
        schema = sess->database_name();
      }
      if (schema.empty() && kind != DbKind::SQLite) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 schema（关系图按 schema 生成）\"}");
        resp.end();
        return;
      }
      run_async(resp, next, [sess, kind, schema, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) {
          *out = std::string("{\"ok\":false,\"code\":\"unsupported\",") +
                 "\"error\":\"该后端不支持外键关系图（" +
                 std::string(to_string(kind)) +
                 " 没有可用的元数据提供者）\"}";
          return true;
        }
        if (!has_cap(sess->capabilities(), DbCapability::ForeignKeys)) {
          *out = std::string("{\"ok\":false,\"code\":\"unsupported\",") +
                 "\"error\":\"该后端不支持外键关系图\"}";
          return true;
        }
        RelationGraph g;
        std::string err;
        if (!rd->relations(schema, &g, &err)) {
          *out = "{\"ok\":false,\"code\":\"failed\",\"error\":\"" +
                 json_escape(sanitize_error(err)) + "\"}";
          return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"schema\":\"" << json_escape(g.schema)
          << "\",\"nodes\":[";
        for (size_t i = 0; i < g.nodes.size(); ++i) {
          if (i) o << ',';
          o << "{\"table\":\"" << json_escape(g.nodes[i].table)
            << "\",\"columns\":[";
          for (size_t k = 0; k < g.nodes[i].columns.size(); ++k) {
            if (k) o << ',';
            o << '"' << json_escape(g.nodes[i].columns[k]) << '"';
          }
          o << "],\"rows\":" << g.nodes[i].rows << "}";
        }
        o << "],\"edges\":[";
        for (size_t i = 0; i < g.edges.size(); ++i) {
          if (i) o << ',';
          o << "{\"from\":\"" << json_escape(g.edges[i].from)
            << "\",\"to\":\"" << json_escape(g.edges[i].to)
            << "\",\"column\":\"" << json_escape(g.edges[i].column)
            << "\",\"ref_column\":\"" << json_escape(g.edges[i].ref_column)
            << "\",\"on_delete\":\"" << json_escape(g.edges[i].on_delete)
            << "\",\"on_update\":\"" << json_escape(g.edges[i].on_update)
            << "\",\"name\":\"" << json_escape(g.edges[i].name) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });
    app_.get("/api/meta/triggers", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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
          o << "{\"schema\":\"" << json_escape(v[i].schema) << "\""
            << ",\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"event\":\"" << json_escape(v[i].event) << "\""
            << ",\"table\":\"" << json_escape(v[i].table) << "\""
            << ",\"timing\":\"" << json_escape(v[i].timing) << "\""
            << ",\"statement\":\"" << json_escape(v[i].statement) << "\""
            << ",\"ddl\":\"" << json_escape(v[i].ddl) << "\""
            << ",\"comment\":\"" << json_escape(v[i].comment) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });
    app_.get("/api/meta/views", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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
          o << "{\"schema\":\"" << json_escape(v[i].schema) << "\""
            << ",\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"updatable\":\"" << json_escape(v[i].is_updatable) << "\""
            << ",\"definition\":\"" << json_escape(v[i].definition) << "\""
            << ",\"comment\":\"" << json_escape(v[i].comment) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });
    app_.get("/api/meta/routines", [this](uvcpp_web_request& req,
                                          uvcpp_web_response& resp,
                                          uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
        std::vector<RoutineInfo> v; std::string err;
        if (!rd->list_routines(schema, &v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"routines\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"schema\":\"" << json_escape(v[i].schema) << "\""
            << ",\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"type\":\"" << json_escape(v[i].type) << "\""
            << ",\"ddl\":\"" << json_escape(v[i].ddl) << "\""
            << ",\"comment\":\"" << json_escape(v[i].comment) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });
    app_.get("/api/meta/events", [this](uvcpp_web_request& req,
                                        uvcpp_web_response& resp,
                                        uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, database](std::string* out) {
        if (kind != DbKind::MySQL && kind != DbKind::MariaDB) {
          *out = "{\"ok\":false,\"code\":\"unsupported\","
                 "\"error\":\"该后端不支持 EVENT 事件（仅 MySQL / MariaDB）\"}";
          return true;
        }
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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
            << ",\"ddl\":\"" << json_escape(v[i].ddl) << "\""
            << ",\"last_executed\":\"" << json_escape(v[i].last_executed) << "\""
            << ",\"starts\":\"" << json_escape(v[i].starts) << "\""
            << ",\"ends\":\"" << json_escape(v[i].ends) << "\""
            << ",\"interval_value\":\"" << json_escape(v[i].interval_value) << "\""
            << ",\"interval_field\":\"" << json_escape(v[i].interval_field) << "\""
            << ",\"execute_at\":\"" << json_escape(v[i].execute_at) << "\""
            << ",\"body\":\"" << json_escape(v[i].body) << "\""
            << ",\"comment\":\"" << json_escape(v[i].comment) << "\""
            << "}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });
    app_.get("/api/meta/users", [this](uvcpp_web_request& req,
                                       uvcpp_web_response& resp,
                                       uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
        std::vector<UserInfo> v; std::string err;
        if (!rd->list_users(&v, &err)) {
          *out = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
          return false;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"users\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          // `user` 是这条路由的对外字段名；`name` 保留作兼容别名。
          o << "{\"user\":\"" << json_escape(v[i].name) << "\""
            << ",\"name\":\"" << json_escape(v[i].name) << "\""
            << ",\"host\":\"" << json_escape(v[i].host) << "\""
            << ",\"plugin\":\"" << json_escape(v[i].plugin) << "\""
            << ",\"privileges\":\"" << json_escape(v[i].privileges) << "\"}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });
    app_.get("/api/meta/tablespaces", [this](uvcpp_web_request& req,
                                             uvcpp_web_response& resp,
                                             uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) {
          *out = "{\"ok\":false,\"code\":\"unsupported\","
                 "\"error\":\"该后端不支持表空间浏览（没有元数据提供者）\"}";
          return true;
        }
        if (!has_cap(sess->capabilities(), DbCapability::Tablespaces)) {
          *out = "{\"ok\":false,\"code\":\"unsupported\","
                 "\"error\":\"该后端不支持表空间浏览\"}";
          return true;
        }
        std::vector<TablespaceInfo> v;
        std::string err, source;
        if (!rd->list_tablespaces(&v, &err, &source)) {
          std::ostringstream o;
          o << "{\"ok\":false,\"code\":\"failed\",\"error\":\""
            << json_escape(sanitize_error(err)) << "\"}";
          *out = o.str();
          return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"source\":\"" << json_escape(source)
          << "\",\"tablespaces\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"name\":\"" << json_escape(v[i].name) << "\"";
          if (!v[i].type.empty())
            o << ",\"type\":\"" << json_escape(v[i].type) << "\"";
          o << ",\"size_bytes\":" << v[i].size_bytes;
          if (v[i].used_known)
            o << ",\"used_bytes\":" << v[i].used_bytes;
          o << ",\"autoextend\":" << (v[i].autoextend ? "true" : "false");
          o << "}";
        }
        o << "]}";
        *out = o.str();
        return true;
      });
    });
    app_.get("/api/meta/partitions", [this](uvcpp_web_request& req,
                                            uvcpp_web_response& resp,
                                            uvcpp_web_next next) {
      std::string id = qparam(req, "connection_id");
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      if (table.empty()) {
        resp.status(400).json_str(
            "{\"ok\":false,\"error\":\"缺少 table（分区是表对象，必须指定表名）\"}");
        resp.end();
        return;
      }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) {
          *out = "{\"ok\":false,\"code\":\"unsupported\","
                 "\"error\":\"该后端不支持分区浏览（没有元数据提供者）\"}";
          return true;
        }
        rd->set_database(database);
        if (!has_cap(sess->capabilities(), DbCapability::Partitions)) {
          *out = "{\"ok\":false,\"code\":\"unsupported\","
                 "\"error\":\"该后端不支持分区浏览\"}";
          return true;
        }
        std::vector<PartitionInfo> v;
        std::string err, source;
        if (!rd->list_partitions(schema, table, &v, &err, &source)) {
          std::ostringstream o;
          o << "{\"ok\":false,\"code\":\"failed\",\"error\":\""
            << json_escape(sanitize_error(err)) << "\"}";
          *out = o.str();
          return true;
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"source\":\"" << json_escape(source)
          << "\",\"partitioned\":" << (v.empty() ? "false" : "true")
          << ",\"partitions\":[";
        for (size_t i = 0; i < v.size(); ++i) {
          if (i) o << ',';
          o << "{\"partition\":\"" << json_escape(v[i].partition) << "\"";
          if (!v[i].subpartition.empty())
            o << ",\"subpartition\":\"" << json_escape(v[i].subpartition) << "\"";
          o << ",\"rows\":" << v[i].rows
            << ",\"size_bytes\":" << v[i].size_bytes;
          if (!v[i].high_value.empty())
            o << ",\"high_value\":\"" << json_escape(v[i].high_value) << "\"";
          if (!v[i].tablespace.empty())
            o << ",\"tablespace\":\"" << json_escape(v[i].tablespace) << "\"";
          if (!v[i].method.empty())
            o << ",\"method\":\"" << json_escape(v[i].method) << "\"";
          o << "}";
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
      std::string database = qparam(req, "database");
      std::string schema = qparam(req, "schema");
      std::string table = qparam(req, "table");
      auto* sess = sessions_.get(id);
      if (!sess) { resp.status(400).json_str("{\"ok\":false,\"error\":\"unknown connection\"}"); resp.end(); return; }
      const DbKind kind = sessions_.kind_of(id);
      run_async(resp, next, [sess, kind, schema, table, database](std::string* out) {
        auto rd = make_metadata_provider(kind, *sess);
        if (!rd) { *out = kNoMetaJson; return true; }
        rd->set_database(database);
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

  // 声明顺序 = 构造顺序；析构逆序。`task_runs_` 必须声明在 `schedule_`
  // 之前：调度 worker 在 finish() 里写 TaskHistory（runs_->record），
  // worker 晚于 schedule_ 停，所以 task_runs_ 要活得更久。
  AppConfig cfg_;
  TaskHistory task_runs_;
  uvcpp_web_app app_;
  SessionRegistry sessions_;
  ImportJobs import_jobs_;
  std::mutex transfer_jobs_mu_;
  std::unordered_map<std::string, std::shared_ptr<TransferJob>> transfer_jobs_;
  std::atomic<uint64_t> transfer_job_seq_{0};
  std::mutex backup_jobs_mu_;
  std::unordered_map<std::string, std::shared_ptr<BackupJob>> backup_jobs_;
  bool backup_jobs_loaded_ = false;
  std::atomic<uint64_t> backup_job_seq_{0};
  ScheduleService schedule_;
  ConnectionStore connections_;
  FavoriteStore favorites_;
  SnippetStore snippets_;
  ProfileStore profiles_;
  MaskTemplateStore templates_;
  TransferTemplateStore transfer_templates_;
  SecurityStore security_;
  ServerSettingsStore server_settings_;
  // 重启流程：通知主循环退出（共享指针保证后台线程生命周期安全）
  std::shared_ptr<std::atomic<bool>> exit_flag_ =
      std::make_shared<std::atomic<bool>>(false);
  // 仅本机「本地 local 直接登录」签发的内存令牌（关闭开关或登出即失效）
  mutable std::set<std::string> local_login_tokens_;
  mutable std::mutex local_login_tokens_mu_;
  ApiKeyStore api_keys_;
  ApprovalStore approvals_;
  AuditStore audit_;
  LogStore logs_;
  SkillStore skills_;
  BiStore bi_;
  ModelStore models_;
  MonitorHistory monitor_history_;
  QueryHistory history_;
};

UvcatServer::UvcatServer(AppConfig cfg)
    : cfg_(std::move(cfg)), impl_(new Impl(cfg_)) {}

UvcatServer::~UvcatServer() { delete impl_; }

bool UvcatServer::start() { return impl_->start(); }
void UvcatServer::join() { impl_->join(); }
void UvcatServer::stop() { impl_->stop(); }
bool UvcatServer::exit_requested() const {
  return impl_->exit_requested();
}

}  // namespace uvcat
