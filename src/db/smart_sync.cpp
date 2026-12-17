#include "uvcat/db/smart_sync.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <thread>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "uvcat/compat.h"
#include "uvcat/db/sync.h"
#include "uvcat/db/type_map.h"

namespace uvcat {
namespace {

double now_ms() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return std::chrono::duration<double, std::milli>(now).count();
}

void sleep_ms(uint64_t ms) {
  if (ms == 0) return;
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// ==================== 本机系统指标（Linux /proc） ====================

struct SysMetrics {
  bool valid = false;
  double cpu_percent = -1;
  double mem_available_mb = -1;
  double io_util_percent = -1;
  double load1 = -1;
};

struct MetricRaw {
  uint64_t cpu_total = 0, cpu_idle = 0;
  uint64_t io_ms = 0;
  double ts_ms = 0;
  bool cpu_valid = false;
  bool io_valid = false;
};

bool read_proc_cpu(uint64_t* total, uint64_t* idle) {
  std::ifstream in("/proc/stat");
  std::string label;
  if (!(in >> label) || label != "cpu") return false;
  unsigned long long vals[10] = {0};
  int n = 0;
  while (n < 10 && (in >> vals[n])) ++n;
  if (n < 4) return false;
  uint64_t t = 0, id = vals[3] + (n > 4 ? vals[4] : 0);
  for (int i = 0; i < n; ++i) t += vals[i];
  *total = t;
  *idle = id;
  return true;
}

double read_proc_mem_available_mb() {
  std::ifstream in("/proc/meminfo");
  std::string key, unit;
  unsigned long long val = 0;
  while (in >> key >> val >> unit) {
    if (key == "MemAvailable:") return static_cast<double>(val) / 1024.0;
  }
  return -1;
}

double read_proc_load1() {
  std::ifstream in("/proc/loadavg");
  double l = -1;
  if (in >> l) return l;
  return -1;
}

uint64_t read_proc_io_ms() {
  std::ifstream in("/proc/diskstats");
  if (!in) return 0;
  std::string line;
  uint64_t sum = 0;
  bool any = false;
  while (std::getline(in, line)) {
    std::istringstream ss(line);
    unsigned major = 0, minor = 0;
    std::string dev;
    if (!(ss >> major >> minor >> dev)) continue;
    if (dev.rfind("loop", 0) == 0 || dev.rfind("ram", 0) == 0 ||
        dev.rfind("sr", 0) == 0 || dev.rfind("fd", 0) == 0)
      continue;
    unsigned long long v[11] = {0};
    int n = 0;
    while (n < 11 && (ss >> v[n])) ++n;
    if (n >= 10) {
      sum += v[9];  // field 13: time spent doing I/Os (ms)
      any = true;
    }
  }
  if (!any) return 0;
  return sum;
}

MetricRaw sample_raw() {
  MetricRaw m;
  m.ts_ms = now_ms();
  m.cpu_valid = read_proc_cpu(&m.cpu_total, &m.cpu_idle);
  m.io_ms = read_proc_io_ms();
  m.io_valid = true;
  return m;
}

// ==================== 自适应控制器 ====================

class AdaptiveController {
 public:
  AdaptiveController(const SmartSyncOptions& opt, size_t max_workers)
      : opt_(opt), max_workers_(std::max<size_t>(1, max_workers)) {
    const size_t mn = std::max<size_t>(1, opt_.min_batch_size);
    const size_t mx = std::max<size_t>(mn, opt_.max_batch_size);
    size_t init = opt_.initial_batch_size;
    if (init == 0) init = opt_.commit_batch ? opt_.commit_batch : 500;
    batch_size_ = std::max(mn, std::min(mx, init));
    size_t cmin = std::max<size_t>(1, opt_.min_concurrency);
    size_t cmax = std::max<size_t>(cmin, opt_.max_concurrency);
    cmax = std::min(cmax, max_workers_);
    if (!opt_.adaptive) {
      concurrency_ = 1;
    } else {
      size_t c = std::max(cmin, std::min(cmax,
                                         std::max<size_t>(1, opt_.initial_concurrency)));
      concurrency_ = std::max<size_t>(1, std::min(c, max_workers_));
    }
    stats_.enabled = opt_.adaptive;
    stats_.source_local = opt_.source_local;
    stats_.target_local = opt_.target_local;
    stats_.initial_batch_size = batch_size_;
    stats_.final_batch_size = batch_size_;
    stats_.initial_concurrency = concurrency_;
    stats_.final_concurrency = concurrency_;
    cpu_base_ = sample_raw();
    have_cpu_base_ = true;
    io_base_ = cpu_base_;
    have_io_base_ = true;
  }

  size_t batch_size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return batch_size_;
  }

  size_t concurrency() const {
    std::lock_guard<std::mutex> lk(mu_);
    return concurrency_;
  }

  size_t max_workers() const { return max_workers_; }

  void reset_latency_baseline() {
    std::lock_guard<std::mutex> lk(mu_);
    stats_.avg_latency_ms_per_row = 0;
    baseline_ready_ = false;
    slow_streak_ = 0;
    fast_streak_ = 0;
  }

  /// 等待轮到本 worker 执行（并发度被下调时空闲 worker 暂停）。
  bool wait_slot(size_t worker_idx) {
    std::unique_lock<std::mutex> lk(mu_);
    while (!stop_ && !exhausted_ && worker_idx >= concurrency_) {
      cv_.wait(lk);
    }
    return !stop_ && !exhausted_;
  }

  void set_stop() {
    std::lock_guard<std::mutex> lk(mu_);
    stop_ = true;
    cv_.notify_all();
  }

  void set_exhausted() {
    std::lock_guard<std::mutex> lk(mu_);
    exhausted_ = true;
    cv_.notify_all();
  }

  /// 每个批次执行前调用：本机资源超阈值时暂停并降速/降并发。
  void before_batch() {
    if (!opt_.adaptive) return;
    if (!(opt_.source_local || opt_.target_local)) return;

    SysMetrics m;
    {
      std::lock_guard<std::mutex> lk(mu_);
      m = sample_now();
      record_metrics_locked(m);
    }
    bool busy = false;
    std::string why;
    if (m.cpu_percent >= 0 && m.cpu_percent > opt_.max_cpu_percent) {
      busy = true;
      why = "cpu";
    }
    if (opt_.min_free_mem_mb > 0 && m.mem_available_mb >= 0 &&
        m.mem_available_mb < opt_.min_free_mem_mb) {
      busy = true;
      why = why.empty() ? "memory" : why + "+memory";
    }
    if (m.io_util_percent >= 0 &&
        m.io_util_percent > opt_.max_io_util_percent) {
      busy = true;
      why = why.empty() ? "io" : why + "+io";
    }
    if (!busy) return;

    uint64_t waited = 0;
    const uint64_t step = opt_.pause_ms > 0 ? opt_.pause_ms : 0;
    // 并发 worker 可能同时进入 before_batch：每段 sleep 前在锁内预扣预算，
    // 保证 stats_.total_pause_ms 累计不超过 max_pause_ms_total。
    while (busy && step > 0) {
      uint64_t sl = 0;
      {
        std::lock_guard<std::mutex> lk(mu_);
        if (stats_.total_pause_ms >= opt_.max_pause_ms_total) break;
        sl = std::min(step, opt_.max_pause_ms_total - stats_.total_pause_ms);
        stats_.total_pause_ms += sl;
      }
      sleep_ms(sl);
      waited += sl;
      SysMetrics m2;
      {
        std::lock_guard<std::mutex> lk(mu_);
        m2 = sample_now();
        record_metrics_locked(m2);
      }
      busy = false;
      if (m2.cpu_percent >= 0 && m2.cpu_percent > opt_.max_cpu_percent)
        busy = true;
      if (opt_.min_free_mem_mb > 0 && m2.mem_available_mb >= 0 &&
          m2.mem_available_mb < opt_.min_free_mem_mb)
        busy = true;
      if (m2.io_util_percent >= 0 &&
          m2.io_util_percent > opt_.max_io_util_percent)
        busy = true;
    }
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (waited > 0) stats_.pauses++;
      stats_.throttles++;
      stats_.throttle_reason = why;
      reduce_locked();
      cv_.notify_all();
    }
  }

