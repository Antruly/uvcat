#pragma once
// Windows 客户端库发现与错误提示增强。
// 仅在 _WIN32 下编译；Linux/macOS 仍由系统 ld.so / dyld 查找。
#ifdef _WIN32

#include <string>

namespace uvcat {

/// 在启动时按「程序目录 → 各数据库客户端常见安装目录」查找客户端动态库，
/// 通过设置 UVCPP_DB_*_LIBRARY 与 PATH 让 libuvcpp 运行时加载器找到它们。
/// 已有环境变量（用户显式配置）优先，不会被覆盖。
void win_discover_client_libraries();

/// 为「加载 XXX 客户端库失败」补充 Windows 下的配置方法与官方下载地址。
/// 非匹配消息原样返回；已包含指引时不重复追加。
std::string win_augment_client_library_error(const std::string& msg);

}  // namespace uvcat

#endif  // _WIN32
