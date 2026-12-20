#pragma once
// Windows service CLI entry points (install / uninstall / SCM run).
// Declared only on Windows; the implementations live in src/winservice.cpp.
#ifdef _WIN32

#include <string>

namespace uvcat {

/// True when argv contains --service-run / --service-install / --service-uninstall.
bool win_service_cli_requested(int argc, char** argv);

/// Dispatch the service CLI mode and return the process exit code.
/// Must be called before parse_config() / stdout setup.
int win_service_cli_main(int argc, char** argv);

/// 服务进程内部请求重启（先启动隐藏的 cmd 等待旧进程退出后 sc start uvcat）。
bool request_windows_service_restart(const std::string& data_dir, std::string* err);

}  // namespace uvcat

#endif  // _WIN32
