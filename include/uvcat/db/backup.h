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
 * `.nb3`
 * -------------
 * 私有二进制格式，无公开文档。需要样本文件才能实现读取；
 * 见 docs/BACKUP-SYNC.md。本接口预留 `nb3` 入口，未实现时返回明确错误，
 * 不会假装成功。
 */
#include <functional>
#include <string>
#include <vector>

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
};

struct BackupReport {
  std::string output_dir;
  std::string schema;
  uint64_t tables = 0;
  uint64_t total_rows = 0;
  uint64_t bytes_written = 0;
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
};

/// 单个对象的还原结果
struct RestoreObjectResult {
  std::string object;   ///< 表名
  std::string kind;     ///< table / data
  std::string status;   ///< ok / failed / skipped / conflict / planned
  std::string error;
  uint64_t rows = 0;    ///< kind=data 时实际（或 dry_run 下预计）写入的行数
};

struct RestoreReport {
  std::string backup_dir;
  std::string source_schema;
  std::string target_schema;
  uint64_t statements = 0;
  uint64_t rows = 0;
  uint64_t elapsed_ms = 0;
  bool dry_run = false;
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

  /// `.nb3` —— 未实现，返回明确说明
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
