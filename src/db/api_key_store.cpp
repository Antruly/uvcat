#include "uvcat/db/api_key_store.h"
#include "uvcat/fs_compat.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "uvcat/db/security_store.h"

namespace uvcat {
namespace {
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
  if (fd < 0) { if (err) *err = std::string("打开临时文件失败: ") + std::strerror(errno); return false; }
  size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n <= 0) { if (err) *err = "写入失败"; ::close(fd); ::unlink(tmp.c_str()); return false; }
    off += static_cast<size_t>(n);
  }
  ::fsync(fd); ::close(fd); ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), path.c_str()) != 0) { if (err) *err = "rename 失败"; ::unlink(tmp.c_str()); return false; }
  return true;
}
}  // namespace

ApiKeyStore::ApiKeyStore(const std::string& data_dir)
    : path_(data_dir + "/api_keys.json") {}
ApiKeyStore::~ApiKeyStore() = default;

std::string ApiKeyStore::generate_secret() {
  return "uvk_" + SecurityStore::generate_token();
}

bool ApiKeyStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  keys_.clear();
  std::ifstream in(path_, std::ios::binary);
  if (!in) { if (err) err->clear(); return true; }
  std::ostringstream ss; ss << in.rdbuf();
  const std::string text = ss.str();
  if (text.find_first_not_of(" \t\r\n") == std::string::npos) return true;
  try {
    nlohmann::json root = nlohmann::json::parse(text);
    if (root.is_object() && root.contains("keys") && root["keys"].is_array()) {
      for (const auto& item : root["keys"]) {
        if (!item.is_object()) continue;
        ApiKey k;
        k.name = item.value("name", "");
        k.key_prefix = item.value("key_prefix", "");
        k.salt = item.value("salt", "");
        k.hash = item.value("hash", "");
        k.enabled = item.value("enabled", true);
        if (item.contains("permissions") && item["permissions"].is_array())
          for (const auto& p : item["permissions"])
            if (p.is_string()) k.permissions.push_back(p.get<std::string>());
        if (item.contains("allowed_connections") && item["allowed_connections"].is_array())
          for (const auto& p : item["allowed_connections"])
            if (p.is_string()) k.allowed_connections.push_back(p.get<std::string>());
        if (item.contains("allowed_schemas") && item["allowed_schemas"].is_array())
          for (const auto& p : item["allowed_schemas"])
            if (p.is_string()) k.allowed_schemas.push_back(p.get<std::string>());
        k.created_at_ms = item.value("created_at_ms", 0LL);
        k.expires_at_ms = item.value("expires_at_ms", 0LL);
        if (!k.name.empty() && !k.hash.empty()) keys_.push_back(std::move(k));
      }
    }
  } catch (const std::exception& e) {
    if (err) *err = std::string("api_keys.json 不是合法 JSON: ") + e.what();
    return false;
  }
  ::chmod(path_.c_str(), 0600);
  return true;
}

bool ApiKeyStore::save_locked(std::string* err) const {
  nlohmann::json root;
  root["version"] = 1;
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& k : keys_) {
    nlohmann::json o;
    o["name"] = k.name;
    o["key_prefix"] = k.key_prefix;
    o["salt"] = k.salt;
    o["hash"] = k.hash;
    o["enabled"] = k.enabled;
    o["permissions"] = k.permissions;
    o["allowed_connections"] = k.allowed_connections;
    o["allowed_schemas"] = k.allowed_schemas;
    o["created_at_ms"] = k.created_at_ms;
    o["expires_at_ms"] = k.expires_at_ms;
    arr.push_back(std::move(o));
  }
  root["keys"] = std::move(arr);
  return write_atomic_0600(path_, root.dump(2) + "\n", err);
}

std::vector<ApiKey> ApiKeyStore::list() const {
  std::lock_guard<std::mutex> lk(mu_);
  return keys_;
}
bool ApiKeyStore::get(const std::string& name, ApiKey* out) const {
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& k : keys_) {
    if (k.name == name) { if (out) *out = k; return true; }
  }
  return false;
}
bool ApiKeyStore::find_by_secret(const std::string& secret, ApiKey* out) const {
  if (secret.empty()) return false;
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& k : keys_) {
    if (!k.enabled || k.hash.empty()) continue;
    if (SecurityStore::hash_password(secret, k.salt) == k.hash) {
      if (out) *out = k;
      return true;
    }
  }
  return false;
}
bool ApiKeyStore::set_key(const ApiKey& key, std::string* err) {
  if (key.name.empty()) { if (err) *err = "name 不能为空"; return false; }
  std::lock_guard<std::mutex> lk(mu_);
  ApiKey k = key;
  if (k.created_at_ms == 0) k.created_at_ms = now_ms();
  bool found = false;
  for (auto& x : keys_) {
    if (x.name == k.name) { x = k; found = true; break; }
  }
  if (!found) keys_.push_back(k);
  return save_locked(err);
}
bool ApiKeyStore::remove_key(const std::string& name, bool* removed,
                             std::string* err) {
  if (removed) *removed = false;
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = keys_.begin(); it != keys_.end(); ++it) {
    if (it->name == name) {
      keys_.erase(it);
      if (removed) *removed = true;
      return save_locked(err);
    }
  }
  return save_locked(err);
}

}  // namespace uvcat
