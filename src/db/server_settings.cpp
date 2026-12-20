#include "uvcat/server_settings.h"
#include "uvcat/fs_compat.h"

#ifndef _WIN32
#include <arpa/inet.h>
#endif
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace uvcat {
namespace {
using json = nlohmann::json;

std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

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
  if (::fsync(fd) != 0 || ::close(fd) != 0) {
    if (err) *err = "写盘失败: " + std::string(std::strerror(errno));
    ::unlink(tmp.c_str());
    return false;
  }
  ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), path.c_str()) != 0) {
    if (err) *err = "rename 失败: " + std::string(std::strerror(errno));
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

struct ParsedAddr {
  int family = 0;  // AF_INET or AF_INET6
  unsigned char bytes[16] = {0};
};

bool parse_ip(const std::string& raw, ParsedAddr* out) {
  std::string s = trim(raw);
  if (s.empty()) return false;
  if (s.size() >= 2 && s.front() == '[' && s.back() == ']')
    s = s.substr(1, s.size() - 2);
  // 去掉 IPv6 zone id（如 fe80::1%eth0）
  const size_t pct = s.find('%');
  if (pct != std::string::npos) s = s.substr(0, pct);
  if (s.empty()) return false;
  unsigned char buf[16];
  if (::inet_pton(AF_INET, s.c_str(), buf) == 1) {
    if (out) {
      out->family = AF_INET;
      std::memset(out->bytes, 0, sizeof out->bytes);
      std::memcpy(out->bytes, buf, 4);
    }
    return true;
  }
  if (::inet_pton(AF_INET6, s.c_str(), buf) == 1) {
    // IPv4-mapped IPv6（::ffff:127.0.0.1）归一成 IPv4，便于与 IPv4 规则匹配
    bool mapped = true;
    for (int i = 0; i < 10; ++i)
      if (buf[i] != 0) mapped = false;
    if (buf[10] != 0xff || buf[11] != 0xff) mapped = false;
    if (mapped) {
      if (out) {
        out->family = AF_INET;
        std::memset(out->bytes, 0, sizeof out->bytes);
        std::memcpy(out->bytes, buf + 12, 4);
      }
      return true;
    }
    if (out) {
      out->family = AF_INET6;
      std::memcpy(out->bytes, buf, 16);
    }
    return true;
  }
  return false;
}

struct ParsedRule {
  int family = 0;
  unsigned char bytes[16] = {0};
  int prefix = 0;
};

bool parse_ip_or_cidr(const std::string& raw, ParsedRule* out) {
  std::string s = trim(raw);
  if (s.empty()) return false;
  const size_t slash = s.find('/');
  if (slash != std::string::npos) {
    if (s.find('/', slash + 1) != std::string::npos) return false;
  }
  std::string ip_part = slash == std::string::npos ? s : s.substr(0, slash);
  std::string prefix_part =
      slash == std::string::npos ? std::string() : s.substr(slash + 1);
  ParsedAddr a;
  if (!parse_ip(ip_part, &a)) return false;
  int bits = a.family == AF_INET ? 32 : 128;
  int prefix = bits;
  if (!prefix_part.empty()) {
    for (size_t i = 0; i < prefix_part.size(); ++i)
      if (!std::isdigit(static_cast<unsigned char>(prefix_part[i]))) return false;
    if (prefix_part.size() > 4) return false;
    prefix = std::atoi(prefix_part.c_str());
  }
  if (prefix < 0 || prefix > bits) return false;
  if (out) {
    out->family = a.family;
    std::memcpy(out->bytes, a.bytes, 16);
    out->prefix = prefix;
  }
  return true;
}

bool rule_matches(const ParsedRule& r, const ParsedAddr& a) {
  if (r.family != a.family) return false;
  const int bytes = a.family == AF_INET ? 4 : 16;
  int full = r.prefix / 8;
  int rem = r.prefix % 8;
  if (full > bytes) full = bytes;
  for (int i = 0; i < full; ++i)
    if (r.bytes[i] != a.bytes[i]) return false;
  if (rem > 0 && full < bytes) {
    const unsigned char mask =
        static_cast<unsigned char>(0xff << (8 - rem));
    if ((r.bytes[full] & mask) != (a.bytes[full] & mask)) return false;
  }
  return true;
}

bool list_matches(const std::vector<std::string>& rules, const ParsedAddr& a) {
  for (size_t i = 0; i < rules.size(); ++i) {
    ParsedRule r;
    if (!parse_ip_or_cidr(rules[i], &r)) continue;
    if (rule_matches(r, a)) return true;
  }
  return false;
}

json access_to_json(const AccessRules& a) {
  json j;
  j["whitelist_enabled"] = a.whitelist_enabled;
  j["blacklist_enabled"] = a.blacklist_enabled;
  j["whitelist"] = a.whitelist;
  j["blacklist"] = a.blacklist;
  return j;
}

bool access_from_json(const json& j, AccessRules* out, std::string* err) {
  AccessRules a = *out;
  if (j.contains("whitelist_enabled")) {
    if (!j["whitelist_enabled"].is_boolean()) {
      if (err) *err = "access.whitelist_enabled 必须是布尔值";
      return false;
    }
    a.whitelist_enabled = j["whitelist_enabled"].get<bool>();
  }
  if (j.contains("blacklist_enabled")) {
    if (!j["blacklist_enabled"].is_boolean()) {
      if (err) *err = "access.blacklist_enabled 必须是布尔值";
      return false;
    }
    a.blacklist_enabled = j["blacklist_enabled"].get<bool>();
  }
  if (j.contains("whitelist")) {
    if (!j["whitelist"].is_array()) {
      if (err) *err = "access.whitelist 必须是字符串数组";
      return false;
    }
    std::vector<std::string> in;
    for (size_t i = 0; i < j["whitelist"].size(); ++i) {
      if (!j["whitelist"][i].is_string()) {
        if (err) *err = "access.whitelist 列表项必须是字符串";
        return false;
      }
      in.push_back(j["whitelist"][i].get<std::string>());
    }
    if (!normalize_access_list(in, &a.whitelist, err)) return false;
  }
  if (j.contains("blacklist")) {
    if (!j["blacklist"].is_array()) {
      if (err) *err = "access.blacklist 必须是字符串数组";
      return false;
    }
    std::vector<std::string> in;
    for (size_t i = 0; i < j["blacklist"].size(); ++i) {
      if (!j["blacklist"][i].is_string()) {
        if (err) *err = "access.blacklist 列表项必须是字符串";
        return false;
      }
      in.push_back(j["blacklist"][i].get<std::string>());
    }
    if (!normalize_access_list(in, &a.blacklist, err)) return false;
  }
  *out = a;
  return true;
}
}  // namespace