  /// 每个批次执行后调用：按实测单行延迟与基线比较调整批大小/并发/暂停。
  void after_batch(size_t rows, double elapsed_ms) {
    uint64_t pause = 0;
    {
      std::lock_guard<std::mutex> lk(mu_);
      stats_.batches++;
      const double ms = std::max(0.001, elapsed_ms);
      if (ms > stats_.max_latency_ms) stats_.max_latency_ms = ms;
      const double per_row = rows > 0
                                 ? ms / static_cast<double>(rows)
                                 : ms;
      stats_.last_per_row_ms = per_row;
      const bool had_baseline = baseline_ready_;
      const double base = stats_.avg_latency_ms_per_row;
      if (!baseline_ready_ || base <= 0) {
        stats_.avg_latency_ms_per_row = per_row;
        baseline_ready_ = true;
      } else {
        stats_.avg_latency_ms_per_row =
            0.8 * stats_.avg_latency_ms_per_row + 0.2 * per_row;
      }
      if (!opt_.adaptive) {
        stats_.final_batch_size = batch_size_;
        stats_.final_concurrency = concurrency_;
        return;
      }
      const bool abs_slow = opt_.slow_threshold_ms_per_row > 0 &&
                            per_row > opt_.slow_threshold_ms_per_row;
      const bool factor_slow =
          had_baseline && base > 0 &&
          per_row > base * opt_.latency_slow_factor;
      if (abs_slow) {
        slow_streak_ = 2;
      } else if (factor_slow) {
        ++slow_streak_;
      } else {
        slow_streak_ = 0;
      }
      // 绝对阈值立即降速；相对基线抖动需连续两次确认，避免个别批次噪声
      // 反复把批大小压到下限。
      const bool slow = abs_slow || (factor_slow && slow_streak_ >= 2);
      if (slow) {
        fast_streak_ = 0;
        reduce_locked();
        stats_.throttles++;
        stats_.throttle_reason = "latency";
        // 相对基线变慢只降批/降并发（“放慢些”）；只有显式配置了绝对单行
        // 延迟阈值才额外暂停，避免个别慢批次反复重罚拖成雪崩。
        if (abs_slow && opt_.pause_ms > 0 &&
            stats_.total_pause_ms < opt_.max_pause_ms_total) {
          const uint64_t remain =
              opt_.max_pause_ms_total - stats_.total_pause_ms;
          pause = std::min<uint64_t>(opt_.pause_ms, remain);
          stats_.total_pause_ms += pause;
          stats_.pauses++;
        }
        cv_.notify_all();
      } else {
        const bool factor_fast =
            had_baseline && base > 0 &&
            per_row < base * opt_.latency_fast_factor;
        if (factor_fast)
          ++fast_streak_;
        else
          fast_streak_ = 0;
        if (fast_streak_ >= 2 && stats_.batches > 2) {
          fast_streak_ = 0;
          // 延迟回落 → 逐步恢复批大小与并发度（上限 max_*）
          if (batch_size_ < opt_.max_batch_size) {
            const size_t inc = std::max<size_t>(1, batch_size_ / 4);
            batch_size_ = std::min(opt_.max_batch_size, batch_size_ + inc);
          }
          const size_t cmax =
              std::min(std::max<size_t>(1, opt_.max_concurrency), max_workers_);
          if (concurrency_ < cmax) {
            ++concurrency_;
            cv_.notify_all();
          }
        }
      }
      stats_.final_batch_size = batch_size_;
      stats_.final_concurrency = concurrency_;
    }
    if (pause > 0) sleep_ms(pause);
  }

