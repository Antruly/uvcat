/**
 * 连接配置存储实现 —— 见 include/uvcat/db/connection_store.h。
 *
 * JSON 用随 libuvcpp 一起提供的 nlohmann/json 单头文件；读盘时只取需要的
 * 字段，未知字段自然被忽略。写盘走 0600 + fsync + chmod + rename。
 */
#include "uvcat/db/connection_store.h"
#include "uvcat/fs_compat.h"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

using json = nlohmann::json;

/// 与 schedule.cpp 的写盘策略一致：先写 .tmp（0600），fsync 后 rename。
bool write_atomic_0600(const std::string& path, const std::string& content,
                       std::string* err) {
  const std::string tmp = path + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    if (err) *err = "打开 " + tmp + " 失败: " + std::strerror(errno);
    return false;
  }
  size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n <= 0) {
      if (err) *err = "写 " + tmp + " 失败: " + std::strerror(errno);
      ::close(fd);
      ::unlink(tmp.c_str());
      return false;
    }
    off += static_cast<size_t>(n);
  }
  if (::fsync(fd) != 0) {
    if (err) *err = "fsync " + tmp + " 失败: " + std::strerror(errno);
    ::close(fd);
    ::unlink(tmp.c_str());
    return false;
  }
  if (::close(fd) != 0) {
    if (err) *err = "关闭 " + tmp + " 失败: " + std::strerror(errno);
    ::unlink(tmp.c_str());
    return false;
  }
  if (::chmod(tmp.c_str(), 0600) != 0) {
    if (err) *err = "chmod " + tmp + " 失败: " + std::strerror(errno);
    ::unlink(tmp.c_str());
    return false;
  }
  if (!::uvcat::fs::rename(tmp.c_str(), path.c_str())) {
    if (err) *err = "rename 到 " + path + " 失败: " + std::strerror(errno);
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

/// 从 JSON 值里安全取字符串：不存在 / 类型不对都回落到空串。
std::string str_field(const json& obj, const char* key) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) return {};
  return it->get<std::string>();
}

uint16_t port_field(const json& obj, const char* key) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_number_integer()) return 0;
  const long long n = it->get<long long>();
  if (n < 0 || n > 65535) return 0;
  return static_cast<uint16_t>(n);
}

bool bool_field(const json& obj, const char* key, bool fallback) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_boolean()) return fallback;
  return it->get<bool>();
}

/// 名字去掉首尾空白；空白名字不允许保存。
std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

}  // namespace

ConnectionStore::ConnectionStore(std::string data_dir)
    : data_dir_(std::move(data_dir)) {
  path_ = data_dir_ + "/connections.json";
}

bool ConnectionStore::load(std::string* err) {
  uvcat::fs::create_directories(data_dir_);

  std::ifstream f(path_);
  if (!f) return true;  // 首次启动，没有保存过连接

  std::stringstream ss;
  ss << f.rdbuf();
  const std::string text = ss.str();
  if (text.empty()) {
    std::lock_guard<std::mutex> lk(mu_);
    items_.clear();
    return true;
  }

  std::vector<ConnectionSpec> parsed;
  bool bad = false;
  std::string parse_err;
  try {
    const json root = json::parse(text);
    if (!root.is_object()) {
      bad = true;
      parse_err = "根节点不是对象";
    } else {
      auto it = root.find("connections");
      if (it == root.end() || !it->is_array()) {
        bad = true;
        parse_err = "缺少 connections 数组";
      } else {
        for (const auto& item : *it) {
          if (!item.is_object()) continue;
          ConnectionSpec c;
          c.name = str_field(item, "name");
          if (c.name.empty()) continue;  // 无名记录无法按名打开，跳过
          c.group = str_field(item, "group");
          c.color = str_field(item, "color");
          c.kind = db_kind_from_string(str_field(item, "kind"));
          c.host = str_field(item, "host");
          if (c.host.empty()) c.host = "127.0.0.1";
          c.port = port_field(item, "port");
          c.user = str_field(item, "user");
          c.database = str_field(item, "database");
          const auto oit = item.find("options");
          if (oit != item.end() && oit->is_object()) {
            const std::string charset = str_field(*oit, "charset");
            if (!charset.empty()) c.charset = charset;
            c.ssl_mode = str_field(*oit, "ssl_mode");
            c.ssl_ca = str_field(*oit, "ssl_ca");
            c.ssl_cert = str_field(*oit, "ssl_cert");
            c.ssl_key = str_field(*oit, "ssl_key");
            c.auto_reconnect = bool_field(*oit, "auto_reconnect", false);
            c.init_sql = str_field(*oit, "init_sql");
            c.proxy_type = str_field(*oit, "proxy_type");
            c.proxy_host = str_field(*oit, "proxy_host");
            c.proxy_port = port_field(*oit, "proxy_port");
            c.proxy_user = str_field(*oit, "proxy_user");
            c.proxy_password = str_field(*oit, "proxy_password");
          }
          c.password = str_field(item, "password");
          if (c.password.empty()) {
            // 文件里没有口令：has_password=true 但 password 为空，
            // 说明是「已保存但没存口令」，open 时要求调用方补口令。
            c.save_password = false;
          } else {
            c.save_password = bool_field(item, "save_password", true);
            if (!c.save_password) c.password.clear();
          }
          parsed.push_back(std::move(c));
        }
      }
    }
  } catch (const std::exception& e) {
    bad = true;
    parse_err = e.what();
  }

  if (bad) {
    // 坏 JSON：改名备份，按空列表继续。备份失败也不让服务起不来。
    const auto ts = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    const std::string backup = path_ + ".bad-" + std::to_string(ts);
    const bool moved_aside = uvcat::fs::rename(path_, backup);
    if (err) {
      *err = path_ + ": " + parse_err +
             (moved_aside ? "；已备份为 " + backup
                          : "；改名备份失败，原文件将被覆盖");
    }
    std::lock_guard<std::mutex> lk(mu_);
    items_ = std::move(parsed);
    return true;
  }

  {
    std::lock_guard<std::mutex> lk(mu_);
    items_ = std::move(parsed);
  }
  // 文件里可能含口令，读入后收紧权限
  ::chmod(path_.c_str(), 0600);
  return true;
}

