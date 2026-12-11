#pragma once
/**
 * uvcat — 基于 libuvcpp 的 Web 数据库管理工具
 *
 * 设计原则
 * --------
 * 1. 业务代码只依赖本项目的抽象接口；具体数据库驱动可替换。
 * 2. handler 内不做阻塞操作；DB 调用一律走异步门面。
 * 3. 每个连接分配一个独立的 DB client（libuvcpp 约定「一个 client 一个连接」）。
 *
 * 第一阶段只实现 MySQL，其余后端预留接口。
 */

#include <string>
#include <vector>
#include <cstdint>

namespace uvcat {

/// 支持的数据库类型
enum class DbKind {
  MySQL,
  MariaDB,
  PostgreSQL,
  SQLite,
  MongoDB,
  SQLServer,
  Oracle,
  Redis,
  Snowflake,
};

inline const char* to_string(DbKind k) {
  switch (k) {
    case DbKind::MySQL:      return "mysql";
    case DbKind::MariaDB:    return "mariadb";
    case DbKind::PostgreSQL: return "postgres";
    case DbKind::SQLite:     return "sqlite";
    case DbKind::MongoDB:    return "mongodb";
    case DbKind::SQLServer:  return "sqlserver";
    case DbKind::Oracle:     return "oracle";
    case DbKind::Redis:      return "redis";
    case DbKind::Snowflake:  return "snowflake";
  }
  return "unknown";
}

inline DbKind db_kind_from_string(const std::string& s) {
  if (s == "mysql")     return DbKind::MySQL;
  if (s == "mariadb")   return DbKind::MariaDB;
  if (s == "postgres" || s == "postgresql") return DbKind::PostgreSQL;
  if (s == "sqlite")    return DbKind::SQLite;
  if (s == "mongodb")   return DbKind::MongoDB;
  if (s == "sqlserver") return DbKind::SQLServer;
  if (s == "oracle")    return DbKind::Oracle;
  if (s == "redis")     return DbKind::Redis;
  if (s == "snowflake") return DbKind::Snowflake;
  return DbKind::MySQL;
}

/// 连接描述
struct ConnectionSpec {
  DbKind      kind = DbKind::MySQL;
  /// 显示名 / 保存连接的主键（`/api/connections*`）；为空表示临时连接
  std::string name;
  std::string group;         ///< 分组（仅展示用）
  std::string color;         ///< 颜色（仅展示用，如 #336699）
  std::string host = "127.0.0.1";
  uint16_t    port = 0;      ///< 0 = 按 kind 取默认
  std::string user;
  /// 口令：默认只在内存中；仅当 save_password=true 时由 ConnectionStore 落盘
  std::string password;
  std::string database;
  std::string charset = "utf8mb4";
  uint32_t    connect_timeout_sec = 10;
  /// 是否把口令写入 <data-dir>/connections.json（默认不写）
  bool        save_password = false;
  /// SSL 模式：空 = 驱动默认；disable / require / verify-ca / verify-identity
  std::string ssl_mode;
  std::string ssl_ca;
  std::string ssl_cert;
  std::string ssl_key;

  /// 按类型取默认端口
  uint16_t default_port() const {
    switch (kind) {
      case DbKind::MySQL: case DbKind::MariaDB: return 3306;
      case DbKind::PostgreSQL: return 5432;
      case DbKind::SQLServer:  return 1433;
      case DbKind::Oracle:     return 1521;
      case DbKind::MongoDB:    return 27017;
      case DbKind::Redis:      return 6379;
      case DbKind::Snowflake:  return 443;
      case DbKind::SQLite:     return 0;
    }
    return 3306;
  }
  uint16_t effective_port() const { return port ? port : default_port(); }

  /// 生成 libuvcpp 的 DSN，例如 mysql://user:pass@127.0.0.1:3306/db
  std::string to_dsn() const;
};

/// 查询结果的一列
struct ColumnMeta {
  std::string name;
  std::string type;      ///< 驱动报告的原始类型名
  bool        nullable = true;
};

/// 查询结果集
struct ResultSet {
  std::vector<ColumnMeta>       columns;
  std::vector<std::vector<std::string>> rows;
  uint64_t affected_rows = 0;
  uint64_t elapsed_ms = 0;
  bool     ok = false;
  std::string error;

  size_t column_count() const { return columns.size(); }
  size_t row_count() const { return rows.size(); }
};

}  // namespace uvcat