  SmartAdaptiveStats stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
  }

 private:
  /// 采集一次系统指标。CPU/IO 利用率按最小采样窗口计算（避免微秒级窗口里
  /// 自身写入造成的虚假 100% IO），窗口未满时沿用上一次有效值。
  SysMetrics sample_now() {
    SysMetrics out;
    out.mem_available_mb = read_proc_mem_available_mb();
    out.load1 = read_proc_load1();
    MetricRaw cur = sample_raw();
    if (have_cpu_base_ && cur.cpu_valid && cpu_base_.cpu_valid &&
        cur.ts_ms - cpu_base_.ts_ms >= 50.0) {
      if (cur.cpu_total > cpu_base_.cpu_total) {
        const uint64_t dtotal = cur.cpu_total - cpu_base_.cpu_total;
        const uint64_t didle = cur.cpu_idle > cpu_base_.cpu_idle
                                   ? cur.cpu_idle - cpu_base_.cpu_idle : 0;
        last_cpu_ = 100.0 *
                    static_cast<double>(dtotal - std::min(didle, dtotal)) /
                    static_cast<double>(dtotal);
      }
      cpu_base_ = cur;
    }
    out.cpu_percent = last_cpu_;
    if (have_io_base_ && cur.io_valid && io_base_.io_valid &&
        cur.ts_ms - io_base_.ts_ms >= 100.0) {
      const double dt = cur.ts_ms - io_base_.ts_ms;
      if (dt > 0 && cur.io_ms >= io_base_.io_ms) {
        double util = 100.0 * static_cast<double>(cur.io_ms - io_base_.io_ms) / dt;
        if (util > 100.0) util = 100.0;
        last_io_ = util;
      }
      io_base_ = cur;
    }
    out.io_util_percent = last_io_;
    out.valid = out.cpu_percent >= 0 || out.mem_available_mb >= 0 ||
                out.io_util_percent >= 0;
    return out;
  }

  void reduce_locked() {
    const size_t mn = std::max<size_t>(1, opt_.min_batch_size);
    if (batch_size_ > mn) {
      size_t next = batch_size_ * 3 / 4;
      if (next >= batch_size_) next = batch_size_ - 1;
      batch_size_ = std::max(mn, next);
    }
    const size_t cmin = std::max<size_t>(1, opt_.min_concurrency);
    if (concurrency_ > cmin) --concurrency_;
  }

  void record_metrics_locked(const SysMetrics& m) {
    stats_.metrics_valid = m.valid;
    if (m.cpu_percent >= 0) stats_.last_cpu_percent = m.cpu_percent;
    if (m.mem_available_mb >= 0)
      stats_.last_mem_available_mb = m.mem_available_mb;
    if (m.io_util_percent >= 0)
      stats_.last_io_util_percent = m.io_util_percent;
    if (m.load1 >= 0) stats_.last_load1 = m.load1;
  }

  SmartSyncOptions opt_;
  size_t max_workers_ = 1;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  size_t batch_size_ = 500;
  size_t concurrency_ = 1;
  bool baseline_ready_ = false;
  int slow_streak_ = 0;
  int fast_streak_ = 0;
  bool stop_ = false;
  bool exhausted_ = false;
  MetricRaw cpu_base_;
  bool have_cpu_base_ = false;
  double last_cpu_ = -1;
  MetricRaw io_base_;
  bool have_io_base_ = false;
  double last_io_ = -1;
  SmartAdaptiveStats stats_;
};

