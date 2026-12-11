#pragma once
/**
 * .nb3 写入。
 *
 * 按 docs/nb3-format.md 逆向出的结构生成：
 *   tar
 *   ├── meta.json
 *   ├── <uuid>.meta.json.gz
 *   └── <uuid>.data.NNNNN.sql.gz
 *
 * 注意：生成的文件**尚未经 参考实现 实际还原验证**。
 * 结构严格遵循逆向结论；若 参考实现 拒绝，需要对照真实样本逐字段核对。
 */
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

struct Nb3WriteOptions {
  /// 每个数据分片最多多少行（参考实现 用 5 位序号，如 00000）
  size_t rows_per_shard = 1000;
  /// 写入视图（DDL 只有定义）
  bool include_views = true;
  /// 写入触发器/存储过程/函数
  bool include_routines = true;
  /// 每行 VALUES 的文本上限（字节），超过则分片
  size_t max_shard_bytes = 64 * 1024 * 1024;
};

struct Nb3WriteReport {
  std::string output_path;
  uint64_t objects = 0;
  uint64_t rows = 0;
  uint64_t bytes = 0;
  std::vector<std::string> warnings;
};

class Nb3Writer {
 public:
  Nb3Writer(DbSession& sess, MetadataProvider& meta)
      : sess_(sess), meta_(meta) {}

  /// 把整个 schema 写成 .nb3
  bool write_schema(const std::string& schema, const std::string& out_path,
                    const Nb3WriteOptions& opt, Nb3WriteReport* report,
                    std::string* err);

 private:
  DbSession& sess_;
  MetadataProvider& meta_;
};

}  // namespace uvcat