std::string ConnectionStore::to_json_locked(
    const std::vector<ConnectionSpec>& items) {
  json root;
  root["version"] = 1;
  json arr = json::array();
  for (const auto& c : items) {
    json o;
    o["name"] = c.name;
    o["group"] = c.group;
    o["color"] = c.color;
    o["kind"] = to_string(c.kind);
    o["host"] = c.host;
    o["port"] = c.port;
    o["user"] = c.user;
    o["database"] = c.database;
    // 目前没有独立的 options 字段，把会影响连接方式的扩展参数收在这里；
    // 读盘时按同名键取回，未知键忽略。
    json opts = json::object();
    if (!c.charset.empty()) opts["charset"] = c.charset;
    if (!c.ssl_mode.empty()) opts["ssl_mode"] = c.ssl_mode;
    if (!c.ssl_ca.empty()) opts["ssl_ca"] = c.ssl_ca;
    if (!c.ssl_cert.empty()) opts["ssl_cert"] = c.ssl_cert;
    if (!c.ssl_key.empty()) opts["ssl_key"] = c.ssl_key;
    if (c.auto_reconnect) opts["auto_reconnect"] = true;
    if (!c.init_sql.empty()) opts["init_sql"] = c.init_sql;
    if (!c.proxy_type.empty()) {
      opts["proxy_type"] = c.proxy_type;
      opts["proxy_host"] = c.proxy_host;
      opts["proxy_port"] = c.proxy_port;
      if (!c.proxy_user.empty()) opts["proxy_user"] = c.proxy_user;
      if (!c.proxy_password.empty()) opts["proxy_password"] = c.proxy_password;
    }
    o["options"] = std::move(opts);
    o["has_password"] = !c.password.empty();
    if (!c.password.empty()) {
      o["save_password"] = true;
      o["password"] = c.password;
    }
    arr.push_back(std::move(o));
  }
  root["connections"] = std::move(arr);
  return root.dump(2) + "\n";
}

bool ConnectionStore::save_locked(std::string* err) {
  const std::string content = to_json_locked(items_);
  return write_atomic_0600(path_, content, err);
}

