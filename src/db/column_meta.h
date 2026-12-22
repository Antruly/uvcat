/**
 * @file src/db/column_meta.h
 * @brief 把 libuvcpp 结果集里每一格的类型信息填进 `ColumnMeta`。
 *
 * libuvcpp 的 `uvcpp_db_table` 只暴露列名 + 行；列类型挂在**值**上
 * （`uvcpp_db_value::type()` / `native_type_name()`）。这里按列取一个样本格
 * 归纳出两层信息：
 *
 *   - `type`      —— 归一化后的通用档（`integer` / `decimal` / `text` / …）；
 *   - `type_name` —— 后端报的原生类型名（`VARCHAR2` / `numeric` / `NUMBER`），
 *                     后端没报时留空（序列化时不输出该字段）。
 *
 * 样本取**第一个非 NULL 的格**：NULL 格在 MySQL/PG 上不带原生类型名，拿它
 * 当样本会丢掉类型。整列都是 NULL 时退回第一格（ODBC 会给 NULL 格也挂上
 * 原生类型名），仍然拿不到就报 `unknown`，绝不回空串。
 */
#pragma once

#include "uvcat/types.h"

#include <uvcpp/uvcpp_config.h>

#if UVCPP_DB_ENABLE
#include <db/uvcpp_db_table.h>
#include <db/uvcpp_db_value.h>