// ==================== 批次任务生产者 / 执行 ====================

struct OwnedBatch {
  size_t table_idx = 0;
  DataSyncBatch batch;
};

struct WriteTask {
  size_t table_idx = 0;
  bool is_insert = false;
  std::string sql;
  std::vector<std::vector<DbSession::BatchValue>> rows;
  size_t row_count = 0;
};

std::string backend_placeholder(const std::string& be, size_t ordinal) {
  if (be == "postgres") return "$" + std::to_string(ordinal);
  if (be == "oracle") return ":" + std::to_string(ordinal);
  return "?";
}

size_t max_rows_for_insert(const std::string& be, size_t cols) {
  if (cols == 0) return 1;
  size_t max_ph = 60000;
  if (be == "sqlite") max_ph = 900;
  else if (be == "sqlserver") max_ph = 2000;
  size_t r = std::max<size_t>(1, max_ph / cols);
  return std::min<size_t>(r, 5000);
}

class TaskSource {
 public:
  TaskSource(std::vector<OwnedBatch>& batches, const std::string& backend)
      : batches_(batches), backend_(backend) {}

  bool next(size_t batch_size, WriteTask* out) {
    std::lock_guard<std::mutex> lk(mu_);
    for (;;) {
      if (bi_ >= batches_.size()) return false;
      OwnedBatch& ob = batches_[bi_];
      const DataSyncBatch& b = ob.batch;
      if (b.rows.empty()) {
        ++bi_;
        off_ = 0;
        continue;
      }
      const size_t remaining = b.rows.size() - off_;
      size_t chunk = std::max<size_t>(1, batch_size);
      if (b.insert && b.cols > 0) {
        chunk = std::min(chunk, max_rows_for_insert(backend_, b.cols));
      }
      chunk = std::min(chunk, remaining);
      out->table_idx = ob.table_idx;
      out->row_count = chunk;
      out->rows.clear();
      if (b.insert && b.cols > 0 && backend_ != "oracle") {
        const size_t vpos = b.sql.find("VALUES (");
        const std::string head =
            (vpos == std::string::npos) ? b.sql : b.sql.substr(0, vpos + 7);
        std::string sql = head;
        for (size_t r = 0; r < chunk; ++r) {
          if (r) sql += ", ";
          sql += "(";
          for (size_t c = 0; c < b.cols; ++c) {
            if (c) sql += ", ";
            sql += backend_placeholder(backend_, r * b.cols + c + 1);
          }
          sql += ")";
        }
        out->is_insert = true;
        out->sql = sql;
        out->rows.reserve(chunk);
        for (size_t r = 0; r < chunk; ++r) {
          out->rows.push_back(std::move(b.rows[off_ + r]));
        }
      } else {
        out->is_insert = false;
        out->sql = b.sql;
        out->rows.assign(
            std::make_move_iterator(b.rows.begin() + static_cast<std::ptrdiff_t>(off_)),
            std::make_move_iterator(b.rows.begin() + static_cast<std::ptrdiff_t>(off_ + chunk)));
        if (backend_ == "oracle" && !b.col_types.empty()) {
          for (size_t r = 0; r < out->rows.size(); ++r) {
            for (size_t c = 0; c < out->rows[r].size() && c < b.col_types.size(); ++c) {
              if (out->rows[r][c].is_null) continue;
              std::string tt = b.col_types[c];
              for (char& ch : tt) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
              if (tt == "date")
                out->rows[r][c].text = normalize_date_text(out->rows[r][c].text);
              else if (tt.rfind("timestamp", 0) == 0 || tt.rfind("datetime", 0) == 0)
                out->rows[r][c].text = normalize_datetime_text(out->rows[r][c].text);
            }
          }
        }
      }
      off_ += chunk;
      if (off_ >= b.rows.size()) {
        ++bi_;
        off_ = 0;
      }
      return true;
    }
  }