std::string ConnectionStore::export_json(bool include_passwords,
                                         std::string* err) const {
  std::lock_guard<std::mutex> lk(mu_);
  json root;
  root["format"] = "uvcat-connections";
  root["version"] = 1;
  {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    root["exported_at_ms"] = static_cast<long long>(now);
  }
  json arr = json::array();
  for (const auto& c : items_) {
    json o;
    o["name"] = c.name;
    o["group"] = c.group;
    o["color"] = c.color;
    o["kind"] = to_string(c.kind);
    o["host"] = c.host;
    o["port"] = c.port;
    o["user"] = c.user;
    o["database"] = c.database;
    json opts = json::object();
    if (!c.charset.empty()) opts["charset"] = c.charset;
    if (!c.ssl_mode.empty()) opts["ssl_mode"] = c.ssl_mode;
    if (!c.ssl_ca.empty()) opts["ssl_ca"] = c.ssl_ca;
    if (!c.ssl_cert.empty()) opts["ssl_cert"] = c.ssl_cert;
    if (!c.ssl_key.empty()) opts["ssl_key"] = c.ssl_key;
    if (c.auto_reconnect) opts["auto_reconnect"] = true;
    if (!c.init_sql.empty()) opts["init_sql"] = c.init_sql;
    if (!c.proxy_type.empty()) {
      opts["proxy_type"] = c.proxy_type;
      opts["proxy_host"] = c.proxy_host;
      opts["proxy_port"] = c.proxy_port;
      if (!c.proxy_user.empty()) opts["proxy_user"] = c.proxy_user;
      if (!c.proxy_password.empty()) opts["proxy_password"] = c.proxy_password;
    }
    o["options"] = std::move(opts);
    o["has_password"] = !c.password.empty();
    // 口令默认不导出：这是可分享的文件，不是内部存储。
    if (include_passwords && !c.password.empty()) {
      o["save_password"] = true;
      o["password"] = c.password;
    }
    arr.push_back(std::move(o));
  }
  root["connections"] = std::move(arr);
  (void)err;  // 目前不会失败；保留签名以便以后加写盘/过滤
  return root.dump(2) + "\n";
}

bool ConnectionStore::import_json(const std::string& text,
                                  const std::string& mode,
                                  ImportReport* report,
                                  std::string* err) {
  ImportReport rep;

  // 先完整解析成临时列表，再一次性落到 items_ —— 任何一条非法都整体失败，
  // 本地配置保持原样（不留半份导入）。
  std::vector<ConnectionSpec> incoming;
  json root;
  try {
    root = json::parse(text);
  } catch (const std::exception& e) {
    if (err) *err = std::string("不是合法 JSON: ") + e.what();
    return false;
  }
  if (!root.is_object()) {
    if (err) *err = "根节点必须是 JSON 对象";
    return false;
  }
  auto arr = root.find("connections");
  if (arr == root.end() || !arr->is_array()) {
    if (err) *err = "缺少 connections 数组";
    return false;
  }
  const std::string fmt = str_field(root, "format");
  if (!fmt.empty() && fmt != "uvcat-connections") {
    if (err) *err = "不是连接配置导出文件（format=" + fmt + "）";
    return false;
  }

  for (size_t i = 0; i < arr->size(); ++i) {
    const json& item = (*arr)[i];
    if (!item.is_object()) {
      if (err) *err = "第 " + std::to_string(i + 1) + " 条不是对象";
      return false;
    }
    ConnectionSpec c;
    c.name = trim(str_field(item, "name"));
    if (c.name.empty()) {
      if (err) *err = "第 " + std::to_string(i + 1) + " 条缺少 name";
      return false;
    }
    c.group = str_field(item, "group");
    c.color = str_field(item, "color");
    const std::string kind_s = str_field(item, "kind");
    if (!kind_s.empty() && db_kind_from_string(kind_s) == DbKind::MySQL &&
        kind_s != "mysql") {
      // db_kind_from_string 对未知值回落到 MySQL；导出文件里出现未知类型
      // 说明来源更新，静默改成 MySQL 会连错库 —— 直接拒绝。
      if (err) *err = "第 " + std::to_string(i + 1) + " 条的 kind 无法识别: " +
                      kind_s;
      return false;
    }
    c.kind = kind_s.empty() ? DbKind::MySQL : db_kind_from_string(kind_s);
    c.host = str_field(item, "host");
    if (c.host.empty()) c.host = "127.0.0.1";
    c.port = port_field(item, "port");
    c.user = str_field(item, "user");
    c.database = str_field(item, "database");
    const auto oit = item.find("options");
    if (oit != item.end() && oit->is_object()) {
      const std::string charset = str_field(*oit, "charset");
      if (!charset.empty()) c.charset = charset;
      c.ssl_mode = str_field(*oit, "ssl_mode");
      c.ssl_ca = str_field(*oit, "ssl_ca");
      c.ssl_cert = str_field(*oit, "ssl_cert");
      c.ssl_key = str_field(*oit, "ssl_key");
      c.auto_reconnect = bool_field(*oit, "auto_reconnect", false);
      c.init_sql = str_field(*oit, "init_sql");
      c.proxy_type = str_field(*oit, "proxy_type");
      c.proxy_host = str_field(*oit, "proxy_host");
      c.proxy_port = port_field(*oit, "proxy_port");
      c.proxy_user = str_field(*oit, "proxy_user");
      c.proxy_password = str_field(*oit, "proxy_password");
    }
    const std::string pw = str_field(item, "password");
    if (!pw.empty() && bool_field(item, "save_password", true)) {
      c.password = pw;
      c.save_password = true;
      // passwords_imported 在真正写进本地时才计数（skip 模式跳过的条目
      // 不该算「导入了口令」），所以这里只标记，下面统计。
    } else {
      c.password.clear();
      c.save_password = false;
    }
    incoming.push_back(std::move(c));
  }

  std::lock_guard<std::mutex> lk(mu_);
  std::vector<ConnectionSpec> before = items_;
  if (mode == "replace") {
    // replace：先清空再导入。清掉的条数不计入 overwritten —— 那个字段
    // 只统计「导入后覆盖了同名已存在条目」的情况，导出里的每条按 added
    // 或 overwritten 各记一次。
    items_.clear();
  }
  for (const auto& c : incoming) {
    bool found = false;
    for (auto& existing : items_) {
      if (existing.name != c.name) continue;
      found = true;
      if (mode == "skip") {
        ++rep.skipped;
        break;
      }
      // 导入文件里没带口令时保留本地已存的口令（与 upsert 的语义一致）。
      ConnectionSpec next = c;
      if (next.password.empty()) next.password = existing.password;
      existing = std::move(next);
      ++rep.overwritten;
      if (!c.password.empty()) ++rep.passwords_imported;
      break;
    }
    if (!found) {
      items_.push_back(c);
      ++rep.added;
      if (!c.password.empty()) ++rep.passwords_imported;
    }
  }

  std::string e;
  if (!save_locked(&e)) {
    items_ = std::move(before);  // 写盘失败：内存也回滚
    if (err) *err = e;
    return false;
  }
  if (report) *report = rep;
  return true;
}

