#pragma once
/**
 * 数据行编辑 —— 对标 参考实现的「双击单元格修改」。
 *
 * 安全设计
 * --------
 * 1. **必须能唯一定位一行**：优先用主键；无主键时要求调用方显式确认
 *    （`force=true`），否则拒绝 —— 否则一条 UPDATE 可能改掉多行。
 * 2. 所有值走参数化，不做字符串拼接。
 * 3. MySQL/MariaDB 的 UPDATE 时带 `LIMIT 1`，双重保险；
 *    PG / SQL Server / Oracle / SQLite 不支持 UPDATE ... LIMIT，靠 affected>1 校验。
 *
 * 各后端的差异
 * ------------
 * MySQL/MariaDB：UPDATE ... WHERE pk = ? LIMIT 1
 * Redis：SET key value（键即主键，天然唯一）
 * MongoDB：updateOne 按 _id
 */
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

/// 一行的定位方式
struct RowLocator {
  /// 主键列名列表（联合主键时为多列）
  std::vector<std::string> key_columns;
  /// 对应的主键值
  std::vector<std::string> key_values;
};

struct EditResult {
  bool ok = false;
  uint64_t affected = 0;
  std::string error;
  std::string sql;          ///< 实际执行的 SQL（便于审计与调试）
  /// 插入后的自增值；`has_insert_id` 为 false 时无意义（不会编造 0）
  bool has_insert_id = false;
  std::string insert_id;
  /// 与 SQL 占位符顺序一致的绑定参数（preview 时也返回，便于核对）
  std::vector<std::string> params;
};

class RowEditor {
 public:
  RowEditor(DbSession& sess, MetadataProvider& meta)
      : sess_(sess), meta_(meta) {}

  /// 推断表的定位键：优先主键，其次唯一索引，最后空
  bool resolve_locator(const std::string& schema, const std::string& table,
                       std::vector<std::string>* key_columns,
                       std::string* err);

  /// 修改单元格
  /// @param force 无主键/唯一键时是否仍然执行（危险）
  EditResult update_cell(const std::string& schema, const std::string& table,
                         const RowLocator& where,
                         const std::string& column, const std::string& value,
                         bool value_is_null, bool force, bool preview = false);

  /// 删除行
  EditResult delete_row(const std::string& schema, const std::string& table,
                        const RowLocator& where, bool force,
                        bool preview = false);

  /// 插入行（列名 -> 值；value_is_null 标记 NULL）
  /// @param preview 只生成并回填 sql/params，不执行
  EditResult insert_row(const std::string& schema, const std::string& table,
                        const std::vector<std::string>& columns,
                        const std::vector<std::string>& values,
                        const std::vector<bool>& value_is_null,
                        bool preview = false);

 private:
  /// 拼 WHERE 子句（参数化），返回 SQL 片段并把值追加到 params
  /// @param ordinal_start 第一个占位符的序号（PG 用 $n；MySQL 忽略）
  std::string build_where(const RowLocator& where,
                          std::vector<std::string>* params,
                          size_t ordinal_start) const;

  DbSession& sess_;
  MetadataProvider& meta_;
};

}  // namespace uvcat
