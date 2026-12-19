#pragma once
/**
 * 服务监听设置与访问控制：<data-dir>/server_settings.json（0600，原子写入）。
 *
 * 默认只监听 127.0.0.1:8730；白名单/黑名单默认关闭。
 * 访问规则按真实对端 IP（peer_ip）匹配，支持 IPv4 / IPv6 单地址与 CIDR。
 */
#include <mutex>
#include <string>
#include <vector>

namespace uvcat {

struct AccessRules {
  bool whitelist_enabled = false;
  bool blacklist_enabled = false;
  std::vector<std::string> whitelist;
  std::vector<std::string> blacklist;
};

struct ServerSettings {
  std::string bind = "127.0.0.1";
  int port = 8730;
  AccessRules access;
};

/// 校验监听地址：合法 IPv4 / IPv6（含 0.0.0.0、::），不接受主机名。
bool valid_bind_address(const std::string& s);

/// 校验并规范化访问规则列表（去空白、去重、IP/CIDR 校验、上限 256 条）。
bool normalize_access_list(const std::vector<std::string>& in,
                           std::vector<std::string>* out, std::string* err);

/// 返回 0 放行；1 命中黑名单；2 不在白名单（白名单启用且非空）。
int access_check(const AccessRules& rules, const std::string& peer_ip);

class ServerSettingsStore {
 public:
  explicit ServerSettingsStore(const std::string& data_dir);
  ~ServerSettingsStore();
  ServerSettingsStore(const ServerSettingsStore&) = delete;
  ServerSettingsStore& operator=(const ServerSettingsStore&) = delete;

  /// 读取设置文件；文件不存在时使用默认值。解析失败返回 false 并保留默认值。
  bool load(std::string* err);
  ServerSettings get() const;
  bool set(const ServerSettings& s, std::string* err);
  std::string path() const { return path_; }

 private:
  mutable std::mutex mu_;
  std::string path_;
  ServerSettings settings_;
};

}  // namespace uvcat
