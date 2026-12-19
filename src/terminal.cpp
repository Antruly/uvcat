#include "uvcat/terminal.h"

#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace uvcat {
namespace {

const size_t kMaxCaptureBytes = 262144;  // 每个流最多保留 256 KiB

long long mono_ms() {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count());
}

void set_nonblock(int fd) {
  const int fl = ::fcntl(fd, F_GETFL, 0);
  if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

void append_capped(std::string* dst, const char* data, size_t n, bool* truncated) {
  if (!dst || n == 0) return;
  if (dst->size() >= kMaxCaptureBytes) {
    if (truncated) *truncated = true;
    return;
  }
  const size_t room = kMaxCaptureBytes - dst->size();
  if (n > room) {
    dst->append(data, room);
    if (truncated) *truncated = true;
  } else {
    dst->append(data, n);
  }
}

/// 把管道里当前可读的数据全部读走；返回 false 表示遇到 EOF/错误并应关闭。
bool drain_fd(int fd, std::string* dst, bool* truncated, bool* closed) {
  char buf[8192];
  for (;;) {
    const ssize_t n = ::read(fd, buf, sizeof buf);
    if (n > 0) {
      append_capped(dst, buf, static_cast<size_t>(n), truncated);
      continue;
    }
    if (n == 0) {
      *closed = true;
      return false;
    }
    if (errno == EINTR) continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return true;
    *closed = true;
    return false;
  }
}

}  // namespace

std::string terminal_default_cwd() {
  char buf[PATH_MAX];
  if (::getcwd(buf, sizeof buf)) return std::string(buf);
  return ".";
}

bool terminal_resolve_cwd(const std::string& requested, std::string* out,
                          std::string* error) {
  const std::string target = requested.empty() ? terminal_default_cwd() : requested;
  char resolved[PATH_MAX];
  if (!::realpath(target.c_str(), resolved)) {
    if (error) *error = "工作目录不存在或无法访问: " + requested;
    return false;
  }
  struct stat st;
  if (::stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) {
    if (error) *error = "工作目录不是目录: " + requested;
    return false;
  }
  if (out) *out = std::string(resolved);
  return true;
}