bool valid_bind_address(const std::string& s) {
  std::string t = trim(s);
  if (t.empty() || t.size() > 128) return false;
  if (t.size() >= 2 && t.front() == '[' && t.back() == ']')
    t = t.substr(1, t.size() - 2);
  if (t.find('/') != std::string::npos) return false;
  return parse_ip(t, nullptr);
}

bool normalize_access_list(const std::vector<std::string>& in,
                           std::vector<std::string>* out, std::string* err) {
  std::vector<std::string> res;
  std::vector<std::string> seen_keys;
  for (size_t i = 0; i < in.size(); ++i) {
    const std::string t = trim(in[i]);
    if (t.empty()) {
      if (err) *err = "访问控制列表项不能为空";
      return false;
    }
    ParsedRule r;
    if (!parse_ip_or_cidr(t, &r)) {
      if (err) *err = "非法 IP 或 CIDR：" + t;
      return false;
    }
    // 用解析后的规范化键去重
    char canon[INET6_ADDRSTRLEN] = {0};
    if (::inet_ntop(r.family, r.bytes, canon, sizeof canon) == nullptr) {
      if (err) *err = "非法 IP 或 CIDR：" + t;
      return false;
    }
    // 输出保留用户可读的原始文本（已去空白），去重按规范化键
    const std::string key = std::string(canon) + "/" + std::to_string(r.prefix);
    bool dup = false;
    for (size_t k = 0; k < seen_keys.size(); ++k)
      if (seen_keys[k] == key) { dup = true; break; }
    if (dup) continue;
    seen_keys.push_back(key);
    res.push_back(t);
    if (res.size() > 256) {
      if (err) *err = "访问控制列表最多 256 条";
      return false;
    }
  }
  if (out) *out = res;
  return true;
}

