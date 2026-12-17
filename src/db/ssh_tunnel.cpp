#include "uvcat/db/ssh_tunnel.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>

extern char** environ;

namespace uvcat {

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint64_t kReadyTimeoutMs = 5000;   ///< 等本地端口可连接
constexpr uint64_t kReadyPollMs = 200;
constexpr uint64_t kTermGraceMs = 3000;      ///< SIGTERM 之后等多久 SIGKILL
constexpr size_t kStderrKeep = 8 * 1024;     ///< 只留尾部，避免无限吃内存

/// 进程内已登记的本地端口。探测与真正 bind 之间有窗口期，靠这张表挡住
/// 并发建隧道时挑中同一个端口。
std::mutex g_port_mu;
std::set<uint16_t> g_ports;
uint16_t g_last_port = kSshLocalPortMin;

bool port_available_locked(uint16_t p) {
  if (g_ports.count(p)) return false;
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;
  // SO_REUSEADDR 只影响 TIME_WAIT；对 LISTEN 中的端口 bind 仍会失败。
  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(p);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const bool free = ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
  ::close(fd);
  return free;
}

/// 从 20000–30000 里挑一个空闲端口并登记。失败返回 0。
uint16_t reserve_local_port() {
  std::lock_guard<std::mutex> lk(g_port_mu);
  const uint16_t span = kSshLocalPortMax - kSshLocalPortMin + 1;
  for (uint16_t i = 0; i < span; ++i) {
    uint16_t p = static_cast<uint16_t>(
        kSshLocalPortMin + ((g_last_port - kSshLocalPortMin + i) % span));
    if (!port_available_locked(p)) continue;
    g_ports.insert(p);
    g_last_port = static_cast<uint16_t>(p + 1 > kSshLocalPortMax
                                            ? kSshLocalPortMin
                                            : p + 1);
    return p;
  }
  return 0;
}

void release_local_port(uint16_t p) {
  if (!p) return;
  std::lock_guard<std::mutex> lk(g_port_mu);
  g_ports.erase(p);
}

bool is_host_char(char c) {
  const unsigned char u = static_cast<unsigned char>(c);
  return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
         (u >= '0' && u <= '9') || c == '.' || c == '_' || c == '@' ||
         c == ':' || c == '-';
}

bool has_control(const std::string& s) {
  for (unsigned char c : s) {
    if (c < 0x20 || c == 0x7f) return true;
  }
  return false;
}

/// `-o` 允许的选项名。能执行命令的一律不在表里：ProxyCommand、
/// LocalCommand、KnownHostsCommand、Match exec、Include 之类。
bool allowed_o_option(const std::string& name) {
  static const char* const kAllowed[] = {
      "ConnectTimeout",       "ConnectionAttempts",
      "ServerAliveInterval",  "ServerAliveCountMax",
      "StrictHostKeyChecking", "UserKnownHostsFile",
      "GlobalKnownHostsFile", "IdentitiesOnly",
      "PreferredAuthentications", "PubkeyAuthentication",
      "TCPKeepAlive",         "Compression",
      "AddressFamily",        "BindAddress",
      "Ciphers",              "MACs",
      "KexAlgorithms",        "HostKeyAlgorithms",
      "LogLevel",             "IPQoS",
  };
  for (const char* a : kAllowed) {
    if (name == a) return true;
  }
  return false;
}

/// 解析并校验一条额外参数。规则：
///   - `-oOpt=Val` / `-o Opt=Val`；选项名走白名单；
///   - `-i<path>` / `-F<path>` / `-J<spec>`，其后必须跟内容；
///   - 值里不允许空白与控制字符。
bool check_extra_arg(const std::string& a, std::string* err) {
  if (a.size() < 2) {
    if (err) *err = "ssh_extra_args 里有空参数";
    return false;
  }
  const char flag = a[1];
  std::string rest = a.substr(2);
  if (flag != 'o' && flag != 'i' && flag != 'F' && flag != 'J') {
    if (err) {
      *err = "ssh_extra_args 只允许 -o / -i / -F / -J 开头的参数，拒绝: " + a;
    }
    return false;
  }
  if (has_control(rest)) {
    if (err) *err = "ssh_extra_args 参数里不能有控制字符";
    return false;
  }
  if (flag == 'o') {
    // `-o` 与选项之间允许一个空格
    if (!rest.empty() && rest.front() == ' ') rest.erase(0, 1);
    const size_t eq = rest.find('=');
    std::string name = eq == std::string::npos ? rest : rest.substr(0, eq);
    name.erase(std::remove(name.begin(), name.end(), ' '), name.end());
    if (name.empty()) {
      if (err) *err = "ssh_extra_args 里的 -o 缺少选项名";
      return false;
    }
    if (!allowed_o_option(name)) {
      if (err) *err = "ssh_extra_args 里的 -o 选项不被允许: " + name;
      return false;
    }
    return true;
  }
  if (!rest.empty() && rest.front() == ' ') rest.erase(0, 1);
  if (rest.empty()) {
    if (err) *err = "ssh_extra_args 参数缺少取值: " + a;
    return false;
  }
  if (rest.find(' ') != std::string::npos ||
      rest.find('\t') != std::string::npos) {
    if (err) *err = "ssh_extra_args 参数取值里不能有空白: " + a;
    return false;
  }
  return true;
}

/// 非阻塞地试连一次 127.0.0.1:port。连接成功返回 true。
bool probe_connect(uint16_t port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;
  const int flags = ::fcntl(fd, F_GETFL, 0);
  ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
  if (rc != 0 && errno == EINPROGRESS) {
    pollfd p{fd, POLLOUT, 0};
    rc = ::poll(&p, 1, 300);
    if (rc > 0) {
      int soerr = 0;
      socklen_t len = sizeof soerr;
      ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len);
      rc = soerr == 0 ? 0 : -1;
    } else {
      rc = -1;
    }
  }
  ::close(fd);
  return rc == 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// 校验
// ---------------------------------------------------------------------------
bool validate_ssh_spec(const ConnectionSpec& spec, std::string* err) {
  auto fail = [err](const std::string& msg) {
    if (err) *err = msg;
    return false;
  };
  if (!spec.has_ssh()) return true;

  if (spec.kind == DbKind::SQLite) {
    return fail("SQLite 没有网络端口，不能走 SSH 隧道");
  }
  if (spec.ssh_host.size() > 255) return fail("ssh_host 过长");
  for (char c : spec.ssh_host) {
    if (!is_host_char(c)) {
      return fail("ssh_host 含非法字符（只允许 [A-Za-z0-9._@:-]）");
    }
  }
  if (spec.ssh_host == "-") return fail("ssh_host 不能是 -");
  if (spec.ssh_port > 65535) return fail("ssh_port 超出 1-65535");
  if (spec.ssh_user.size() > 128) return fail("ssh_user 过长");
  for (char c : spec.ssh_user) {
    if (!is_host_char(c)) {
      return fail("ssh_user 含非法字符（只允许 [A-Za-z0-9._@:-]）");
    }
  }
  if (!spec.ssh_key.empty()) {
    if (spec.ssh_key.size() > 4096) return fail("ssh_key 路径过长");
    if (has_control(spec.ssh_key) ||
        spec.ssh_key.find(' ') != std::string::npos ||
        spec.ssh_key.find('\t') != std::string::npos) {
      return fail("ssh_key 只允许路径，不能含空白或控制字符");
    }
  }
  // 数据库目标地址：隧道里要写进 `-L`，必须是 host:port 形式。
  if (spec.host.empty() || spec.effective_port() == 0) {
    return fail("SSH 隧道需要数据库的 host 与 port");
  }
  for (char c : spec.host) {
    if (!is_host_char(c)) {
      return fail("数据库 host 含非法字符（只允许 [A-Za-z0-9._@:-]）");
    }
  }
  for (const auto& a : spec.ssh_extra_args) {
    if (!check_extra_arg(a, err)) return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// SshTunnel
// ---------------------------------------------------------------------------
SshTunnel::SshTunnel(uint16_t local_port) : local_port_(local_port) {}

SshTunnel::~SshTunnel() { close(); }

std::shared_ptr<SshTunnel> SshTunnel::open(const ConnectionSpec& spec,
                                           std::string* err) {
  if (!validate_ssh_spec(spec, err)) return nullptr;

  const uint16_t port = reserve_local_port();
  if (!port) {
    if (err) *err = "没有可用的本地端口（20000-30000 已占满）";
    return nullptr;
  }

  auto self = std::shared_ptr<SshTunnel>(new SshTunnel(port));
  if (!self->spawn(spec, err)) {
    self->close();
    return nullptr;
  }

  // 等 ssh 把转发建起来：端口能连上才算就绪。ssh 提前退出（认证失败、
  // 端口被占）时立刻失败，不空等满 5 秒。
  const auto deadline = Clock::now() + std::chrono::milliseconds(kReadyTimeoutMs);
  while (Clock::now() < deadline) {
    if (self->exited()) break;
    if (probe_connect(port)) {
      if (self->exited()) break;   // 连接同时进程退了：不算就绪
      return self;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(kReadyPollMs));
  }

  const bool was_exited = self->exited();
  self->close();                    // 先收尾，stderr 才读全
  std::string tail = self->stderr_tail(500);
  if (err) {
    if (tail.empty()) {
      *err = was_exited ? "ssh 进程提前退出（没有 stderr 输出）"
                        : "等待本地端口就绪超时";
    } else {
      *err = tail;
    }
  }
  return nullptr;
}

bool SshTunnel::spawn(const ConnectionSpec& spec, std::string* err) {
  const uint16_t ssh_port = spec.ssh_port ? spec.ssh_port : 22;

  std::vector<std::string> args;
  args.push_back("ssh");
  args.push_back("-N");
  args.push_back("-L");
  args.push_back("127.0.0.1:" + std::to_string(local_port_) + ":" +
                 spec.host + ":" + std::to_string(spec.effective_port()));
  args.push_back("-p");
  args.push_back(std::to_string(ssh_port));
  args.push_back("-o");
  args.push_back("BatchMode=yes");
  args.push_back("-o");
  args.push_back("ExitOnForwardFailure=yes");
  args.push_back("-o");
  args.push_back("ServerAliveInterval=15");
  args.push_back("-o");
  args.push_back("StrictHostKeyChecking=accept-new");
  args.push_back("-o");
  args.push_back("ConnectTimeout=10");
  if (!spec.ssh_key.empty()) {
    // 显式指定了 key 就只用它（否则 ssh 还会尝试 ~/.ssh 下的默认身份，
    // 传错 key 路径也能静默连上；IdentitiesOnly 让校验结果符合预期）。
    args.push_back("-o");
    args.push_back("IdentitiesOnly=yes");
    args.push_back("-i");
    args.push_back(spec.ssh_key);
  }
  for (const auto& a : spec.ssh_extra_args) args.push_back(a);
  std::string dest;
  if (!spec.ssh_user.empty()) dest = spec.ssh_user + "@";
  dest += spec.ssh_host;
  args.push_back(dest);

  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);

  int err_pipe[2];
  if (::pipe2(err_pipe, O_CLOEXEC) != 0) {
    if (err) *err = std::string("pipe 失败: ") + std::strerror(errno);
    return false;
  }

  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_adddup2(&fa, err_pipe[1], 2);

  pid_t pid = -1;
  const int rc = ::posix_spawnp(&pid, "ssh", &fa, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&fa);
  ::close(err_pipe[1]);
  if (rc != 0) {
    ::close(err_pipe[0]);
    if (err) {
      *err = std::string("无法启动 ssh: ") + std::strerror(rc) +
             "（请确认 PATH 里有 ssh 客户端）";
    }
    return false;
  }

  pid_ = pid;
  stderr_fd_ = err_pipe[0];
  monitor_started_ = true;
  monitor_ = std::thread([this]() { monitor_loop(); });
  return true;
}

void SshTunnel::monitor_loop() {
  std::string buf;
  buf.resize(4096);
  bool reading = true;
  bool reaped = false;
  int status = 0;

  while (true) {
    if (reading) {
      pollfd p{stderr_fd_, POLLIN, 0};
      const int pr = ::poll(&p, 1, 200);
      if (pr > 0) {
        const ssize_t n = ::read(stderr_fd_, &buf[0], buf.size());
        if (n > 0) {
          append_stderr(buf.data(), static_cast<size_t>(n));
        } else if (n == 0) {
          reading = false;
        } else if (errno != EINTR && errno != EAGAIN) {
          reading = false;
        }
      }
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    if (!reaped) {
      pid_t got = -1;
      do {
        got = ::waitpid(pid_, &status, WNOHANG);
      } while (got == -1 && errno == EINTR);
      if (got == pid_) reaped = true;
      if (got == -1 && errno == ECHILD) reaped = true;  // 已被别人收走
    }

    if (reaped && reading) {
      // 进程退出后把管道里剩下的读完（最多 1 秒），避免丢掉最后几行报错。
      const auto drain_deadline =
          Clock::now() + std::chrono::milliseconds(1000);
      while (Clock::now() < drain_deadline) {
        pollfd p{stderr_fd_, POLLIN, 0};
        if (::poll(&p, 1, 50) <= 0) break;
        const ssize_t n = ::read(stderr_fd_, &buf[0], buf.size());
        if (n <= 0) break;
        append_stderr(buf.data(), static_cast<size_t>(n));
      }
      reading = false;
    }
    if (reaped && !reading) break;
  }

  if (stderr_fd_ >= 0) {
    ::close(stderr_fd_);
    stderr_fd_ = -1;
  }

  {
    std::lock_guard<std::mutex> lk(mu_);
    exit_status_ = WIFEXITED(status) ? WEXITSTATUS(status) : 0;
    term_signal_ = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    exited_.store(true, std::memory_order_release);
  }
  cv_.notify_all();
}

void SshTunnel::append_stderr(const char* data, size_t len) {
  std::lock_guard<std::mutex> lk(mu_);
  stderr_buf_.append(data, len);
  if (stderr_buf_.size() > kStderrKeep) {
    stderr_buf_.erase(0, stderr_buf_.size() - kStderrKeep);
  }
}

std::string SshTunnel::stderr_tail(size_t max_bytes) const {
  std::lock_guard<std::mutex> lk(mu_);
  if (max_bytes == 0 || stderr_buf_.size() <= max_bytes) return stderr_buf_;
  return stderr_buf_.substr(stderr_buf_.size() - max_bytes);
}

void SshTunnel::close() {
  std::unique_lock<std::mutex> lk(mu_);
  if (closed_) return;
  closed_ = true;
  const int pid = pid_;
  lk.unlock();

  if (pid > 0 && !exited()) {
    ::kill(pid, SIGTERM);
    std::unique_lock<std::mutex> wait_lk(mu_);
    cv_.wait_for(wait_lk, std::chrono::milliseconds(kTermGraceMs),
                 [this]() { return exited_.load(); });
    if (!exited()) {
      wait_lk.unlock();
      ::kill(pid, SIGKILL);
      std::unique_lock<std::mutex> hard_lk(mu_);
      cv_.wait_for(hard_lk, std::chrono::milliseconds(2000),
                   [this]() { return exited_.load(); });
    }
  }

  if (monitor_started_ && monitor_.joinable()) monitor_.join();

  lk.lock();
  const uint16_t port = local_port_;
  local_port_ = 0;
  lk.unlock();
  release_local_port(port);
}

}  // namespace uvcat