 private:
  std::mutex mu_;
  std::vector<OwnedBatch>& batches_;
  std::string backend_;
  size_t bi_ = 0;
  size_t off_ = 0;
};

struct ApplyShared {
  AdaptiveController* ctrl = nullptr;
  TaskSource* source = nullptr;
  std::vector<std::unique_ptr<std::atomic<uint64_t>>>* written_by_table =
      nullptr;
  std::mutex fail_mu;
  std::vector<std::string>* failures = nullptr;
  bool continue_on_error = false;
  std::atomic<uint64_t> rows_failed{0};
};

void apply_worker(size_t worker_idx, DbSession& sess, ApplyShared& sh) {
  for (;;) {
    if (!sh.ctrl->wait_slot(worker_idx)) return;
    WriteTask task;
    if (!sh.source->next(sh.ctrl->batch_size(), &task)) {
      sh.ctrl->set_exhausted();
      return;
    }
    sh.ctrl->before_batch();
    const double t0 = now_ms();
    DbSession::BatchWriteResult r;
    if (task.is_insert) {
      std::vector<DbSession::BatchValue> flat;
      size_t total = 0;
      for (size_t i = 0; i < task.rows.size(); ++i)
        total += task.rows[i].size();
      flat.reserve(total);
      for (size_t i = 0; i < task.rows.size(); ++i) {
        for (size_t j = 0; j < task.rows[i].size(); ++j)
          flat.push_back(task.rows[i][j]);
      }
      std::vector<std::vector<DbSession::BatchValue>> one;
      one.push_back(std::move(flat));
      r = sess.execute_batch(task.sql, one, /*atomic=*/true);
    } else {
      r = sess.execute_batch(task.sql, task.rows, /*atomic=*/true);
    }
    const double dt = now_ms() - t0;
    if (r.ok) {
      (*sh.written_by_table)[task.table_idx]->fetch_add(task.row_count);
      sh.ctrl->after_batch(task.row_count, dt);
    } else {
      sh.rows_failed.fetch_add(task.row_count);
      {
        std::lock_guard<std::mutex> lk(sh.fail_mu);
        if (sh.failures) {
          sh.failures->push_back(
              "执行失败: " + r.error + " | SQL: " + task.sql.substr(0, 120));
        }
      }
      if (!sh.continue_on_error) {
        sh.ctrl->set_stop();
        return;
      }
      sh.ctrl->after_batch(task.row_count, dt);
    }
  }
}

}  // namespace