namespace uvcat {
namespace db_column {

/// `uvcpp_db_type` → 通用档。档名是跨后端的稳定标签，前端按它上色；
/// 原生细节走 `ColumnMeta::type_name`。
inline const char* generic_type_name(uvcpp::uvcpp_db_type t) {
  switch (t) {
    case uvcpp::uvcpp_db_type::INT64:
    case uvcpp::uvcpp_db_type::UINT64:
      return "integer";
    case uvcpp::uvcpp_db_type::DOUBLE:
      return "double";
    case uvcpp::uvcpp_db_type::DECIMAL:
      return "decimal";
    case uvcpp::uvcpp_db_type::BOOL:
      return "bool";
    case uvcpp::uvcpp_db_type::TEXT:
      return "text";
    case uvcpp::uvcpp_db_type::BLOB:
      return "blob";
    case uvcpp::uvcpp_db_type::JSON:
      return "json";
    case uvcpp::uvcpp_db_type::DATE:
      return "date";
    case uvcpp::uvcpp_db_type::TIME:
      return "time";
    case uvcpp::uvcpp_db_type::DATETIME:
      return "datetime";
    case uvcpp::uvcpp_db_type::TIMESTAMP_TZ:
      return "timestamp_tz";
    case uvcpp::uvcpp_db_type::ARRAY:
      return "array";
    case uvcpp::uvcpp_db_type::NIL:
      break;
  }
  return "unknown";
}

/// 从原生类型名兜底推通用档。只用于「整列都是 NULL、但驱动仍报了类型名」
/// 的情形（ODBC 会给 NULL 值也挂原生名）。
inline const char* generic_from_native(const std::string& native) {
  std::string s;
  s.reserve(native.size());
  for (size_t i = 0; i < native.size(); ++i) {
    char c = native[i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    s.push_back(c);
  }
  if (s.find("json") != std::string::npos) return "json";
  if (s.find("with time zone") != std::string::npos ||
      s.find("timestamptz") != std::string::npos ||
      s.find("datetimeoffset") != std::string::npos) {
    return "timestamp_tz";
  }
  if (s.find("char") != std::string::npos || s.find("text") != std::string::npos ||
      s.find("clob") != std::string::npos) {
    return "text";
  }
  if (s.find("int") != std::string::npos) return "integer";
  if (s == "bit" || s.find("bool") != std::string::npos) return "bool";
  if (s.find("dec") != std::string::npos || s.find("numeric") != std::string::npos ||
      s.find("number") != std::string::npos) {
    return "decimal";
  }
  if (s.find("real") != std::string::npos || s.find("float") != std::string::npos ||
      s.find("double") != std::string::npos) {
    return "double";
  }
  if (s.find("timestamp") != std::string::npos ||
      s.find("datetime") != std::string::npos) {
    return "datetime";
  }
  if (s.find("date") != std::string::npos) return "date";
  if (s.find("time") != std::string::npos) return "time";
  if (s.find("blob") != std::string::npos || s.find("binary") != std::string::npos ||
      s.find("bytea") != std::string::npos || s.find("raw") != std::string::npos) {
    return "blob";
  }
  return "unknown";
}

/// 按列填 `ColumnMeta`（名称 + `type` + `type_name`）。
inline void fill_columns(const uvcpp::uvcpp_db_table& table, ResultSet& rs) {
  rs.columns.clear();
  const size_t ncols = table.columns().size();
  rs.columns.reserve(ncols);
  for (size_t i = 0; i < ncols; ++i) {
    ColumnMeta cm;
    cm.name = table.columns()[i];
    cm.nullable = true;

    const uvcpp::uvcpp_db_value* sample = nullptr;
    const uvcpp::uvcpp_db_value* first = nullptr;
    for (size_t r = 0; r < table.row_count(); ++r) {
      const auto& row = table.rows()[r];
      if (i >= row.cells().size()) continue;
      const uvcpp::uvcpp_db_value& cell = row.cells()[i];
      if (!first) first = &cell;
      if (!cell.is_null()) { sample = &cell; break; }
    }
    if (!sample) sample = first;

    if (sample) {
      cm.type = generic_type_name(sample->type());
      cm.type_name = sample->native_type_name();
      if (cm.type == std::string("unknown") && !cm.type_name.empty()) {
        cm.type = generic_from_native(cm.type_name);
      }
    }
    if (cm.type.empty()) cm.type = "unknown";
    rs.columns.push_back(std::move(cm));
  }
}

/// 流式查询用：只有列名 + 当前行样本，按同样规则推断类型。
inline void fill_columns_from_row(const std::vector<std::string>& names,
                                  const uvcpp::uvcpp_db_row& row,
                                  std::vector<ColumnMeta>* out) {
  out->clear();
  const size_t ncols = names.size();
  out->reserve(ncols);
  for (size_t i = 0; i < ncols; ++i) {
    ColumnMeta cm;
    cm.name = names[i];
    cm.nullable = true;
    const uvcpp::uvcpp_db_value* sample = nullptr;
    if (i < row.cells().size() && !row.cells()[i].is_null())
      sample = &row.cells()[i];
    else if (i < row.cells().size())
      sample = &row.cells()[i];
    if (sample) {
      cm.type = generic_type_name(sample->type());
      cm.type_name = sample->native_type_name();
      if (cm.type == std::string("unknown") && !cm.type_name.empty())
        cm.type = generic_from_native(cm.type_name);
    }
    if (cm.type.empty()) cm.type = "unknown";
    out->push_back(std::move(cm));
  }
}

/// Oracle 的定点数规范名兜底。
///
/// 本机安装的 libuvcpp（1.15.2 快照）的 ODBC 驱动没有把
/// `SQL_DESC_TYPE_NAME` 挂到值上，`native_type_name()` 对 Oracle / SQL Server
/// 恒为空。Oracle 的定点数只有 `NUMBER` 一个存储类型（`INT`/`DECIMAL` 都是它的
/// 同义词），所以这里把通用档 `decimal` 补成 `NUMBER` —— 这是确定的，不是猜；
/// 浮点（`double`）和其它类型不做映射。
inline void fill_oracle_type_names(ResultSet& rs) {
  for (size_t i = 0; i < rs.columns.size(); ++i) {
    ColumnMeta& c = rs.columns[i];
    if (c.type_name.empty() && c.type == "decimal") c.type_name = "NUMBER";
  }
}

}  // namespace db_column
}  // namespace uvcat

#endif  // UVCPP_DB_ENABLE
