#pragma once
/**
 * 跨数据库列类型映射 —— 用于跨后端结构同步 / 数据传输模板。
 *
 * 把任意受支持 SQL 后端的列类型（如 MySQL 的 `bigint unsigned`、
 * `longtext`、`datetime`，Oracle 的 `VARCHAR2(64)`、`NUMBER(10,2)`）
 * 归一化后翻译成目标方言可直接用于 CREATE TABLE / ADD COLUMN 的类型文本。
 */
#include <string>

#include "uvcat/types.h"

namespace uvcat {

/// 目标为 DbKind 时的方言类型（SQLite 用亲和类型，其余尽量贴近元数据返回形式）。
std::string translate_column_type(DbKind dst_kind, const std::string& src_type);

/// 后端标识（"mysql"/"postgres"/"sqlserver"/"oracle"/"sqlite"）版本。
std::string translate_column_type_for_backend(const std::string& dst_backend,
                                              const std::string& src_type);

/// 后端标识 -> DbKind（未知返回 DbKind::MySQL）。
DbKind dbkind_from_backend(const std::string& backend);

/// 归一化日期文本为 YYYY-MM-DD（用于跨库写入 DATE 列）。
std::string normalize_date_text(const std::string& v);
/// 归一化日期时间文本为 YYYY-MM-DD HH:MM:SS.ffffff（用于 Oracle TIMESTAMP 绑定）。
std::string normalize_datetime_text(const std::string& v);

}  // namespace uvcat
