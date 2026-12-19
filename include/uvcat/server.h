#pragma once
/**
 * Web 层 —— 把 uvcpp_web_app 的路由接到 uvcat 的会话与 DB 后端上。
 *
 * 关键规则（来自 libuvcpp 文档）：
 *   - 所有 handler 跑在事件循环线程上，**不能阻塞**。
 *   - 数据库调用是阻塞的，必须通过 uvcpp_work 挪到工作线程。
 *   - 异步恢复时把 next 按值捕获进闭包，框架据此挂起链。
 */
#include "uvcat/config.h"

#include <string>
#include <vector>

namespace uvcat {

class UvcatServer {
 public:
  explicit UvcatServer(AppConfig cfg);
  ~UvcatServer();

  /// 启动（后台线程跑事件循环）。返回 false 表示启动失败。
  bool start();

  /// 阻塞直到服务停止
  void join();

  /// 请求停止
  void stop();

  /// 服务设置页触发重启：通知主循环优雅停止并退出进程
  bool exit_requested() const;

  /// systemd 托管下重启：主循环优雅停止后取出新的 execv 参数（同一 PID 自替换）
  bool take_restart_exec(std::vector<std::string>* argv);

  const AppConfig& config() const { return cfg_; }

 private:
  class Impl;
  AppConfig cfg_;
  Impl* impl_;
};

}  // namespace uvcat
