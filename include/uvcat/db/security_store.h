#pragma once
/**
 * 本地角色 / 权限与隐私模式配置：<data-dir>/security.json（0600，fsync+rename）。
 *
 * 用户角色：
 *   admin  —— 管理员：真实数据 + 编辑 + 模板/隐私/用户管理
 *   real   —— 真实数据用户：可读写真实数据；可被授予 mask:manage 等权限
 *   masked —— 脱敏只读用户：查询/导出/备份强制脱敏，禁止任何编辑写操作
 * 细粒度权限（permissions）：
 *   data:real / data:edit / ddl:create / ddl:alter / ddl:drop / ddl:maintenance
 *   / mask:manage / security:manage / terminal.execute / system:storage
 * 角色可自定义 CRUD（roles 持久化在 security.json）；用户支持 password 登录
 * （salted SHA-256）、token、启用/禁用、按角色取权限或用户级 permissions 覆盖。
 * 登录页始终生效：未携带有效 token 的 /api 请求一律 401（公开接口除外）。
 * auth_enabled 为兼容旧配置保留，不再作为绕过登录的开关；
 * local_login_enabled=true 时，仅本机回环请求可通过「本地 local 直接登录」获取
 * local/admin 令牌（关闭前必须至少保留一个启用且有管理权限的用户）。
 * 认证令牌：Authorization: Bearer <token> 或 X-Uvcat-Token: <token>。
 */
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

struct UvcatRole {
  std::string name;
  std::string description;
  std::vector<std::string> permissions;
  bool builtin = false;
};

struct UvcatUser {
  std::string username;
  std::string token;
  std::string role = "real";
  bool enabled = true;
  /// 显式用户级权限（custom_permissions=true 时覆盖角色权限）
  std::vector<std::string> permissions;
  bool custom_permissions = false;
  std::string password_salt;
  std::string password_hash;
  long long created_at_ms = 0;
};

struct SecurityConfig {
  bool auth_enabled = true;
  // 是否允许本机回环请求使用「本地 local 直接登录」（默认开启，旧配置缺省按 true）
  bool local_login_enabled = true;
  bool privacy_mode = false;
  std::string active_template;
  // 危险命令拦截配置（默认总开关关闭以兼容旧行为；开启后各规则可按配置生效）
  bool guard_enabled = false;
  bool guard_block_drop_database = true;
  bool guard_block_delete_without_where = true;
  bool guard_block_update_without_where = true;
  bool guard_block_truncate = true;
  bool guard_block_system_settings = true;
};

class SecurityStore {
 public:
  explicit SecurityStore(const std::string& data_dir);
  ~SecurityStore();
  SecurityStore(const SecurityStore&) = delete;
  SecurityStore& operator=(const SecurityStore&) = delete;

  bool load(std::string* err);
  SecurityConfig config() const;
  bool set_config(const SecurityConfig& cfg, std::string* err);

  std::vector<UvcatUser> list_users() const;
  bool get_user(const std::string& username, UvcatUser* out) const;
  bool find_by_token(const std::string& token, UvcatUser* out) const;
  bool set_user(const UvcatUser& user, std::string* err);
  bool remove_user(const std::string& username, bool* removed, std::string* err);
  size_t count_enabled_admins() const;

  std::vector<UvcatRole> list_roles() const;
  bool get_role(const std::string& name, UvcatRole* out) const;
  bool set_role(const UvcatRole& role, bool* created, std::string* err);
  bool remove_role(const std::string& name, bool* removed, std::string* err);
  std::vector<std::string> effective_permissions(const UvcatUser& u) const;

  std::string path() const { return path_; }

  static std::vector<std::string> default_permissions(const std::string& role);
  static bool valid_role(const std::string& role);
  static bool valid_permission(const std::string& p);
  static std::string generate_token();
  static std::string hash_password(const std::string& password,
                                   const std::string& salt);

 private:
  bool save_locked(std::string* err) const;
  mutable std::mutex mu_;
  std::string path_;
  SecurityConfig cfg_;
  std::vector<UvcatUser> users_;
  std::vector<UvcatRole> roles_;
};

}  // namespace uvcat
