#include "uvcat/db/security_store.h"
#include "uvcat/fs_compat.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace uvcat {
namespace {
using json = nlohmann::json;
long long now_ms() {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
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
      ::close(fd); ::unlink(tmp.c_str()); return false;
    }
    off += static_cast<size_t>(n);
  }
  if (::fsync(fd) != 0 || ::close(fd) != 0) {
    if (err) *err = "写盘失败: " + std::string(std::strerror(errno));
    ::unlink(tmp.c_str()); return false;
  }
  ::chmod(tmp.c_str(), 0600);
  if (!::uvcat::fs::rename(tmp.c_str(), path.c_str())) {
    if (err) *err = "rename 失败: " + std::string(std::strerror(errno));
    ::unlink(tmp.c_str()); return false;
  }
  return true;
}
std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}
inline uint32_t rotr32s(uint32_t x, int c) { return (x >> c) | (x << (32 - c)); }
std::string sha256_hex_s(const std::string& msg) {
  static const uint32_t K[64] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
      0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
      0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
      0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
      0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
      0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
      0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
      0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
      0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
      0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
      0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::string m = msg;
  const uint64_t bitlen = static_cast<uint64_t>(msg.size()) * 8;
  m.push_back(static_cast<char>(0x80));
  while (m.size() % 64 != 56) m.push_back('\0');
  for (int i = 7; i >= 0; --i) m.push_back(static_cast<char>((bitlen >> (8 * i)) & 0xff));
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      const unsigned char* p = reinterpret_cast<const unsigned char*>(m.data() + off + i * 4);
      w[i] = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
             (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
    }
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr32s(w[i - 15], 7) ^ rotr32s(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr32s(w[i - 2], 17) ^ rotr32s(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t S1 = rotr32s(e, 6) ^ rotr32s(e, 11) ^ rotr32s(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = hh + S1 + ch + K[i] + w[i];
      const uint32_t S0 = rotr32s(a, 2) ^ rotr32s(a, 13) ^ rotr32s(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = S0 + maj;
      hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  static const char* tab = "0123456789abcdef";
  std::string out; out.reserve(64);
  for (int i = 0; i < 8; ++i)
    for (int sh = 28; sh >= 0; sh -= 4) out.push_back(tab[(h[i] >> sh) & 0xf]);
  return out;
}
// 旧版内置角色默认权限（不含 terminal.execute / system:storage），用于加载时兼容旧 security.json
std::vector<std::string> legacy_default_permissions(const std::string& role) {
  std::vector<std::string> p = SecurityStore::default_permissions(role);
  if (role == "admin" || role == "real") {
    for (std::vector<std::string>::iterator it = p.begin(); it != p.end();) {
      if (*it == "routine:execute" ||
          (role == "admin" &&
           (*it == "terminal.execute" || *it == "system:storage")))
        it = p.erase(it);
      else ++it;
    }
  }
  return p;
}

// 新增 system:storage 之前的 admin 默认权限（含 terminal.execute）
std::vector<std::string> pre_storage_default_permissions(const std::string& role) {
  std::vector<std::string> p = SecurityStore::default_permissions(role);
  if (role == "admin" || role == "real") {
    for (std::vector<std::string>::iterator it = p.begin(); it != p.end();) {
      if (*it == "routine:execute" ||
          (role == "admin" && *it == "system:storage"))
        it = p.erase(it);
      else ++it;
    }
  }
  return p;
}

bool has_perm_key(const std::vector<std::string>& list, const std::string& key) {
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i] == key) return true;
  return false;
}
}  // namespace

SecurityStore::SecurityStore(const std::string& data_dir)
    : path_(data_dir + "/security.json") {}
SecurityStore::~SecurityStore() = default;

std::vector<std::string> SecurityStore::default_permissions(const std::string& role) {
  std::vector<std::string> p;
  if (role == "admin") {
    p.push_back("data:real");
    p.push_back("data:edit");
    p.push_back("ddl:create");
    p.push_back("ddl:alter");
    p.push_back("ddl:drop");
    p.push_back("ddl:maintenance");
    p.push_back("routine:execute");
    p.push_back("mask:manage");
    p.push_back("security:manage");
    p.push_back("approval:request");
    p.push_back("terminal.execute");
    p.push_back("system:storage");
  } else if (role == "real") {
    p.push_back("data:real");
    p.push_back("data:edit");
    p.push_back("ddl:create");
    p.push_back("ddl:alter");
    p.push_back("ddl:drop");
    p.push_back("ddl:maintenance");
    p.push_back("routine:execute");
    p.push_back("approval:request");
  }
  return p;
}
bool SecurityStore::valid_role(const std::string& role) {
  if (role.empty() || role.size() > 64) return false;
  for (size_t i = 0; i < role.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(role[i]);
    if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
  }
  return true;
}
bool SecurityStore::valid_permission(const std::string& p) {
  return p == "data:real" || p == "data:edit" || p == "ddl:create" ||
         p == "ddl:alter" || p == "ddl:drop" || p == "ddl:maintenance" ||
         p == "routine:execute" || p == "mask:manage" ||
         p == "security:manage" || p == "approval:request" ||
         p == "terminal.execute" || p == "system:storage";
}
std::string SecurityStore::hash_password(const std::string& password,
                                         const std::string& salt) {
  return sha256_hex_s(salt + ":" + password);
}
std::string SecurityStore::generate_token() {
  unsigned char buf[32];
  bool ok = false;
  const int fd = ::open("/dev/urandom", O_RDONLY);
  if (fd >= 0) {
    size_t got = 0;
    while (got < sizeof(buf)) {
      const ssize_t n = ::read(fd, buf + got, sizeof(buf) - got);
      if (n <= 0) break;
      got += static_cast<size_t>(n);
    }
    ::close(fd);
    ok = (got == sizeof(buf));
  }
  if (!ok) {
    std::random_device rd;
    for (size_t i = 0; i < sizeof(buf); ++i)
      buf[i] = static_cast<unsigned char>(rd() & 0xff);
  }
  static const char* tab = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (size_t i = 0; i < sizeof(buf); ++i) {
    out.push_back(tab[buf[i] >> 4]);
    out.push_back(tab[buf[i] & 0xf]);
  }
  return out;
}

bool SecurityStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  users_.clear();
  roles_.clear();
  cfg_ = SecurityConfig();
  auto seed_builtin_roles = [&]() {
    const char* builtins[] = {"admin", "real", "masked"};
    for (int bi = 0; bi < 3; ++bi) {
      const std::string rn = builtins[bi];
      UvcatRole r;
      r.name = rn;
      r.builtin = true;
      r.permissions = default_permissions(rn);
      r.description = (rn == "admin") ? "管理员：真实数据、编辑、DDL、模板/隐私/用户管理"
                      : (rn == "real" ? "真实数据用户：可读写真实数据与 DDL，可按需授予 mask:manage"
                                      : "脱敏只读用户：查询/导出/备份强制脱敏，禁止编辑与 DDL");
      roles_.push_back(std::move(r));
    }
  };
  std::ifstream in(path_, std::ios::binary);
  if (!in) { if (err) err->clear(); seed_builtin_roles(); return true; }
  std::ostringstream ss; ss << in.rdbuf();
  const std::string text = ss.str();
  if (trim(text).empty()) { seed_builtin_roles(); return true; }
  json root;
  try { root = json::parse(text); }
  catch (const std::exception& e) {
    if (err) *err = std::string("security.json 不是合法 JSON: ") + e.what();
    return false;
  }
  if (!root.is_object()) { if (err) *err = "security.json 顶层必须是对象"; return false; }
  int loaded_version = 1;
  {
    auto vit = root.find("version");
    if (vit != root.end() && vit->is_number_integer())
      loaded_version = vit->get<int>();
  }
  auto cit = root.find("config");
  if (cit != root.end() && cit->is_object()) {
    if (cit->contains("auth_enabled") && (*cit)["auth_enabled"].is_boolean())
      cfg_.auth_enabled = (*cit)["auth_enabled"].get<bool>();
    if (cit->contains("local_login_enabled") &&
        (*cit)["local_login_enabled"].is_boolean())
      cfg_.local_login_enabled = (*cit)["local_login_enabled"].get<bool>();
    if (cit->contains("privacy_mode") && (*cit)["privacy_mode"].is_boolean())
      cfg_.privacy_mode = (*cit)["privacy_mode"].get<bool>();
    if (cit->contains("active_template") && (*cit)["active_template"].is_string())
      cfg_.active_template = (*cit)["active_template"].get<std::string>();
    if (cit->contains("guard_enabled") && (*cit)["guard_enabled"].is_boolean())
      cfg_.guard_enabled = (*cit)["guard_enabled"].get<bool>();
    if (cit->contains("guard_block_drop_database") &&
        (*cit)["guard_block_drop_database"].is_boolean())
      cfg_.guard_block_drop_database = (*cit)["guard_block_drop_database"].get<bool>();
    if (cit->contains("guard_block_delete_without_where") &&
        (*cit)["guard_block_delete_without_where"].is_boolean())
      cfg_.guard_block_delete_without_where = (*cit)["guard_block_delete_without_where"].get<bool>();
    if (cit->contains("guard_block_update_without_where") &&
        (*cit)["guard_block_update_without_where"].is_boolean())
      cfg_.guard_block_update_without_where = (*cit)["guard_block_update_without_where"].get<bool>();
    if (cit->contains("guard_block_truncate") && (*cit)["guard_block_truncate"].is_boolean())
      cfg_.guard_block_truncate = (*cit)["guard_block_truncate"].get<bool>();
    if (cit->contains("guard_block_system_settings") &&
        (*cit)["guard_block_system_settings"].is_boolean())
      cfg_.guard_block_system_settings = (*cit)["guard_block_system_settings"].get<bool>();
  }
  auto rit = root.find("roles");
  if (rit != root.end() && rit->is_array()) {
    for (const auto& item : *rit) {
      if (!item.is_object()) continue;
      UvcatRole r;
      if (item.contains("name") && item["name"].is_string())
        r.name = trim(item["name"].get<std::string>());
      if (r.name.empty() || !valid_role(r.name)) continue;
      if (item.contains("description") && item["description"].is_string())
        r.description = item["description"].get<std::string>();
      if (item.contains("builtin") && item["builtin"].is_boolean())
        r.builtin = item["builtin"].get<bool>();
      if (item.contains("permissions") && item["permissions"].is_array()) {
        for (const auto& pv : item["permissions"])
          if (pv.is_string() && valid_permission(pv.get<std::string>()))
            r.permissions.push_back(pv.get<std::string>());
      }
      roles_.push_back(std::move(r));
    }
  }
  // 确保内置三角色存在
  const char* builtins[] = {"admin", "real", "masked"};
  for (int bi = 0; bi < 3; ++bi) {
    const std::string rn = builtins[bi];
    bool found = false;
    for (size_t k = 0; k < roles_.size(); ++k)
      if (roles_[k].name == rn) found = true;
    if (!found) {
      UvcatRole r;
      r.name = rn;
      r.builtin = true;
      r.permissions = default_permissions(rn);
      r.description = (rn == "admin") ? "管理员：真实数据、编辑、DDL、模板/隐私/用户管理"
                      : (rn == "real" ? "真实数据用户：可读写真实数据与 DDL，可按需授予 mask:manage"
                                      : "脱敏只读用户：查询/导出/备份强制脱敏，禁止编辑与 DDL");
      roles_.push_back(std::move(r));
    }
  }
  // 兼容旧版 security.json（version < 2）：
  //   - 内置 admin 角色仍为旧默认权限时升级到当前默认权限（补齐 terminal.execute）；
  //   - 旧文件中的 admin 角色自动补齐新增的 system:storage 权限（避免升级后管理员
  //     因旧文件缺字段无法进入资源清理模块）；
  //   - 自定义角色与用户显式权限不受影响；迁移后写回 version=2，后续在界面
  //     撤销 admin 的 system:storage 不会被再次自动加回。
  bool roles_migrated = false;
  for (size_t k = 0; k < roles_.size(); ++k) {
    if (roles_[k].name != "admin" || !roles_[k].builtin) continue;
    if (loaded_version >= 2) continue;
    const std::vector<std::string> legacy =
        legacy_default_permissions("admin");
    const std::vector<std::string> pre_storage =
        pre_storage_default_permissions("admin");
    if (roles_[k].permissions == legacy ||
        roles_[k].permissions == pre_storage) {
      roles_[k].permissions = default_permissions("admin");
      roles_migrated = true;
    } else if (!has_perm_key(roles_[k].permissions, "system:storage")) {
      roles_[k].permissions.push_back("system:storage");
      roles_migrated = true;
    }
  }
  // 新增运行例程权限：为内置 admin/real 角色补齐 routine:execute（自定义角色由管理员在界面勾选）
  for (size_t k = 0; k < roles_.size(); ++k) {
    if (!roles_[k].builtin) continue;
    if (roles_[k].name != "admin" && roles_[k].name != "real") continue;
    if (!has_perm_key(roles_[k].permissions, "routine:execute")) {
      roles_[k].permissions.push_back("routine:execute");
      roles_migrated = true;
    }
  }
  auto uit = root.find("users");
  if (uit != root.end() && uit->is_array()) {
    for (const auto& item : *uit) {
      if (!item.is_object()) continue;
      UvcatUser u;
      if (item.contains("username") && item["username"].is_string())
        u.username = trim(item["username"].get<std::string>());
      if (item.contains("token") && item["token"].is_string())
        u.token = item["token"].get<std::string>();
      if (item.contains("role") && item["role"].is_string())
        u.role = item["role"].get<std::string>();
      if (item.contains("enabled") && item["enabled"].is_boolean())
        u.enabled = item["enabled"].get<bool>();
      if (item.contains("custom_permissions") && item["custom_permissions"].is_boolean())
        u.custom_permissions = item["custom_permissions"].get<bool>();
      if (item.contains("permissions") && item["permissions"].is_array()) {
        for (const auto& p : item["permissions"])
          if (p.is_string() && valid_permission(p.get<std::string>()))
            u.permissions.push_back(p.get<std::string>());
        if (item.contains("custom_permissions")) {
          // 已显式记录
        } else if (!u.permissions.empty()) {
          // 兼容旧版 security.json：旧版把角色默认权限也写进了 permissions
          const std::vector<std::string> dp = default_permissions(u.role);
          u.custom_permissions = (u.permissions != dp &&
                                  u.permissions != legacy_default_permissions(u.role));
        }
      }
      if (item.contains("password_salt") && item["password_salt"].is_string())
        u.password_salt = item["password_salt"].get<std::string>();
      if (item.contains("password_hash") && item["password_hash"].is_string())
        u.password_hash = item["password_hash"].get<std::string>();
      if (item.contains("created_at_ms") && item["created_at_ms"].is_number())
        u.created_at_ms = item["created_at_ms"].get<long long>();
      if (u.username.empty() || !valid_role(u.role)) continue;
      users_.push_back(std::move(u));
    }
  }
  ::chmod(path_.c_str(), 0600);
  if (roles_migrated) {
    std::string serr;
    save_locked(&serr);
  }
  return true;
}

