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
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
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

class TaskHistory;

/// 一个定时备份任务
struct ScheduleTask {
  std::string  id;             ///< 服务端生成，形如 s1
  std::string  name;
  std::string  kind;           ///< schema | dump_sql | native
  ConnectionSpec connection;
  std::string  schema;         ///< 为空时回落到 connection.database
  std::string  out_dir;
  int          interval_sec = 60;  ///< 旧字段：秒间隔；结构化 interval 同时回显总秒数
  /// 结构化调度字段（mode 为空的历史任务按 interval_sec 周期执行）
  std::string  mode;               ///< interval | weekly | date
  long long    interval_value = 0; ///< 间隔数值
  std::string  interval_unit;      ///< second | minute | hour | day
  int          max_runs = 0;       ///< 次数上限，0 = 无限
  int          runs_done = 0;      ///< 定时触发已执行次数（manual 不计数）
  std::vector<int> weekdays;       ///< 1=周一 .. 7=周日
  std::string  time;               ///< "HH:MM:SS"（本地时区）
  std::string  date;               ///< "YYYY-MM-DD"（本地日期）
  int64_t      next_due = 0;       ///< 下次到期 epoch 秒；0 = 不再调度
  bool         enabled = true;
  std::string  format;         ///< native 格式，空 = sql_dump；export/import 格式
  std::string  sql;            ///< query / export：要执行的 SQL
  std::string  table;          ///< export(sql) / import：表名
  std::string  file;           ///< import：服务端文件路径
  std::string  target_schema;  ///< sync_data / sync_structure / transfer：目标 schema
  std::string  template_name;  ///< transfer_template：已保存的传输模板名
  ConnectionSpec target;       ///< sync/transfer 的目标连接
  bool         has_target = false;
  bool         include_deletes = false;  ///< sync_data：是否删除目标多余行
  bool         include_drops = false;    ///< sync_structure：是否删除多余对象
  bool         has_header = true;        ///< import csv/txt：首行是否表头
  std::string  last_run;       ///< ISO8601（UTC）
  std::string  last_status;    ///< "" | running | ok | error | skipped
  std::string  last_error;

  bool has_password() const { return !connection.password.empty(); }
};

class ScheduleService {
 public:
  /// loop 用于 uvcpp_work 投递；post 把函数投到 loop 线程（停机收尾用）。
  /// `runs` 非空时每次运行结束追加一条任务运行历史（可空 = 不记录）。
  ScheduleService(uvcpp::uvcpp_loop* loop, std::string data_dir,
                  std::function<void(std::function<void()>)> post,
                  TaskHistory* runs = nullptr);
  ~ScheduleService();

  ScheduleService(const ScheduleService&) = delete;
  ScheduleService& operator=(const ScheduleService&) = delete;

  /// 读 schedules.json；文件不存在视为空列表。解析失败返回 false。
  bool load(std::string* err);

  /// 在 loop 线程上启动巡检定时器。重复调用无副作用。
  bool start_timer();
  /// 真正停定时器必须在 loop 线程上做；这里只是标记，由 loop 线程收尾。
  void request_stop();
  /// 等所有在途任务（工作线程里的 execute/finish）结束。析构里也会调；
  /// 显式调用可以让调用方在成员销毁前等待，便于排查。幂等、带超时保护。
  void wait_idle();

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
    bool         running = false;
  };

  std::string snapshot_locked() const;
  void persist_async();
  /// 同步落盘：改完就写，写完才返回。add/remove/enable 用这个 ——
  /// 客户端收到 200 之后立刻被 kill 也得能在文件里看到（异步版会输掉这个竞态）。
  bool persist_sync();
  void dispatch(const ScheduleTask& task);
  /// 与 dispatch 相同，但指定触发来源（timer / manual），用于运行历史。
  void dispatch_with_source(const ScheduleTask& task,
                            const std::string& source);
  void tick();

  static void execute(ScheduleService* self, const ScheduleTask& task,
                      std::string* status, std::string* error,
                      std::string* output);
  void finish(const std::string& id, const std::string& status,
              const std::string& error, const std::string& source,
              const std::string& started_ts, uint64_t duration_ms,
              const std::string& output);

  uvcpp::uvcpp_loop*  loop_;
  std::string         data_dir_;
  std::string         file_path_;
  std::function<void(std::function<void()>)> post_;
  uvcpp::uvcpp_timer* timer_ = nullptr;
  TaskHistory*        runs_ = nullptr;   ///< 运行历史（可空）

  mutable std::mutex  mu_;              ///< 护 entries_ 与 next_id_
  std::vector<Entry>  entries_;
  uint64_t            next_id_ = 0;

  std::atomic<bool>   stopping_{false};

  /// 工作线程 / 延迟到达的完成回调需要的状态。
  ///
  /// 为什么不能放在 ScheduleService 自身：worker（execute + finish）与
  /// uvcpp_work 的 after_work 回调（persist_async）都是异步的，退出时
  /// `~UvcatServer` 可能在它们跑完之前就把 Impl 删了 —— 这时回调访问
  /// `this` 就是 heap-use-after-free（ASAN 实测：finish() 读已释放的
  /// entries_；after_work 里的 persist_async() 读已释放的 snapshot）。
  /// 把在途计数、存活标记、持久化代次全放这份 shared 状态里，回调只持
  /// 有它的 shared_ptr 副本；`alive=false` 之后回调安全地 no-op。
  struct Shared {
    std::mutex              inflight_mu;
    std::condition_variable inflight_cv;
    size_t                  inflight = 0;
    std::atomic<bool>       alive;
    std::mutex              persist_mu;   ///< 护 gen / written_gen 与文件写
    uint64_t                gen = 0;
    uint64_t                written_gen = 0;
    std::string             file_path;
    Shared() : alive(true) {}
  };
  std::shared_ptr<Shared> shared_;
};

}  // namespace uvcat
