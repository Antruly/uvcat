#pragma once
/**
 * SSH 隧道 —— 用系统自带的 `ssh` 子进程转发数据库端口。
 *
 * 为什么不起 libssh2
 * ------------------
 * 本机没有 libssh2 开发头，而 OpenSSH 客户端在每台部署机上都有；与其把
 * 协议自己写一遍，不如直接借它。行为上等价于
 *
 *     ssh -N -L 127.0.0.1:<lp>:<db_host>:<db_port> ... <user>@<ssh_host>
 *
 * 几条硬约束
 * ----------
 *   - **只做免密钥登录**：所有 `ssh` 调用都带 `-o BatchMode=yes`，不做任何
 *     口令交互；认证失败时错误文本里会明确写「请配置免密钥登录」。
 *   - **端口由系统分配**：从 20000–30000 里挑一个当前真的能 `bind` 的端口，
 *     不写死。选中的端口在进程内登记，避免两个隧道同时抢同一个。
 *   - **不留僵尸**：每个隧道配一条守护线程，唯一的 `waitpid` 在它里面；
 *     `close()` 走 SIGTERM → 3s → SIGKILL，然后等守护线程收尾。
 *   - **stderr 带回来**：ssh 的诊断信息写在 stderr，建隧道失败时把尾部
 *     500 字节拼进错误文本，前端能看到 `Permission denied` 这类原始报错。
 *
 * 线程模型：`open()` / `close()` 都是阻塞的，只能在 `uvcpp_work` 的工作线程
 * 上调用；`exited()` 是原子读，事件循环线程可以安全调用。
 *
 * 实现没有用 `uv_spawn`：libuvcpp 把 libuv 的符号藏进了 `libuvcpp.so`
 * （`uv_spawn` 是本地符号，外部取不到），而它导出的 `uvcpp_process` 包装
 * 又不支持给子进程接 stdio 管道 —— 拿不到 ssh 的 stderr。所以这里和
 * `native_backup.cpp` 一样用 `posix_spawn` + `pipe`，进程回收自己负责。
 */
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "uvcat/types.h"

namespace uvcat {

/// 隧道本地端口范围（含两端）。验收脚本按同一区间断言。
inline constexpr uint16_t kSshLocalPortMin = 20000;
inline constexpr uint16_t kSshLocalPortMax = 30000;

/// 建立失败时错误文本的前缀；路由层据此把 `code` 标成 `ssh_failed`
/// （而不是误判成数据库认证失败）。
inline constexpr const char* kSshErrorPrefix = "SSH 隧道建立失败";

/// 校验 `ConnectionSpec` 里的 ssh_* 字段与数据库目标地址。
///
/// 规则：
///   - `ssh_host` / `ssh_user` 只允许 `[A-Za-z0-9._@:-]`（IPv6 字面量也落在这里）；
///   - 数据库目标端口不能为 0（SQLite 没有端口）；
///   - `ssh_key` 非空时只允许路径安全字符，不允许空白与控制字符；
///   - `ssh_extra_args` 只允许 `-o` / `-i` / `-F` / `-J` 四种形式；`-o` 的选项名
///     另有一张白名单（`ProxyCommand` / `LocalCommand` / `KnownHostsCommand`
///     等能执行命令的选项一律拒绝）。值里不允许控制字符。
///
/// 返回 false 时 `*err` 是可直接回给用户的中文原因。
bool validate_ssh_spec(const ConnectionSpec& spec, std::string* err);

/// 一条已建立的 SSH 隧道。由 `open()` 创建；析构即 `close()`。
class SshTunnel {
 public:
  /// 建立隧道并等到本地端口可连接（最多 5 秒）。
  ///
  /// 成功返回对象；失败返回 nullptr 并写 `*err`（不含 `kSshErrorPrefix`，
  /// 调用方负责拼）。失败路径上不会留下 ssh 进程。
  static std::shared_ptr<SshTunnel> open(const ConnectionSpec& spec,
                                         std::string* err);

  ~SshTunnel();

  SshTunnel(const SshTunnel&) = delete;
  SshTunnel& operator=(const SshTunnel&) = delete;

  uint16_t local_port() const { return local_port_; }
  int pid() const { return pid_; }

  /// ssh 进程是否已经退出（被外部 kill、网络断开导致自行退出等）。
  /// 原子读，事件循环线程可用。
  bool exited() const { return exited_.load(std::memory_order_acquire); }

  /// stderr 尾部；`max_bytes` 为 0 表示全部（内部最多留 8 KiB）。
  std::string stderr_tail(size_t max_bytes) const;

  /// SIGTERM → 等 3s → SIGKILL，回收子进程并释放端口。幂等，可重复调用。
  void close();

 private:
  explicit SshTunnel(uint16_t local_port);
  bool spawn(const ConnectionSpec& spec, std::string* err);
  void monitor_loop();
  void append_stderr(const char* data, size_t len);

  uint16_t local_port_ = 0;
  int pid_ = -1;
  int stderr_fd_ = -1;

  mutable std::mutex mu_;          ///< 护 stderr_buf_ / exit_* / closed_ 与等待
  std::condition_variable cv_;     ///< 进程退出时唤醒 close()
  std::string stderr_buf_;         ///< 只保留尾部，上限 8 KiB
  std::atomic<bool> exited_{false};
  int exit_status_ = 0;
  int term_signal_ = 0;

  std::thread monitor_;
  bool monitor_started_ = false;
  bool closed_ = false;
};

/// 供路由层在 `create()` 之后回给前端。
struct SshTunnelInfo {
  uint16_t local_port = 0;
  int ssh_pid = 0;
  bool valid() const { return local_port != 0; }
};

}  // namespace uvcat
