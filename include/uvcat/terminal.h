#pragma once
/**
 * 终端命令窗口的真实命令执行：fork/exec 调起 shell，分别捕获 stdout/stderr
 * 与退出码，超时则终止整个进程组。只在服务端本机执行，调用方（路由层）负责
 * 身份/权限校验与审计。
 */
#include <string>

namespace uvcat {

struct TerminalExecResult {
  /// 命令正常结束且退出码为 0 时为 true；非零退出码 / 超时 / 启动失败均为 false。
  bool ok = false;
  /// 超时后已 kill 进程组。
  bool timed_out = false;
  /// 进程退出码：正常退出为 exit status（0-255）；被信号终止为 128+signal；
  /// 启动失败 / 未执行时为 -1。
  int exit_code = -1;
  std::string stdout_text;
  std::string stderr_text;
  /// 实际执行目录（绝对路径）。
  std::string cwd;
  long long duration_ms = 0;
  bool stdout_truncated = false;
  bool stderr_truncated = false;
  /// 启动失败 / 参数错误时的错误文本与稳定错误码。
  std::string code;
  std::string error;
};

/// 当前进程工作目录（getcwd）；失败返回 "."。
std::string terminal_default_cwd();

/// 校验并规范化执行目录：目录存在返回 true 并写入绝对路径。
bool terminal_resolve_cwd(const std::string& requested, std::string* out,
                          std::string* error);

/// 通过 /bin/bash -lc（不存在时退回 /bin/sh -c）执行命令。
/// timeout_ms <= 0 视为不限时（路由层会给出默认值与上限）。
TerminalExecResult run_terminal_command(const std::string& command,
                                        const std::string& cwd,
                                        long long timeout_ms);

}  // namespace uvcat
