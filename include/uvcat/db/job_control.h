#pragma once
/**
 * 备份 / 压缩等可暂停任务的协作式控制。
 *
 * - 进程内任务在表/行/64KiB 循环里调用 checkpoint()：暂停时阻塞，
 *   取消时返回 false。
 * - 外部工具把子进程放进独立进程组并 register_child(pid)：
 *   pause()/resume()/cancel() 直接对进程组发 SIGSTOP/SIGCONT/SIGTERM。
 */
#include <condition_variable>
#include <csignal>
#include <mutex>
#include <stdint.h>
#include <string>
#include <sys/types.h>
#include <unistd.h>

namespace uvcat {

/// 服务端任务的统一进度结构（会原样写入 job JSON）。
struct TaskProgress {
  int percent = -1;              ///< 0..100，算不出为 -1
  std::string phase;             ///< preparing / backup / compressing / done
  std::string message;
  std::string current_table;
  uint64_t processed_bytes = 0;
  uint64_t total_bytes = 0;
  uint64_t tables_done = 0;
  uint64_t tables_total = 0;
  uint64_t rows_done = 0;
  uint64_t rows_total = 0;
};

class JobControl {
 public:
  JobControl() {}

  void pause() {
    std::lock_guard<std::mutex> lk(mu_);
    if (cancelled_ || finished_) return;
    paused_ = true;
    if (child_pid_ > 0) ::kill(-child_pid_, SIGSTOP);
  }

  void resume() {
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (cancelled_ || finished_) return;
      paused_ = false;
      if (child_pid_ > 0) ::kill(-child_pid_, SIGCONT);
    }
    cv_.notify_all();
  }

  void cancel() {
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (finished_) return;
      cancelled_ = true;
      paused_ = false;
      if (child_pid_ > 0) {
        ::kill(-child_pid_, SIGTERM);
        // 暂停中的进程收到 SIGTERM 可能不处理，继续后再投递；随后 worker
        // 在超时后会升级为 SIGKILL。
        ::kill(-child_pid_, SIGCONT);
      }
    }
    cv_.notify_all();
  }

  void finish() {
    {
      std::lock_guard<std::mutex> lk(mu_);
      finished_ = true;
      paused_ = false;
      child_pid_ = 0;
    }
    cv_.notify_all();
  }

  bool is_paused() const {
    std::lock_guard<std::mutex> lk(mu_);
    return paused_;
  }

  bool is_cancelled() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cancelled_;
  }

  /// 协作式检查点：暂停时阻塞等待继续；返回 false 表示已取消。
  bool checkpoint() {
    std::unique_lock<std::mutex> lk(mu_);
    while (paused_ && !cancelled_) cv_.wait(lk);
    return !cancelled_;
  }

  void register_child(pid_t pid) {
    std::lock_guard<std::mutex> lk(mu_);
    child_pid_ = pid;
    if (pid <= 0 || finished_) return;
    if (cancelled_) {
      ::kill(-pid, SIGTERM);
      ::kill(-pid, SIGCONT);
    } else if (paused_) {
      ::kill(-pid, SIGSTOP);
    }
  }

  void clear_child(pid_t pid) {
    std::lock_guard<std::mutex> lk(mu_);
    if (child_pid_ == pid) child_pid_ = 0;
  }

  void signal_child_group(int sig) {
    std::lock_guard<std::mutex> lk(mu_);
    if (child_pid_ > 0) ::kill(-child_pid_, sig);
  }

 private:
  mutable std::mutex mu_;
  std::condition_variable cv_;
  bool paused_ = false;
  bool cancelled_ = false;
  bool finished_ = false;
  pid_t child_pid_ = 0;
};

}  // namespace uvcat