bool ConnectionStore::upsert(const ConnectionSpec& spec, std::string* err) {
  std::string name = trim(spec.name);
  if (name.empty()) {
    if (err) *err = "name 不能为空";
    return false;
  }
  std::lock_guard<std::mutex> lk(mu_);
  for (auto& c : items_) {
    if (c.name != name) continue;
    // 覆盖同名：整条替换。口令沿用「新请求里给的」；新请求没给口令时
    // 保留旧口令（方便前端只改 host 不改口令）。
    ConnectionSpec next = spec;
    next.name = name;
    if (!next.save_password) {
      next.password = c.password;
    }
    c = std::move(next);
    std::string e;
    if (!save_locked(&e)) {
      if (err) *err = e;
      return false;
    }
    return true;
  }
  ConnectionSpec next = spec;
  next.name = name;
  if (!next.save_password) next.password.clear();
  items_.push_back(std::move(next));
  std::string e;
  if (!save_locked(&e)) {
    if (err) *err = e;
    return false;
  }
  return true;
}

bool ConnectionStore::update(const ConnectionSpec& spec, std::string* err) {
  std::string name = trim(spec.name);
  if (name.empty()) {
    if (err) *err = "name 不能为空";
    return false;
  }
  std::lock_guard<std::mutex> lk(mu_);
  for (auto& c : items_) {
    if (c.name != name) continue;
    ConnectionSpec next = spec;
    next.name = name;
    if (!next.save_password) {
      next.password = c.password;  // 未要求保存口令时保留原有口令
    }
    c = std::move(next);
    std::string e;
    if (!save_locked(&e)) {
      if (err) *err = e;
      return false;
    }
    return true;
  }
  if (err) *err = "连接不存在: " + name;
  return false;
}

bool ConnectionStore::remove(const std::string& name) {
  const std::string n = trim(name);
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = items_.begin(); it != items_.end(); ++it) {
    if (it->name != n) continue;
    items_.erase(it);
    std::string e;
    if (!save_locked(&e)) {
      std::fprintf(stderr, "uvcat: connections.json 写入失败: %s\n",
                   e.c_str());
    }
    return true;
  }
  return false;
}

bool ConnectionStore::get(const std::string& name, ConnectionSpec* out) const {
  const std::string n = trim(name);
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& c : items_) {
    if (c.name != n) continue;
    if (out) *out = c;
    return true;
  }
  return false;
}

std::vector<SavedConnection> ConnectionStore::list() const {
  std::vector<SavedConnection> out;
  std::lock_guard<std::mutex> lk(mu_);
  out.reserve(items_.size());
  for (const auto& c : items_) {
    SavedConnection s;
    s.spec = c;
    s.has_password = !c.password.empty();
    s.spec.password.clear();  // 永不把口令带出存储层
    out.push_back(std::move(s));
  }
  return out;
}

bool ConnectionStore::has_password(const std::string& name) const {
  const std::string n = trim(name);
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& c : items_) {
    if (c.name == n) return !c.password.empty();
  }
  return false;
}

}  // namespace uvcat
