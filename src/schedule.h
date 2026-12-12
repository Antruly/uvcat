#pragma once
/**
 * 定时备份调度器。
 *
 * 设计要点
 * --------
 *   - 任务存 <data-dir>/schedules.json，权限 0600（内含连接口令）；
 *     写入走「先写 .tmp 再 rename」，不会留下写了一半的文件。
 *   - 连接是内存注册表，进程重启即失效，所以任务里带一份完整的
 *     ConnectionSpec（与 /api/connect 同构），到点自己建连接。
 *   - 到点触发时把活投给 uvcpp_work 的工作线程；事件循环线程只做
 *     内存操作（查表、改状态、投递），不碰数据库、不读写文件。
 *   - 同一任务上一次还没跑完时，本次直接跳过，并把 skipped 记进
 *     last_status。
 *
 * 时间基准是 epoch 秒。巡检定时器每 500ms 走一拍，只比对 next_due，
 * 不做任何 I/O。
 */
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "uvcat/types.h"

namespace uvcpp {
class uvcpp_loop;
class uvcpp_timer;
class uvcpp_work;
}  // namespace uvcpp

namespace uvcat {

/// 一个定时备份任务
struct ScheduleTask {
  std::string  id;             ///< 服务端生成，形如 s1
  std::string  name;
  std::string  kind;           ///< schema | dump_sql | native
  ConnectionSpec connection;
  std::string  schema;         ///< 为空时回落到 connection.database
  std::string  out_dir;
  int          interval_sec = 60;
  bool         enabled = true;
  std::string  format;         ///< native 格式，空 = sql_dump
  std::string  last_run;       ///< ISO8601（UTC）
  std::string  last_status;    ///< "" | running | ok | error | skipped
  std::string  last_error;

  bool has_password() const { return !connection.password.empty(); }
};

class ScheduleService {
 public:
  /// loop 用于 uvcpp_work 投递；post 把函数投到 loop 线程（停机收尾用）。
  ScheduleService(uvcpp::uvcpp_loop* loop, std::string data_dir,
                  std::function<void(std::function<void()>)> post);
  ~ScheduleService();

  ScheduleService(const ScheduleService&) = delete;
  ScheduleService& operator=(const ScheduleService&) = delete;

  /// 读 schedules.json；文件不存在视为空列表。解析失败返回 false。
  bool load(std::string* err);

  /// 在 loop 线程上启动巡检定时器。重复调用无副作用。
  bool start_timer();
  /// 真正停定时器必须在 loop 线程上做；这里只是标记，由 loop 线程收尾。
  void request_stop();

  /// 以下接口都只能在 loop 线程上调用（路由 handler / 定时器回调）。
  std::string add(const ScheduleTask& task, std::string* err);
  bool remove(const std::string& id, std::string* err);
  bool set_enabled(const std::string& id, bool enabled, std::string* err);
  bool run_now(const std::string& id, std::string* err);
  std::vector<ScheduleTask> list() const;

  std::string path() const { return file_path_; }

 private:
  struct Entry {
    ScheduleTask task;
    int64_t      next_due = 0;   ///< epoch 秒；0 = 还没算过
    bool         running = false;
  };

  std::string snapshot_locked() const;
  void persist_async();
  /// 同步落盘：改完就写，写完才返回。add/remove/enable 用这个 ——
  /// 客户端收到 200 之后立刻被 kill 也得能在文件里看到（异步版会输掉这个竞态）。
  bool persist_sync();
  void dispatch(const ScheduleTask& task);
  void tick();

  static void execute(ScheduleService* self, const ScheduleTask& task,
                      std::string* status, std::string* error);
  void finish(const std::string& id, const std::string& status,
              const std::string& error);

  uvcpp::uvcpp_loop*  loop_;
  std::string         data_dir_;
  std::string         file_path_;
  std::function<void(std::function<void()>)> post_;
  uvcpp::uvcpp_timer* timer_ = nullptr;

  mutable std::mutex  mu_;              ///< 护 entries_ 与 next_id_
  std::vector<Entry>  entries_;
  uint64_t            next_id_ = 0;

  std::mutex          persist_mu_;      ///< 护 gen_ / written_gen_ 与文件写
  uint64_t            gen_ = 0;
  uint64_t            written_gen_ = 0;

  std::atomic<bool>   stopping_{false};
};

}  // namespace uvcat