bool SecurityStore::save_locked(std::string* err) const {
  json root;
  root["version"] = 2;
  json cfg;
  cfg["auth_enabled"] = cfg_.auth_enabled;
  cfg["local_login_enabled"] = cfg_.local_login_enabled;
  cfg["privacy_mode"] = cfg_.privacy_mode;
  cfg["active_template"] = cfg_.active_template;
  cfg["guard_enabled"] = cfg_.guard_enabled;
  cfg["guard_block_drop_database"] = cfg_.guard_block_drop_database;
  cfg["guard_block_delete_without_where"] = cfg_.guard_block_delete_without_where;
  cfg["guard_block_update_without_where"] = cfg_.guard_block_update_without_where;
  cfg["guard_block_truncate"] = cfg_.guard_block_truncate;
  cfg["guard_block_system_settings"] = cfg_.guard_block_system_settings;
  root["config"] = cfg;
  json roles = json::array();
  for (const auto& r : roles_) {
    json o;
    o["name"] = r.name;
    o["description"] = r.description;
    o["permissions"] = r.permissions;
    o["builtin"] = r.builtin;
    roles.push_back(std::move(o));
  }
  root["roles"] = std::move(roles);
  json arr = json::array();
  for (const auto& u : users_) {
    json o;
    o["username"] = u.username;
    o["token"] = u.token;
    o["role"] = u.role;
    o["enabled"] = u.enabled;
    o["permissions"] = u.permissions;
    o["custom_permissions"] = u.custom_permissions;
    o["password_salt"] = u.password_salt;
    o["password_hash"] = u.password_hash;
    o["created_at_ms"] = u.created_at_ms;
    arr.push_back(std::move(o));
  }
  root["users"] = std::move(arr);
  return write_atomic_0600(path_, root.dump(2) + "\n", err);
}

