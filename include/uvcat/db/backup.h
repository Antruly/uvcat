#include <utility>
#pragma once
/**
 * 备份与恢复 —— 后端无关。
 *
 * 支持的格式
 * ----------
 *   uvcat 自有格式（开放、可审计）：
 *     backup-<时间>/
 *       manifest.json
 *       schema/<table>.sql
 *       data/<table>.tsv.gz
 *
 *   SQL 转储（导入/导出）
 *
 * `.uvb`（兼容 `.nb3`）
 * -------------
 * `.uvb` 是本工具产出的备份格式，归档结构与 `.nb3` 完全一致（同构，
 * 可被按 `.nb3` 解析的同类工具读取）。实现见 `nb3.cpp` / `nb3_writer.cpp`
 * （文件名保留 nb3 是内部实现名）。读取按内容判断，两种扩展名都接受。
 */
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "uvcat/db/job_control.h"

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

struct BackupOptions {
  bool include_data = true;
  bool include_schema = true;
  /// 每批读取的行数（大表分块导出）
  size_t batch_rows = 1000;
  /// 单表行数上限，0 表示不限
  size_t max_rows_per_table = 0;
  /// 导出进度回调：(table, done_rows, total_rows)
  std::function<void(const std::string&, uint64_t, uint64_t)> progress;
  /// 可选单元格脱敏回调 (table, column, value) -> 新值；NULL 不回调。
  std::function<std::string(const std::string&, const std::string&,
                            const std::string&)> mask_value;
  /// 协作式暂停/取消控制（可为空）
  std::shared_ptr<JobControl> control;
  /// 详细进度回调（阶段 / 字节 / 表 / 行）
  std::function<void(const TaskProgress&)> on_progress;
};

struct BackupReport {
  std::string output_dir;
  std::string schema;
  uint64_t tables = 0;
  uint64_t total_rows = 0;
  uint64_t bytes_written = 0;
  bool cancelled = false;
  std::string code;
  std::vector<std::string> errors;
};

struct RestoreOptions {
  bool create_tables = true;
  bool insert_data = true;
  /// 目标已有同名对象时是否覆盖（先 DROP 再建）
  bool overwrite = false;
  /// 只校验并统计将执行的语句数，不写库
  bool dry_run = false;
  std::function<void(const std::string&, uint64_t)> progress;
  /// 详细进度回调（阶段 / 表 / 行）
  std::function<void(const TaskProgress&)> on_progress;
  /// 协作式暂停/取消控制（可为空）
  std::shared_ptr<JobControl> control;
};

/// 单个对象的还原结果
struct RestoreObjectResult {
  RestoreObjectResult() : rows(0) {}
  RestoreObjectResult(std::string o, std::string k, std::string st, std::string e, uint64_t r)
      : object(std::move(o)), kind(std::move(k)), status(std::move(st)), error(std::move(e)), rows(r) {}
  std::string object;   ///< 表名
  std::string kind;     ///< table / data
  std::string status;   ///< ok / failed / skipped / conflict / planned
  std::string error;
  // 注意：C++11 下带默认成员初始化的类**不是**聚合，就不能用 `{a,b,c,d,e}` 初始化。
  // 这里保持裸字段（所有构造点都显式给值），别加 `= 0`。
  uint64_t rows;        ///< kind=data 时实际（或 dry_run 下预计）写入的行数
};

struct RestoreReport {
  std::string backup_dir;
  std::string source_schema;
  std::string target_schema;
  uint64_t statements = 0;
  uint64_t rows = 0;
  uint64_t elapsed_ms = 0;
  bool dry_run = false;
  bool cancelled = false;
  /// overwrite=false 且目标已存在的表名；非空时未执行任何写操作
  std::vector<std::string> conflicts;
  std::vector<RestoreObjectResult> objects;
};

class BackupService {
 public:
  BackupService(DbSession& sess, MetadataProvider& meta)
      : sess_(sess), meta_(meta) {}

  /// 备份整个 schema 到 out_dir（目录不存在会被创建）
  bool backup_schema(const std::string& schema, const std::string& out_dir,
                     const BackupOptions& opt, BackupReport* report,
                     std::string* err);

  /// 备份单表
  bool backup_table(const std::string& schema, const std::string& table,
                    const std::string& out_dir, const BackupOptions& opt,
                    BackupReport* report, std::string* err);

  /// 从 uvcat 备份目录还原。
  /// target_schema 为空时使用 manifest 里记录的原库。
  /// overwrite=false 且目标存在同名表时不执行任何写操作，
  /// 冲突表名放在 report->conflicts 里，返回 false。
  /// dry_run=true 时只校验目录与数据文件、统计将执行的语句数，不写库。
  bool restore(const std::string& backup_dir, const std::string& target_schema,
               const RestoreOptions& opt, RestoreReport* report,
               std::string* err);

  /// 导出为 SQL 文本（大量 INSERT）
  bool dump_sql(const std::string& schema, const std::string& out_file,
                const BackupOptions& opt, BackupReport* report,
                std::string* err);

  /// 探测一个文件是否为 uvcat 备份目录
  static bool is_backup_dir(const std::string& path, std::string* schema);

  /// 探测一个 `.uvb` / `.nb3` 文件（兼容格式）
  static bool probe_nb3(const std::string& path, std::string* report);

 private:
  bool write_table_data(const std::string& schema, const std::string& table,
                        const std::string& out_dir, const BackupOptions& opt,
                        uint64_t* rows_out, uint64_t* bytes_out,
                        std::string* err);

  DbSession& sess_;
  MetadataProvider& meta_;
};

}  // namespace uvcat
