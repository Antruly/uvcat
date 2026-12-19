#pragma once
/**
 * 任务运行历史 —— 每次定时任务 / 手动 run_now 的执行记录。
 *
 * 与 `QueryHistory` 的区别：查询历史记的是**用户查询**，这里记的是**调度
 * 任务的每次运行**（成功 / 失败 / 因上一次未结束而跳过）。`schedules.json`
 * 里每个任务只有最后一次 `last_run/last_status/last_error`，要回答
 * 「昨晚 3 点那次备份为什么失败」就得有历次记录，这就是本模块。
 *
 * 设计要点
 * --------
 *   - 落盘 `<data-dir>/task_runs.jsonl`，每行一条 JSON，追加写、0600。
 *   - 内存环形缓冲，容量 `--task-history-size`（默认 500，0 = 不记录）。
 *   - 启动时**只从文件尾部倒读**最后 capacity 行，不把整个文件读进内存。
 *     文件超过 8 MiB 时启动顺手压实一次（把最后 capacity 行原子重写成新
 *     文件），避免长期运行无限增长。
 *   - `id` = 该行在文件里的起始字节偏移 + 1（与查询历史同一套办法），
 *     稳定、唯一、随写入单调递增，`before_id` 翻页直接用。
 *   - 所有方法同步、内部加锁；`record()` 在工作线程（任务结束后）调用，
 *     路由在工作线程里读。
 */
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace uvcat {

/// 一次任务运行
struct TaskRunRecord {
  uint64_t    id = 0;           ///< 稳定 id（jsonl 行的起始偏移 + 1）
  std::string ts;               ///< 开始时间，ISO-8601 UTC 毫秒精度
  uint64_t    duration_ms = 0;  ///< 耗时
  std::string task_id;          ///< s1 / s2 …
  std::string task_name;        ///< 任务显示名
  std::string kind;             ///< schema | dump_sql | native
  std::string schema;
  std::string status;           ///< ok | error | skipped
  std::string error;            ///< status=error 时的原因
  std::string source;           ///< timer（定时触发）/ manual（run_now）
  std::string output;           ///< 产物路径或目录（拿不到时为空）
};

/// `GET /api/tasks/runs` 的过滤条件
struct TaskRunFilter {
  std::string task_id;          ///< 精确匹配
  std::string status;           ///< ok / error / skipped
  std::string source;           ///< timer / manual
  bool        has_before_id = false;
  uint64_t    before_id = 0;    ///< 只返回 id < before_id 的记录
  size_t      limit = 50;
  size_t      offset = 0;       ///< 旧式分页；与 before_id 同用时在过滤后偏移
};

class TaskHistory {
 public:
  TaskHistory(std::string data_dir, size_t capacity);

  TaskHistory(const TaskHistory&) = delete;
  TaskHistory& operator=(const TaskHistory&) = delete;

  /// 读盘。文件不存在视为空历史。返回 false 只在「文件打不开」等硬错误时
  /// 发生；坏行只计数，写入 `warn`。
  bool load(std::string* warn);

  /// 追加一条（写盘 + 入内存环形缓冲）。capacity=0 时直接忽略。
  void record(TaskRunRecord rec);

  /// 过滤并返回。结果按 id 倒序（最新在前）。
  std::vector<TaskRunRecord> list(const TaskRunFilter& f, bool* truncated) const;

  /// 当前内存里保留的条数 / 容量。
  size_t size() const;
  size_t capacity() const { return capacity_; }

  /// 清空内存与文件。返回 true 表示文件已截断。
  bool clear();

  /// 磁盘文件被外部删除后清空内存（不触碰文件）。
  void forget_file();

  std::string path() const { return path_; }

 private:
  void compact_locked(const std::vector<TaskRunRecord>& keep);
  static std::string to_json(const TaskRunRecord& r);

  mutable std::mutex mu_;
  std::string        data_dir_;
  std::string        path_;
  size_t             capacity_;
  std::deque<TaskRunRecord> entries_;   ///< 按写入顺序，最旧在前
  uint64_t           next_id_ = 0;      ///< 文件被外部截短时的兜底 id
};

}  // namespace uvcat
