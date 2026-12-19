#pragma once
/**
 * `.uvb` 写入（`.uvb` 与 `.nb3` 同构：产物可被按 `.nb3` 解析的同类工具读取）。
 *
 * 文件名保留 `nb3` 是内部实现名；对外可见文案一律用 `uvb`。
 *
 * 按 docs/uvb-format.md 逆向出的结构生成：
 *   tar
 *   ├── meta.json
 *   ├── <uuid>.meta.json.gz
 *   └── <uuid>.data.NNNNN.sql.gz
 *
 * 注意：生成的文件**尚未经 参考实现实际还原验证**。
 * 结构严格遵循逆向结论；若 参考实现拒绝，需要对照真实样本逐字段核对。
 */
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "uvcat/db/job_control.h"

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

struct Nb3WriteOptions {
  /// 每个数据分片最多多少行（参考实现用 5 位序号，如 00000）
  size_t rows_per_shard = 1000;
  /// 写入视图（DDL 只有定义）
  bool include_views = true;
  /// 写入触发器/存储过程/函数
  bool include_routines = true;
  /// 是否写入表数据（false = 仅结构）
  bool include_data = true;
  /// 只导出这些表（空 = 全部）
  std::vector<std::string> tables;
  /// 每行 VALUES 的文本上限（字节），超过则分片
  size_t max_shard_bytes = 64 * 1024 * 1024;
  /// 可选单元格脱敏回调 (table, column, value) -> 新值；NULL 不回调。
  std::function<std::string(const std::string&, const std::string&,
                            const std::string&)> mask_value;
  /// 协作式暂停/取消控制（可为空）
  std::shared_ptr<JobControl> control;
  /// 详细进度回调
  std::function<void(const TaskProgress&)> on_progress;
};

struct Nb3WriteReport {
  std::string output_path;
  uint64_t objects = 0;
  uint64_t rows = 0;
  uint64_t bytes = 0;
  bool cancelled = false;
  std::vector<std::string> warnings;
};

class Nb3Writer {
 public:
  Nb3Writer(DbSession& sess, MetadataProvider& meta)
      : sess_(sess), meta_(meta) {}

  /// 把整个 schema 写成 `.uvb`（与 `.nb3` 同构）
  bool write_schema(const std::string& schema, const std::string& out_path,
                    const Nb3WriteOptions& opt, Nb3WriteReport* report,
                    std::string* err);

 private:
  DbSession& sess_;
  MetadataProvider& meta_;
};

}  // namespace uvcat