SecurityConfig SecurityStore::config() const {
  std::lock_guard<std::mutex> lk(mu_);
  return cfg_;
}
bool SecurityStore::set_config(const SecurityConfig& cfg, std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  cfg_ = cfg;
  return save_locked(err);
}
std::vector<UvcatUser> SecurityStore::list_users() const {
  std::lock_guard<std::mutex> lk(mu_);
  return users_;
}
bool SecurityStore::get_user(const std::string& username, UvcatUser* out) const {
  const std::string n = trim(username);
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& u : users_) {
    if (u.username == n) { if (out) *out = u; return true; }
  }
  return false;
}
bool SecurityStore::find_by_token(const std::string& token, UvcatUser* out) const {
  if (token.empty()) return false;
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& u : users_) {
    if (u.enabled && !u.token.empty() && u.token == token) {
      if (out) *out = u;
      return true;
    }
  }
  return false;
}
bool SecurityStore::set_user(const UvcatUser& user, std::string* err) {
  const std::string n = trim(user.username);
  if (n.empty()) { if (err) *err = "username 不能为空"; return false; }
  if (!valid_role(user.role)) { if (err) *err = "role 只支持 admin / real / masked"; return false; }
  std::lock_guard<std::mutex> lk(mu_);
  UvcatUser u = user;
  u.username = n;
  if (u.token.empty()) u.token = generate_token();
  if (u.created_at_ms == 0) u.created_at_ms = now_ms();
  bool found = false;
  for (auto& x : users_) {
    if (x.username == u.username) {
      const long long created = x.created_at_ms;
      x = u;
      if (x.created_at_ms == 0) x.created_at_ms = created;
      found = true;
      break;
    }
  }
  if (!found) users_.push_back(u);
  return save_locked(err);
}
bool SecurityStore::remove_user(const std::string& username, bool* removed,
                                std::string* err) {
  const std::string n = trim(username);
  if (removed) *removed = false;
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = users_.begin(); it != users_.end(); ++it) {
    if (it->username == n) {
      users_.erase(it);
      if (removed) *removed = true;
      return save_locked(err);
    }
  }
  return save_locked(err);
}
size_t SecurityStore::count_enabled_admins() const {
  std::lock_guard<std::mutex> lk(mu_);
  size_t n = 0;
  for (const auto& u : users_) if (u.enabled && u.role == "admin") ++n;
  return n;
}

