#pragma once
/**
 * 智能同步：自动同步结构 + 数据，带自适应限速/暂停/并发控制与完成后二次差异比对。
 *
 * 自适应策略：
 *   - 源/目标在本机时读取系统指标（/proc/stat CPU、/proc/meminfo 可用内存、
 *     /proc/diskstats IO 利用率、loadavg）；超过阈值时暂停（sleep）并降低
 *     批大小/并发度，避免长时间占用源库或打满本机资源。
 *   - 源/目标为远端（或阈值触发）时，按每批平均单行延迟与基线比较：
 *     延迟升高则降低批大小/并发度并暂停；恢复后逐步放大。
 *   - 写目标库支持并发（可注入额外目标会话工厂，MySQL/PG 等直接连接时生效）；
 *     无工厂或不支持并发时自动串行。
 *   - 结构同步应用后逐表 diff+apply 数据；全部完成后再做一次结构与数据差异
 *     比对（verify），输出剩余差异数。
 */
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

struct SmartSyncOptions {
  std::string source_schema;
  std::string target_schema;
  std::vector<std::string> tables;
  bool include_structure = true;
  bool include_data = true;
  bool include_deletes = false;
  bool include_drops = false;
  bool apply = false;              ///< false = 只分析并生成计划
  bool verify_after = true;
  bool continue_on_error = false;
  std::string where;
  std::map<std::string, std::string> column_map;
  std::map<std::string, std::string> table_map;
  bool auto_column_map = false;
  size_t max_rows_per_table = 1000000;
  size_t commit_batch = 500;

  // ---- 自适应控制 ----
  bool adaptive = true;
  bool source_local = false;
  bool target_local = false;
  double max_cpu_percent = 75.0;        ///< 本机 CPU 上限（%）
  double min_free_mem_mb = 256.0;       ///< 本机可用内存下限（MB）
  double max_io_util_percent = 80.0;    ///< 本机磁盘 IO 利用率上限（%）
  size_t min_batch_size = 50;
  size_t max_batch_size = 5000;
  size_t initial_batch_size = 500;
  size_t min_concurrency = 1;
  size_t max_concurrency = 4;
  size_t initial_concurrency = 1;
  double latency_slow_factor = 1.8;     ///< 单行延迟超过基线倍数 → 降速
  double latency_fast_factor = 0.7;     ///< 低于基线倍数 → 回升
  double slow_threshold_ms_per_row = 0; ///< >0 时按绝对单行延迟阈值降速
  size_t pause_ms = 100;                ///< 每次暂停粒度
  uint64_t max_pause_ms_total = 5000;   ///< 单次同步累计暂停上限

  /// 额外目标 writer 会话工厂（返回已 open 的会话；nullptr = 不可并发）。
  std::function<std::unique_ptr<DbSession>()> open_target_extra;
};

struct SmartAdaptiveStats {
  bool enabled = true;
  bool source_local = false;
  bool target_local = false;
  size_t initial_batch_size = 0;
  size_t final_batch_size = 0;
  size_t initial_concurrency = 1;
  size_t final_concurrency = 1;
  uint64_t batches = 0;
  uint64_t pauses = 0;
  uint64_t total_pause_ms = 0;
  uint64_t throttles = 0;
  double avg_latency_ms_per_row = 0;
  double max_latency_ms = 0;
  double last_per_row_ms = 0;
  double last_cpu_percent = -1;
  double last_mem_available_mb = -1;
  double last_io_util_percent = -1;
  bool metrics_valid = false;
  double last_load1 = -1;
  std::string throttle_reason;
};

struct SmartTableResult {
  std::string table;
  bool ok = true;
  std::string error;
  uint64_t rows_compared = 0;
  uint64_t inserts = 0;
  uint64_t updates = 0;
  uint64_t deletes = 0;
  uint64_t rows_written = 0;
  uint64_t verify_mismatches = 0;
  double elapsed_ms = 0;
};

struct SmartSyncReport {
  bool ok = false;
  std::string code;
  std::string error;
  bool applied = false;
  bool dry_run = false;
  std::string source_schema, target_schema;
  uint64_t structure_changes = 0;
  bool structure_applied = false;
  std::string structure_script;
  uint64_t verify_structure_changes = 0;
  bool verify_structure_ok = true;
  bool verify_ok = false;
  bool verify_skipped = false;
  uint64_t verify_rows_compared = 0;
  uint64_t verify_mismatches = 0;
  uint64_t tables_total = 0;
  uint64_t tables_synced = 0;
  uint64_t rows_compared = 0;
  uint64_t rows_written = 0;
  uint64_t rows_failed = 0;
  uint64_t inserts = 0;
  uint64_t updates = 0;
  uint64_t deletes = 0;
  uint64_t elapsed_ms = 0;
  SmartAdaptiveStats adaptive;
  std::vector<SmartTableResult> tables;
  std::vector<std::string> warnings;
  std::vector<std::string> failures;
};

SmartSyncReport run_smart_sync(DbKind src_kind, DbSession& src_sess,
                               MetadataProvider& src_meta, DbKind dst_kind,
                               DbSession& dst_sess, MetadataProvider& dst_meta,
                               const SmartSyncOptions& opt);

}  // namespace uvcat
