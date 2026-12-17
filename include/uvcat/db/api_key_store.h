#pragma once
#include <mutex>
#include <string>
#include <vector>

namespace uvcat {

struct ApiKey {
  std::string name;
  std::string key_prefix;
  std::string salt;
  std::string hash;
  bool enabled = true;
  std::vector<std::string> permissions;
  std::vector<std::string> allowed_connections;
  std::vector<std::string> allowed_schemas;
  long long created_at_ms = 0;
  long long expires_at_ms = 0;  ///< 0 = 永不过期
};

class ApiKeyStore {
 public:
  explicit ApiKeyStore(const std::string& data_dir);
  ~ApiKeyStore();
  ApiKeyStore(const ApiKeyStore&) = delete;
  ApiKeyStore& operator=(const ApiKeyStore&) = delete;

  bool load(std::string* err);
  std::vector<ApiKey> list() const;
  bool get(const std::string& name, ApiKey* out) const;
  bool find_by_secret(const std::string& secret, ApiKey* out) const;
  bool set_key(const ApiKey& key, std::string* err);
  bool remove_key(const std::string& name, bool* removed, std::string* err);
  std::string path() const { return path_; }
  static std::string generate_secret();

 private:
  bool save_locked(std::string* err) const;
  mutable std::mutex mu_;
  std::string path_;
  std::vector<ApiKey> keys_;
};

}  // namespace uvcat