std::vector<UvcatRole> SecurityStore::list_roles() const {
  std::lock_guard<std::mutex> lk(mu_);
  return roles_;
}
bool SecurityStore::get_role(const std::string& name, UvcatRole* out) const {
  const std::string n = trim(name);
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& r : roles_) {
    if (r.name == n) { if (out) *out = r; return true; }
  }
  return false;
}
bool SecurityStore::set_role(const UvcatRole& role, bool* created,
                             std::string* err) {
  const std::string n = trim(role.name);
  if (created) *created = false;
  if (n.empty() || !valid_role(n)) {
    if (err) *err = "role 名不能为空（保留字 admin/real/masked 或自定义角色名）";
    return false;
  }
  for (size_t i = 0; i < role.permissions.size(); ++i) {
    if (!valid_permission(role.permissions[i])) {
      if (err) *err = "未知权限: " + role.permissions[i];
      return false;
    }
  }
  if (n == "masked") {
    for (size_t i = 0; i < role.permissions.size(); ++i) {
      const std::string& p = role.permissions[i];
      if (p == "data:real" || p == "data:edit" || p.rfind("ddl:", 0) == 0 ||
          p == "routine:execute") {
        if (err) *err = "masked 角色不能拥有 data:real / data:edit / ddl:* / routine:execute 权限";
        return false;
      }
    }
  }
  if (n == "admin") {
    bool has_sec = false;
    for (size_t i = 0; i < role.permissions.size(); ++i)
      if (role.permissions[i] == "security:manage") has_sec = true;
    if (!has_sec) {
      if (err) *err = "admin 角色必须保留 security:manage 权限";
      return false;
    }
  }
  std::lock_guard<std::mutex> lk(mu_);
  bool found = false;
  for (auto& r : roles_) {
    if (r.name == n) {
      r.description = role.description;
      r.permissions = role.permissions;
      found = true;
      break;
    }
  }
  if (!found) {
    UvcatRole r = role;
    r.name = n;
    r.builtin = (n == "admin" || n == "real" || n == "masked");
    roles_.push_back(std::move(r));
    if (created) *created = true;
  }
  return save_locked(err);
}
bool SecurityStore::remove_role(const std::string& name, bool* removed,
                                std::string* err) {
  const std::string n = trim(name);
  if (removed) *removed = false;
  if (n == "admin" || n == "real" || n == "masked") {
    if (err) *err = "内置角色不能删除: " + n;
    return false;
  }
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = roles_.begin(); it != roles_.end(); ++it) {
    if (it->name == n) {
      for (const auto& u : users_) {
        if (u.role == n) {
          if (err) *err = "角色仍被用户使用: " + u.username;
          return false;
        }
      }
      roles_.erase(it);
      if (removed) *removed = true;
      return save_locked(err);
    }
  }
  return save_locked(err);
}
std::vector<std::string> SecurityStore::effective_permissions(
    const UvcatUser& u) const {
  if (u.custom_permissions) return u.permissions;
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& r : roles_)
      if (r.name == u.role) return r.permissions;
  }
  return default_permissions(u.role);
}

}  // namespace uvcat
