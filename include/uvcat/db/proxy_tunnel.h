#pragma once
/**
 * HTTP CONNECT / SOCKS5 代理隧道 —— 对标 Navicat 连接里的 Proxy / HTTP Tunnel。
 *
 * 工作方式：在本机 127.0.0.1 上监听一个临时端口，数据库会话连接到这个本地
 * 端口；每条连接都由 ProxyTunnel 连到代理服务器，完成 HTTP CONNECT 或
 * SOCKS5（无认证 / 用户名口令认证）握手后，双向转发字节到目标数据库地址。
 * 与 SSH 隧道一样，数据库会话看到的 host/port 被换成 127.0.0.1:<local_port>。
 *
 * `ConnectionSpec` 字段：
 *   proxy_type = "http" | "socks5"（空 = 不走代理）
 *   proxy_host / proxy_port / proxy_user / proxy_password
 *
 * 线程模型：`open()` 会先做一次预握手验证代理可达/凭据正确（失败直接返回
 * nullptr），再启动 accept 线程；`close()` 关闭监听与活动连接。`exited()`
 * 表示 accept 循环异常退出（与 SshTunnel 语义一致）。
 */
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "uvcat/types.h"

namespace uvcat {

constexpr const char* kProxyErrorPrefix = "代理隧道建立失败";

/// 校验 ConnectionSpec 的 proxy_* 字段；返回 false 时 *err 为可读原因。
bool validate_proxy_spec(const ConnectionSpec& spec, std::string* err);

class ProxyTunnel {
 public:
  static std::shared_ptr<ProxyTunnel> open(const ConnectionSpec& spec,
                                           const std::string& target_host,
                                           uint16_t target_port,
                                           std::string* err);
  ~ProxyTunnel();

  ProxyTunnel(const ProxyTunnel&) = delete;
  ProxyTunnel& operator=(const ProxyTunnel&) = delete;

  uint16_t local_port() const { return local_port_; }
  bool exited() const;
  std::string error_tail() const;

  void close();

 private:
  struct State {
    std::atomic<bool> stop{false};
    std::atomic<bool> exited{false};
    std::atomic<int> listen_fd{-1};
    mutable std::mutex mu;
    std::vector<int> active_fds;
    std::string error;
    ConnectionSpec spec;
    std::string target_host;
    uint16_t target_port = 0;
  };

  ProxyTunnel() = default;
  static void accept_loop(std::shared_ptr<State> st, uint16_t port);
  static void serve_client(std::shared_ptr<State> st, int client_fd);
  static bool handshake(int fd, const ConnectionSpec& spec,
                        const std::string& host, uint16_t port,
                        std::string* err);

  std::shared_ptr<State> state_;
  uint16_t local_port_ = 0;
  std::atomic<bool> exited_{false};
  std::thread accept_thread_;
  bool closed_ = false;
};

}  // namespace uvcat
