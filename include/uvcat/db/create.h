#include <utility>
#pragma once
/**
 * 对象创建 —— 对标 参考实现的「新建数据库/表/视图/函数/用户/事件/表空间」。
 *
 * 设计：所有创建最终都是一条 DDL。本模块提供：
 *   1. 各对象的 DDL 模板生成（带正确的默认值与转义）
 *   2. 统一的执行入口（走 DbSession，可带权限校验）
 *
 * 不替用户猜语法：模板只填必填项，其余交给调用方传入的额外子句。
 */
#include <string>
#include <vector>

#include "uvcat/db/session.h"

namespace uvcat {

struct CreateDatabaseRequest {
  std::string name;
  std::string charset = "utf8mb4";
  std::string collation = "utf8mb4_unicode_ci";
};

struct CreateTableColumn {
  std::string name;
  std::string type;            ///< 完整类型串，如 "varchar(64)"
  bool        not_null = false;
  bool        auto_increment = false;
  std::string default_value;   ///< 原样拼接（可写 CURRENT_TIMESTAMP）
  std::string comment;
  bool        primary_key = false;
};

struct CreateTableRequest {
  std::string database;   ///< SQL Server：目标数据库（空 = 当前库）
  std::string schema;
  std::string name;
  std::vector<CreateTableColumn> columns;
  std::string engine = "InnoDB";
  std::string charset = "utf8mb4";
  std::string comment;
  /// 主键列名（多列 = 联合主键）；为空则用列上的 primary_key 标记
  std::vector<std::string> primary_key;
};

struct CreateViewRequest {
  std::string database;   ///< SQL Server：目标数据库（空 = 当前库）
  std::string schema;
  std::string name;
  std::string select_sql;      ///< SELECT 部分
  bool        or_replace = true;
};

struct CreateRoutineRequest {
  std::string schema;
  std::string name;
  std::string type = "PROCEDURE";   ///< PROCEDURE / FUNCTION
  std::string params;               ///< 参数列表原文
  std::string body;                 ///< BEGIN ... END
  std::string returns;              ///< FUNCTION 的返回类型
  std::string characteristics = "DETERMINISTIC";
};

struct CreateUserRequest {
  std::string name;
  std::string host = "%";           ///< MySQL 用
  std::string password;
  std::string privileges;           ///< 如 "SELECT,INSERT ON db.*"
};

struct CreateEventRequest {
  std::string schema;
  std::string name;
  std::string schedule;             ///< 如 "EVERY 1 DAY"
  std::string body;                 ///< DO 后面的语句
  bool        enabled = true;
};

struct CreateResult {
  // C++11：带默认成员初始化的类不是聚合，`{false, "", ""}` 这种写法会编不过，
  // 所以显式给一个默认构造 + 一个全参构造（调用点两种写法都有）。
  CreateResult() : ok(false) {}
  CreateResult(bool ok_, std::string sql_, std::string err_)
      : ok(ok_), sql(std::move(sql_)), error(std::move(err_)) {}
  bool ok;
  std::string sql;                  ///< 实际执行的 DDL（便于审计）
  std::string error;
};

/// 生成 + 执行
class ObjectCreator {
 public:
  enum class Dialect { MySQL, PostgreSQL, SQLServer, Oracle, SQLite };

  ObjectCreator(DbSession& sess, Dialect d) : sess_(sess), dialect_(d) {}

  CreateResult create_database(const CreateDatabaseRequest& r);
  CreateResult create_table(const CreateTableRequest& r);
  CreateResult create_view(const CreateViewRequest& r);
  CreateResult create_routine(const CreateRoutineRequest& r);
  CreateResult create_user(const CreateUserRequest& r);
  CreateResult create_event(const CreateEventRequest& r);
  CreateResult create_tablespace(const std::string& name, const std::string& path);
  CreateResult execute_ddl(const std::string& ddl);

  /// 只生成 SQL 不执行（预览）
  static std::string build_create_table(const CreateTableRequest& r,
                                        Dialect d);
  static std::string build_create_view(const CreateViewRequest& r, Dialect d);
  static std::string build_create_database(const CreateDatabaseRequest& r,
                                           Dialect d);
  /// 表空间 DDL 生成（Oracle / SQL Server；SQL Server 需要当前数据库名）
  static std::string build_create_tablespace_mysql(
      const std::string& name, const std::string& path);
  static std::string build_create_tablespace_oracle(
      const std::string& name, const std::string& path);
  static std::string build_create_tablespace_mssql(
      const std::string& db_name, const std::string& name,
      const std::string& path);

 private:
  DbSession& sess_;
  Dialect dialect_;
};

}  // namespace uvcat