SmartSyncReport run_smart_sync(DbKind src_kind, DbSession& src_sess,
                               MetadataProvider& src_meta, DbKind dst_kind,
                               DbSession& dst_sess, MetadataProvider& dst_meta,
                               const SmartSyncOptions& opt_in) {
  SmartSyncReport rep;
  rep.source_schema = opt_in.source_schema;
  rep.target_schema = opt_in.target_schema;
  rep.applied = opt_in.apply;
  rep.dry_run = !opt_in.apply;
  const double t_start = now_ms();

  auto unsupported_kind = [](DbKind k) {
    return k == DbKind::Redis || k == DbKind::MongoDB ||
           k == DbKind::Snowflake;
  };
  if (unsupported_kind(src_kind) || unsupported_kind(dst_kind)) {
    rep.ok = false;
    rep.code = "unsupported";
    rep.error = "智能同步不支持 Redis / MongoDB / Snowflake 后端";
    rep.elapsed_ms = now_ms() - t_start;
    return rep;
  }

  SmartSyncOptions opt = opt_in;

  // 规范化批大小/并发参数
  opt.min_batch_size = std::max<size_t>(1, opt.min_batch_size);
  opt.max_batch_size = std::max(opt.min_batch_size, opt.max_batch_size);
  if (opt.initial_batch_size == 0)
    opt.initial_batch_size = opt.commit_batch ? opt.commit_batch : 500;
  opt.initial_batch_size = std::max(
      opt.min_batch_size, std::min(opt.max_batch_size, opt.initial_batch_size));
  opt.min_concurrency = std::max<size_t>(1, opt.min_concurrency);
  opt.max_concurrency = std::max(opt.min_concurrency, opt.max_concurrency);
  if (!opt.adaptive) opt.max_concurrency = 1;
  if (dst_kind == DbKind::SQLite) opt.max_concurrency = 1;
  if (!opt.open_target_extra) opt.max_concurrency = 1;
  if (opt.pause_ms == 0) opt.pause_ms = 100;

  // 额外目标连接（并发写入用）
  std::vector<std::unique_ptr<DbSession>> extra_sessions;
  if (opt.adaptive && opt.max_concurrency > 1 && opt.open_target_extra) {
    for (size_t i = 1; i < opt.max_concurrency; ++i) {
      std::unique_ptr<DbSession> s;
      try {
        s = opt.open_target_extra();
      } catch (...) {
        s.reset();
      }
      if (!s) break;
      extra_sessions.push_back(std::move(s));
    }
  }
  struct ExtraCloser {
    std::vector<std::unique_ptr<DbSession>>* v;
    ~ExtraCloser() {
      for (size_t i = 0; i < v->size(); ++i)
        if ((*v)[i]) (*v)[i]->close();
    }
  } extra_closer{&extra_sessions};
  const size_t max_workers = 1 + extra_sessions.size();

  AdaptiveController ctrl(opt, max_workers);
  if (dst_kind == DbKind::Oracle) {
    dst_sess.query("ALTER SESSION SET NLS_DATE_FORMAT = 'YYYY-MM-DD'");
    dst_sess.query("ALTER SESSION SET NLS_TIMESTAMP_FORMAT = 'YYYY-MM-DD HH24:MI:SS.FF'");
  }

  // ---------------- 1. 结构同步 ----------------
  if (opt.include_structure) {
    StructSyncService ssvc(src_sess, src_meta, dst_sess, dst_meta);
    StructSyncOptions sopt;
    sopt.include_drops = opt.include_drops;
    StructSyncReport srep;
    std::string err;
    if (!ssvc.diff(opt.source_schema, opt.target_schema, sopt, &srep, &err)) {
      rep.ok = false;
      rep.code = "structure_diff_failed";
      rep.error = err;
      rep.adaptive = ctrl.stats();
      rep.elapsed_ms = now_ms() - t_start;
      return rep;
    }
    rep.structure_changes = srep.changes;
    rep.structure_script = srep.ddl_script;
    for (size_t i = 0; i < srep.warnings.size(); ++i)
      rep.warnings.push_back(srep.warnings[i]);
    if (opt.apply && !srep.ddl_script.empty()) {
      std::vector<std::string> sfail;
      std::string serr;
      const bool ok_apply = ssvc.apply(srep.ddl_script, &sfail, &serr);
      for (size_t i = 0; i < sfail.size(); ++i)
        rep.failures.push_back(sfail[i]);
      if (!serr.empty()) rep.failures.push_back(serr);
      rep.structure_applied = ok_apply && sfail.empty();
      if (!rep.structure_applied) {
        rep.ok = false;
        rep.code = "structure_apply_failed";
        rep.error = sfail.empty() ? (serr.empty() ? "结构同步执行失败" : serr)
                                  : sfail[0];
        rep.adaptive = ctrl.stats();
        rep.elapsed_ms = now_ms() - t_start;
      }
    }
  }

  // ---------------- 2. 数据同步 ----------------
  struct TableWork {
    std::string name;
    SmartTableResult result;
    std::vector<OwnedBatch> batches;
    bool script_fallback = false;
    std::string fallback_script;
    uint64_t streamed_written = 0;
    DataSyncOptions dopt;
  };
  std::vector<TableWork> works;

  const bool structure_blocked = opt.include_structure && opt.apply &&
                                 !rep.structure_applied &&
                                 rep.structure_changes > 0;
  if (opt.include_data && !structure_blocked) {
    std::vector<TableInfo> src_tables;
    std::string terr;
    if (!src_meta.list_tables(opt.source_schema, &src_tables, &terr)) {
      rep.ok = false;
      rep.code = "data_diff_failed";
      rep.error = terr;
      rep.adaptive = ctrl.stats();
      rep.elapsed_ms = now_ms() - t_start;
      return rep;
    }
    for (size_t i = 0; i < src_tables.size(); ++i) {
      const TableInfo& ti = src_tables[i];
      if (ti.type != "BASE TABLE") continue;
      if (!opt.tables.empty() &&
          std::find(opt.tables.begin(), opt.tables.end(), ti.name) ==
              opt.tables.end())
        continue;
      TableWork w;
      w.name = ti.name;
      w.result.table = ti.name;
      w.dopt.tables.push_back(ti.name);
      w.dopt.max_rows = opt.max_rows_per_table;
      w.dopt.include_deletes = opt.include_deletes;
      w.dopt.where = opt.where;
      w.dopt.column_map = opt.column_map;
      w.dopt.table_map = opt.table_map;
      w.dopt.auto_column_map = opt.auto_column_map;
      w.dopt.commit_batch = opt.commit_batch;
      w.dopt.conflict = ConflictMode::Update;
      w.dopt.streaming = true;
      w.dopt.stream_chunk_rows = 2000;
      works.push_back(std::move(w));
    }
    rep.tables_total = works.size();

    for (size_t i = 0; i < works.size(); ++i) {
      TableWork& w = works[i];
      ctrl.before_batch();
      const double t0 = now_ms();
      DataSyncService dsvc(src_sess, src_meta, dst_sess, dst_meta);
      DataSyncReport drep;
      std::string derr;
      bool stream_applied = false;
      DataSyncOptions dopt = w.dopt;
      if (opt.apply) {
        dopt.on_batches = [&](const std::vector<DataSyncBatch>& bs) -> bool {
          size_t rows = 0;
          for (size_t b = 0; b < bs.size(); ++b) rows += bs[b].rows.size();
          ctrl.before_batch();
          const double bt0 = now_ms();
          std::vector<std::string> bf;
          std::string berr;
          const bool ok = dsvc.apply_batches(bs, &bf, &berr, opt.commit_batch);
          const double bdt = now_ms() - bt0;
          if (!ok || !bf.empty()) {
            for (size_t k = 0; k < bf.size(); ++k) rep.failures.push_back(bf[k]);
            if (bf.empty() && !berr.empty()) rep.failures.push_back(berr);
            w.result.ok = false;
            w.result.error = bf.empty() ? (berr.empty() ? "批次写入失败" : berr)
                                        : bf[0];
            return false;
          }
          w.streamed_written += rows;
          w.result.rows_written = w.streamed_written;
          stream_applied = true;
          if (opt.adaptive) ctrl.after_batch(rows, bdt);
          return true;
        };
      }
      const bool diff_ok =
          dsvc.diff(opt.source_schema, opt.target_schema, dopt, &drep, &derr);
      const double dt = now_ms() - t0;
      if (!diff_ok) {
        w.result.ok = false;
        w.result.error = derr;
        rep.failures.push_back("表 " + w.name + " 比较失败: " + derr);
        rep.ok = false;
        rep.code = "data_diff_failed";
        rep.error = derr;
        if (!opt.continue_on_error) {
          rep.adaptive = ctrl.stats();
          rep.elapsed_ms = now_ms() - t_start;
          return rep;
        }
        continue;
      }
      w.result.rows_compared = drep.rows_compared;
      w.result.inserts = drep.inserts;
      w.result.updates = drep.updates;
      w.result.deletes = drep.deletes;
      w.result.elapsed_ms = dt;
      rep.rows_compared += drep.rows_compared;
      rep.inserts += drep.inserts;
      rep.updates += drep.updates;
      rep.deletes += drep.deletes;
      for (size_t k = 0; k < drep.warnings.size(); ++k)
        rep.warnings.push_back(drep.warnings[k]);
      if (opt.adaptive) {
        const size_t n = static_cast<size_t>(
            std::min<uint64_t>(drep.rows_compared, 1000000));
        ctrl.after_batch(n, dt);
      }
      if (opt.apply) {
        if (stream_applied) {
          // 单列主键已按批流式写入，不重复应用脚本
        } else if (!drep.batches.empty()) {
          for (size_t b = 0; b < drep.batches.size(); ++b) {
            OwnedBatch ob;
            ob.table_idx = i;
            ob.batch = std::move(drep.batches[b]);
            w.batches.push_back(std::move(ob));
          }
        } else if (!drep.sql_script.empty()) {
          w.script_fallback = true;
          w.fallback_script = drep.sql_script;
        }
      }
    }

    if (opt.apply) {
      // 汇总全部写入批次，按自适应控制器调度
      std::vector<OwnedBatch> all_batches;
      size_t total_batches = 0;
      for (size_t i = 0; i < works.size(); ++i)
        total_batches += works[i].batches.size();
      all_batches.reserve(total_batches);
      for (size_t i = 0; i < works.size(); ++i) {
        for (size_t b = 0; b < works[i].batches.size(); ++b) {
          OwnedBatch ob;
          ob.table_idx = works[i].batches[b].table_idx;
          ob.batch = std::move(works[i].batches[b].batch);
          all_batches.push_back(std::move(ob));
        }
        works[i].batches.clear();
      }

      ctrl.reset_latency_baseline();

      std::vector<std::unique_ptr<std::atomic<uint64_t>>> written;
      for (size_t i = 0; i < works.size(); ++i)
        written.push_back(uvcat::make_unique<std::atomic<uint64_t>>(0));

      std::vector<std::string> apply_failures;
      bool apply_ok = true;
      if (!all_batches.empty()) {
        TaskSource source(all_batches, dst_sess.backend());
        ApplyShared sh;
        sh.ctrl = &ctrl;
        sh.source = &source;
        sh.written_by_table = &written;
        sh.failures = &apply_failures;
        sh.continue_on_error = opt.continue_on_error;
        if (max_workers <= 1) {
          apply_worker(0, dst_sess, sh);
        } else {
          std::vector<std::thread> threads;
          for (size_t i = 1; i < max_workers; ++i) {
            threads.push_back(std::thread(apply_worker, i,
                                          std::ref(*extra_sessions[i - 1]),
                                          std::ref(sh)));
          }
          apply_worker(0, dst_sess, sh);
          for (size_t i = 0; i < threads.size(); ++i) threads[i].join();
        }
        rep.rows_failed = sh.rows_failed.load();
        for (size_t i = 0; i < works.size(); ++i)
          works[i].result.rows_written += written[i]->load();
        if (!apply_failures.empty()) {
          apply_ok = false;
          for (size_t i = 0; i < apply_failures.size(); ++i)
            rep.failures.push_back(apply_failures[i]);
        }
      }
      // 非结构化批次（如 DeleteInsert 脚本回退）
      for (size_t i = 0; i < works.size(); ++i) {
        if (!works[i].script_fallback || works[i].fallback_script.empty())
          continue;
        DataSyncService dsvc(src_sess, src_meta, dst_sess, dst_meta);
        std::vector<std::string> sf;
        std::string serr;
        dsvc.apply(works[i].fallback_script, &sf, &serr,
                   opt.commit_batch ? opt.commit_batch : 500);
        if (!sf.empty()) {
          apply_ok = false;
          for (size_t k = 0; k < sf.size(); ++k)
            rep.failures.push_back(sf[k]);
        }
        const uint64_t expect = works[i].result.inserts +
                                works[i].result.updates +
                                works[i].result.deletes;
        works[i].result.rows_written += expect;
      }
      rep.rows_written = 0;
      for (size_t i = 0; i < works.size(); ++i)
        rep.rows_written += works[i].result.rows_written;
      if (!apply_ok && !rep.failures.empty()) {
        rep.ok = false;
        rep.code = "data_apply_failed";
        rep.error = rep.failures[0];
      }
    }
  }

  for (size_t i = 0; i < works.size(); ++i) {
    if (works[i].result.ok) ++rep.tables_synced;
    rep.tables.push_back(works[i].result);
  }

  // ---------------- 3. 完成后二次差异比对 ----------------
  if (!opt.apply || !opt.verify_after) {
    rep.verify_skipped = true;
    rep.verify_ok = false;
  } else {
    rep.verify_skipped = false;
    bool struct_ok = true;
    if (opt.include_structure) {
      StructSyncService ssvc(src_sess, src_meta, dst_sess, dst_meta);
      StructSyncOptions sopt;
      sopt.include_drops = opt.include_drops;
      StructSyncReport srep;
      std::string err;
      if (ssvc.diff(opt.source_schema, opt.target_schema, sopt, &srep, &err)) {
        rep.verify_structure_changes = srep.changes;
        rep.verify_structure_ok = (srep.changes == 0);
      } else {
        rep.verify_structure_ok = false;
        rep.warnings.push_back("结构二次比对失败: " + err);
      }
      struct_ok = rep.verify_structure_ok;
    }
    uint64_t data_mismatches = 0;
    uint64_t data_compared = 0;
    if (opt.include_data) {
      for (size_t i = 0; i < works.size(); ++i) {
        DataSyncService dsvc(src_sess, src_meta, dst_sess, dst_meta);
        DataSyncReport drep;
        std::string derr;
        if (!dsvc.diff(opt.source_schema, opt.target_schema, works[i].dopt,
                       &drep, &derr)) {
          data_mismatches += 1;
          rep.warnings.push_back("表 " + works[i].name +
                                 " 二次比对失败: " + derr);
          continue;
        }
        data_compared += drep.rows_compared;
        const uint64_t m = drep.inserts + drep.updates + drep.deletes;
        data_mismatches += m;
        works[i].result.verify_mismatches = m;
        rep.tables[i].verify_mismatches = m;
      }
    }
    rep.verify_rows_compared = data_compared;
    rep.verify_mismatches = data_mismatches;
    rep.verify_ok = struct_ok && data_mismatches == 0;
    if (!rep.verify_ok) {
      rep.ok = false;
      if (rep.code.empty()) {
        rep.code = "verify_mismatch";
        rep.error = "同步后二次比对仍有差异（结构差异 " +
                    std::to_string(rep.verify_structure_changes) +
                    "，数据差异 " + std::to_string(data_mismatches) + "）";
      }
    }
  }

  if (rep.failures.empty() && rep.verify_ok) {
    rep.ok = true;
    if (rep.code.empty()) rep.code = "ok";
  } else if (rep.failures.empty() && rep.verify_skipped) {
    rep.ok = true;
    if (rep.code.empty()) rep.code = opt.apply ? "ok" : "dry_run";
  }
  rep.adaptive = ctrl.stats();
  rep.elapsed_ms = now_ms() - t_start;
  return rep;
}

}  // namespace uvcat
