#include <utility>
#pragma once
/**
 * 对象操作：重命名 / 清空 / 删除（表、视图、序列）。
 * 建对象在 create.h，这里只做已存在对象的变更与移除。
 */
#include <string>
#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

enum class ObjectKind { Table, View, Sequence, Index, Procedure, Function, Database };

struct ObjectOpResult {
  ObjectOpResult() : ok(false) {}
  ObjectOpResult(bool ok_, std::string sql_, std::string err_)
      : ok(ok_), sql(std::move(sql_)), error(std::move(err_)) {}
  bool ok;
  std::string sql;
  std::string error;
};

class ObjectService {
 public:
  ObjectService(DbSession& sess, MetadataProvider& meta)
      : sess_(sess), meta_(meta) {}

  /// 重命名
  ObjectOpResult rename(ObjectKind kind, const std::string& schema,
                        const std::string& name, const std::string& new_name);

  /// 清空表（TRUNCATE；SQLite 用 DELETE）
  ObjectOpResult truncate(const std::string& schema, const std::string& table);

  /// 删除
  ObjectOpResult drop(ObjectKind kind, const std::string& schema,
                      const std::string& name, bool if_exists = true,
                      bool cascade = false);

 private:
  ObjectOpResult exec(const std::string& sql);
  DbSession& sess_;
  MetadataProvider& meta_;
};

inline const char* to_string(ObjectKind k) {
  switch (k) {
    case ObjectKind::Table:     return "TABLE";
    case ObjectKind::View:      return "VIEW";
    case ObjectKind::Sequence:  return "SEQUENCE";
    case ObjectKind::Index:     return "INDEX";
    case ObjectKind::Procedure: return "PROCEDURE";
    case ObjectKind::Function:  return "FUNCTION";
    case ObjectKind::Database:  return "DATABASE";
  }
  return "TABLE";
}

}  // namespace uvcat