TerminalExecResult run_terminal_command(const std::string& command,
                                        const std::string& cwd,
                                        long long timeout_ms) {
  TerminalExecResult res;
  const long long t0 = mono_ms();

  std::string dir = cwd;
  std::string cwd_err;
  if (dir.empty()) {
    dir = terminal_default_cwd();
  } else if (!terminal_resolve_cwd(dir, &dir, &cwd_err)) {
    res.code = "invalid_cwd";
    res.error = cwd_err;
    res.cwd = cwd;
    res.duration_ms = mono_ms() - t0;
    return res;
  }
  res.cwd = dir;

  int out_pipe[2] = {-1, -1};
  int err_pipe[2] = {-1, -1};
  if (::pipe(out_pipe) != 0) {
    res.code = "exec_failed";
    res.error = std::string("创建 stdout 管道失败: ") + std::strerror(errno);
    res.duration_ms = mono_ms() - t0;
    return res;
  }
  if (::pipe(err_pipe) != 0) {
    res.code = "exec_failed";
    res.error = std::string("创建 stderr 管道失败: ") + std::strerror(errno);
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    res.duration_ms = mono_ms() - t0;
    return res;
  }

  const pid_t pid = ::fork();
  if (pid < 0) {
    res.code = "exec_failed";
    res.error = std::string("fork 失败: ") + std::strerror(errno);
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    ::close(err_pipe[0]); ::close(err_pipe[1]);
    res.duration_ms = mono_ms() - t0;
    return res;
  }

  if (pid == 0) {
    // 独立进程组，超时时整组终止，避免子进程遗留。
    ::setpgid(0, 0);
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    if (::dup2(out_pipe[1], STDOUT_FILENO) < 0 ||
        ::dup2(err_pipe[1], STDERR_FILENO) < 0)
      ::_exit(126);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    const int devnull = ::open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      if (devnull != STDIN_FILENO) ::close(devnull);
    }

    if (!dir.empty() && ::chdir(dir.c_str()) != 0) ::_exit(126);
    ::setenv("TERM", "xterm-256color", 0);

    if (::access("/bin/bash", X_OK) == 0) {
      ::execl("/bin/bash", "bash", "-lc", command.c_str(),
              static_cast<char*>(NULL));
    }
    ::execl("/bin/sh", "sh", "-c", command.c_str(),
            static_cast<char*>(NULL));
    ::_exit(127);
  }

  // 父进程也设置一次 pgid，避免子进程尚未执行 setpgid 就超时的竞态。
  ::setpgid(pid, pid);
  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  set_nonblock(out_pipe[0]);
  set_nonblock(err_pipe[0]);

  int out_fd = out_pipe[0];
  int err_fd = err_pipe[0];
  bool out_closed = false, err_closed = false;
  bool exited = false;
  int status = 0;
  bool timed_out = false;

  const long long deadline =
      timeout_ms > 0 ? mono_ms() + timeout_ms : 0;

  while (true) {
    if (!exited) {
      const pid_t wr = ::waitpid(pid, &status, WNOHANG);
      if (wr == pid) {
        exited = true;
      } else if (wr < 0 && errno == ECHILD) {
        exited = true;
        status = 0;
      }
    }

    // 子进程已退出：尽量把管道里剩余输出读干后结束，避免后台子进程占住
    // 管道导致请求挂到超时。
    if (exited) {
      if (!out_closed) {
        if (!drain_fd(out_fd, &res.stdout_text, &res.stdout_truncated, &out_closed)) {
          ::close(out_fd); out_fd = -1;
        }
      }
      if (!err_closed) {
        if (!drain_fd(err_fd, &res.stderr_text, &res.stderr_truncated, &err_closed)) {
          ::close(err_fd); err_fd = -1;
        }
      }
      break;
    }

    if (deadline > 0 && mono_ms() >= deadline) {
      timed_out = true;
      break;
    }

    struct pollfd fds[2];
    int nfds = 0;
    int out_idx = -1, err_idx = -1;
    if (!out_closed) {
      out_idx = nfds;
      fds[nfds].fd = out_fd;
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      ++nfds;
    }
    if (!err_closed) {
      err_idx = nfds;
      fds[nfds].fd = err_fd;
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      ++nfds;
    }
    if (nfds == 0) {
      // 管道都关了但子进程还在跑：短暂等待，直到退出或超时。
      ::usleep(10000);
      continue;
    }
    int wait_ms = 50;
    if (deadline > 0) {
      const long long remain = deadline - mono_ms();
      if (remain <= 0) continue;
      if (remain < wait_ms) wait_ms = static_cast<int>(remain);
    }
    const int pr = ::poll(fds, static_cast<nfds_t>(nfds), wait_ms);
    if (pr < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (pr == 0) continue;
    if (out_idx >= 0 && fds[out_idx].revents) {
      if (!drain_fd(out_fd, &res.stdout_text, &res.stdout_truncated, &out_closed)) {
        ::close(out_fd); out_fd = -1;
      }
    }
    if (err_idx >= 0 && fds[err_idx].revents) {
      if (!drain_fd(err_fd, &res.stderr_text, &res.stderr_truncated, &err_closed)) {
        ::close(err_fd); err_fd = -1;
      }
    }
  }

  if (timed_out) {
    ::kill(-pid, SIGKILL);
    ::kill(pid, SIGKILL);
    int kill_status = 0;
    while (::waitpid(pid, &kill_status, 0) < 0 && errno == EINTR) {}
    status = kill_status;
    exited = true;
    // 把 kill 后管道里已缓冲的输出也带上。
    if (!out_closed && out_fd >= 0) {
      if (!drain_fd(out_fd, &res.stdout_text, &res.stdout_truncated, &out_closed)) {
        ::close(out_fd); out_fd = -1;
      }
    }
    if (!err_closed && err_fd >= 0) {
      if (!drain_fd(err_fd, &res.stderr_text, &res.stderr_truncated, &err_closed)) {
        ::close(err_fd); err_fd = -1;
      }
    }
  } else if (!exited) {
    // 异常退出循环兜底：等待子进程，避免留下僵尸。
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    exited = true;
  }

  if (out_fd >= 0) ::close(out_fd);
  if (err_fd >= 0) ::close(err_fd);

  if (WIFEXITED(status)) {
    res.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    res.exit_code = 128 + WTERMSIG(status);
  } else {
    res.exit_code = -1;
  }

  res.duration_ms = mono_ms() - t0;
  if (timed_out) {
    res.ok = false;
    res.timed_out = true;
    res.code = "timeout";
    res.error = "命令执行超时（" + std::to_string(timeout_ms) +
                " ms），已终止进程";
    return res;
  }
  res.ok = (res.exit_code == 0);
  if (res.exit_code == 126 || res.exit_code == 127) {
    // 126 = chdir/exec 失败，127 = shell 找不到。保留退出码，不臆造错误。
  }
  return res;
}

}  // namespace uvcat
