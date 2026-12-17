#include "uvcat/db/objects.h"

namespace uvcat {

ObjectOpResult ObjectService::exec(const std::string& sql) {
  ObjectOpResult r;
  r.sql = sql;
  ResultSet rs = sess_.query(sql);
  if (!rs.ok) { r.error = rs.error; return r; }
  r.ok = true;
  return r;
}

ObjectOpResult ObjectService::rename(ObjectKind kind, const std::string& schema,
                                     const std::string& name,
                                     const std::string& new_name) {
  if (name.empty() || new_name.empty())
    return {false, "", "名称不能为空"};
  const std::string be = sess_.backend();
  const std::string obj = to_string(kind);
  if (kind == ObjectKind::Database)
    return {false, "", "该接口不支持重命名数据库/模式"};

  if (be == "mysql" || be == "mariadb") {
    // MySQL: RENAME TABLE old TO new（表）；其它对象用 ALTER ... RENAME
    if (kind == ObjectKind::Table) {
      return exec("RENAME TABLE " + meta_.quote_ident(schema) + "." +
                  meta_.quote_ident(name) + " TO " +
                  meta_.quote_ident(schema) + "." + meta_.quote_ident(new_name));
    }
    if (kind == ObjectKind::View || kind == ObjectKind::Sequence) {
      return exec("RENAME TABLE " + meta_.quote_ident(schema) + "." +
                  meta_.quote_ident(name) + " TO " +
                  meta_.quote_ident(schema) + "." + meta_.quote_ident(new_name));
    }
    return {false, "", "MySQL 不支持重命名该对象类型: " + obj};
  }
  if (be == "postgres") {
    return exec("ALTER " + obj + " " + meta_.quote_ident(schema) + "." +
                meta_.quote_ident(name) + " RENAME TO " +
                meta_.quote_ident(new_name));
  }
  if (be == "sqlite") {
    if (kind == ObjectKind::Table)
      return exec("ALTER TABLE " + meta_.quote_ident(name) + " RENAME TO " +
                  meta_.quote_ident(new_name));
    return {false, "", "SQLite 只支持重命名表"};
  }
  if (be == "sqlserver") {
    if (kind == ObjectKind::Table)
      return exec("EXEC sp_rename '" + schema + "." + name + "', '" + new_name + "'");
    return {false, "", "SQL Server 需要用 sp_rename 且对象类型有限"};
  }
  if (be == "oracle") {
    if (kind == ObjectKind::Table)
      return exec("ALTER TABLE " + meta_.quote_ident(schema) + "." +
                  meta_.quote_ident(name) + " RENAME TO " +
                  meta_.quote_ident(new_name));
    return {false, "", "Oracle 只支持表/序列重命名"};
  }
  return {false, "", "该后端不支持重命名: " + be};
}

ObjectOpResult ObjectService::truncate(const std::string& schema,
                                       const std::string& table) {
  const std::string be = sess_.backend();
  if (be == "sqlite") {
    // SQLite 无 TRUNCATE
    return exec("DELETE FROM " + meta_.quote_ident(schema) + "." +
                meta_.quote_ident(table));
  }
  if (be == "sqlserver") {
    // FreeTDS 的 ODBC 通路不支持 TRUNCATE TABLE（驱动侧不转发），用 DELETE
    return exec("DELETE FROM " + meta_.quote_ident(schema) + "." +
                meta_.quote_ident(table));
  }
  if (be == "oracle") {
    return exec("TRUNCATE TABLE " + meta_.quote_ident(schema) + "." +
                meta_.quote_ident(table));
  }
  return exec("TRUNCATE TABLE " + meta_.quote_ident(schema) + "." +
              meta_.quote_ident(table));
}

ObjectOpResult ObjectService::drop(ObjectKind kind, const std::string& schema,
                                   const std::string& name, bool if_exists,
                                   bool cascade) {
  const std::string be = sess_.backend();
  if (kind == ObjectKind::Database) {
    // 整库/整 schema 删除：name 是目标数据库或 schema 名（schema 参数忽略）
    if (name.empty()) return {false, "", "数据库名不能为空"};
    if (be == "mysql" || be == "mariadb") {
      return exec(std::string("DROP DATABASE ") + (if_exists ? "IF EXISTS " : "") +
                  meta_.quote_ident(name));
    }
    if (be == "postgres") {
      return exec(std::string("DROP SCHEMA ") + (if_exists ? "IF EXISTS " : "") +
                  meta_.quote_ident(name) + (cascade ? " CASCADE" : ""));
    }
    if (be == "sqlserver") {
      return exec("DROP DATABASE " + meta_.quote_ident(name));
    }
    return {false, "", std::string("该后端不支持删除数据库/模式: ") + be};
  }
  const std::string obj = to_string(kind);
  std::string sql = "DROP " + obj + " ";
  // 各后端的 IF EXISTS 语法
  if (if_exists) {
    if (be == "mysql" || be == "mariadb" || be == "postgres" || be == "sqlite") {
      sql += "IF EXISTS ";
    } else if (be == "sqlserver") {
      // FreeTDS 的 ODBC 通路不支持 T-SQL 的 DROP ... IF EXISTS 形式
      // （ftds 会把它当语法错误）；SQL Server 从 2016 起支持，但驱动不支持，
      // 所以这里不加 IF EXISTS，由调用方容忍 "does not exist"。
    } else if (be == "oracle") {
      // Oracle 没有 DROP ... IF EXISTS；用 PL/SQL 块，这里保持简单直白
      // 由调用方决定是否容忍 "does not exist"
    }
  }
  sql += meta_.quote_ident(schema) + "." + meta_.quote_ident(name);
  if (cascade) {
    if (be == "oracle") sql += " CASCADE CONSTRAINTS";
    else if (be == "postgres") sql += " CASCADE";
  }
  return exec(sql);
}

}  // namespace uvcat
