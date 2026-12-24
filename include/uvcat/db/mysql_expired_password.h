#pragma once
/**
 * MySQL / MariaDB 过期密码修改辅助。
 *
 * 通过运行时加载的 MySQL C API 连接（带
 * CLIENT_CAN_HANDLE_EXPIRED_PASSWORDS），先尝试
 * `ALTER USER USER() IDENTIFIED BY '...'`，失败后再尝试
 * `SET PASSWORD = '...'`。只供 /api/connections/change_expired_password 使用。
 */
#include <cstdint>
#include <string>

namespace uvcat {

/// 修改指定 MySQL/MariaDB 用户的密码（用于服务端返回密码过期错误后引导修改）。
///
/// 成功返回 true；失败返回 false 并把可展示的错误写入 *err。错误文本会剔除
/// 新旧密码，调用方也可直接返回。空 host 按 127.0.0.1，port 为 0 按 3306。
bool change_mysql_expired_password(const std::string& host, uint16_t port,
                                   const std::string& user,
                                   const std::string& old_password,
                                   const std::string& new_password,
                                   std::string* err);

}  // namespace uvcat