int access_check(const AccessRules& rules, const std::string& peer_ip) {
  if (!rules.whitelist_enabled && !rules.blacklist_enabled) return 0;
  ParsedAddr a;
  if (!parse_ip(peer_ip, &a)) {
    // 无法解析对端地址时按安全原则拒绝（仅在规则开启时）
    return rules.blacklist_enabled ? 1 : 2;
  }
  if (rules.blacklist_enabled && !rules.blacklist.empty() &&
      list_matches(rules.blacklist, a))
    return 1;
  if (rules.whitelist_enabled && !rules.whitelist.empty() &&
      !list_matches(rules.whitelist, a))
    return 2;
  return 0;
}

ServerSettingsStore::ServerSettingsStore(const std::string& data_dir)
    : path_(data_dir + "/server_settings.json") {
  ServerSettings d;
  d.bind = "127.0.0.1";
  d.port = 8730;
  d.access.whitelist_enabled = false;
  d.access.blacklist_enabled = false;
  d.access.whitelist.push_back("127.0.0.1");
  settings_ = d;
}

ServerSettingsStore::~ServerSettingsStore() = default;

ServerSettings ServerSettingsStore::get() const {
  std::lock_guard<std::mutex> lk(mu_);
  return settings_;
}

bool ServerSettingsStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  ServerSettings d;
  d.bind = "127.0.0.1";
  d.port = 8730;
  d.access.whitelist_enabled = false;
  d.access.blacklist_enabled = false;
  d.access.whitelist.push_back("127.0.0.1");
  settings_ = d;
  if (err) err->clear();
  std::ifstream in(path_, std::ios::binary);
  if (!in) return true;  // 首次运行：使用默认值
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  if (trim(text).empty()) return true;
  json root;
  try {
    root = json::parse(text);
  } catch (const std::exception& e) {
    if (err) *err = std::string("server_settings.json 不是合法 JSON: ") + e.what();
    return false;
  }
  if (!root.is_object()) {
    if (err) *err = "server_settings.json 顶层必须是对象";
    return false;
  }
  ServerSettings s = d;
  if (root.contains("bind") && root["bind"].is_string()) {
    std::string b = trim(root["bind"].get<std::string>());
    if (b.size() >= 2 && b.front() == '[' && b.back() == ']')
      b = b.substr(1, b.size() - 2);
    if (valid_bind_address(b)) s.bind = b;
  }
  if (root.contains("port") && root["port"].is_number_integer()) {
    const long long p = root["port"].get<long long>();
    if (p >= 1 && p <= 65535) s.port = static_cast<int>(p);
  }
  if (root.contains("access") && root["access"].is_object()) {
    std::string aerr;
    if (access_from_json(root["access"], &s.access, &aerr)) {
      // ok
    } else {
      if (err) *err = "server_settings.json access 配置非法: " + aerr;
      return false;
    }
  }
  settings_ = s;
  return true;
}

bool ServerSettingsStore::set(const ServerSettings& s, std::string* err) {
  // 先做基本校验（调用方也会校验，这里兜底）
  if (s.port < 1 || s.port > 65535) {
    if (err) *err = "端口必须在 1..65535 之间";
    return false;
  }
  std::string aerr;
  std::vector<std::string> wl, bl;
  if (!normalize_access_list(s.access.whitelist, &wl, &aerr) ||
      !normalize_access_list(s.access.blacklist, &bl, &aerr)) {
    if (err) *err = aerr;
    return false;
  }
  ServerSettings out = s;
  out.bind = trim(s.bind);
  if (out.bind.size() >= 2 && out.bind.front() == '[' && out.bind.back() == ']')
    out.bind = out.bind.substr(1, out.bind.size() - 2);
  if (!valid_bind_address(out.bind)) {
    if (err) *err = "监听地址非法";
    return false;
  }
  out.access.whitelist = wl;
  out.access.blacklist = bl;
  json j;
  j["bind"] = out.bind;
  j["port"] = out.port;
  j["access"] = access_to_json(out.access);
  const std::string content = j.dump(2) + "\n";
  std::lock_guard<std::mutex> lk(mu_);
  if (!write_atomic_0600(path_, content, err)) return false;
  settings_ = out;
  return true;
}

}  // namespace uvcat
