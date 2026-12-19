#pragma once
/**
 * 元数据抽象 —— 每种后端实现自己的对象树查询。
 *
 * 为什么要单独一层
 * ----------------
 * MySQL 用 information_schema，PostgreSQL 用 pg_catalog + information_schema，
 * SQLite 用 PRAGMA，Redis 用 SCAN/TYPE，MongoDB 用 listCollections。
 * 它们的查询方式完全不同，但**返回的结构可以统一**，于是：
 *
 *   - Web 层只认 MetadataProvider
 *   - 前端只认统一的 TableInfo / ColumnInfo ...
 *   - 每个后端只写自己那份 SQL 映射
 */
#include <memory>
#include <string>
#include <vector>

#include "uvcat/db/session.h"

namespace uvcat {

// ---- 统一的数据结构（各后端映射到这些）----

struct SchemaInfo {
  std::string name;
  std::string charset;      ///< 无此概念时留空
  std::string collation;
};

/// 服务器级数据库（SQL Server 的 sys.databases；其它后端通常用 schema 列表）。
struct DatabaseInfo {
  std::string name;
  bool        is_system = false;
  std::string state;
};

struct TableInfo {
  std::string name;
  std::string type;         ///< BASE TABLE / VIEW / COLLECTION / KEYSPACE
  std::string engine;       ///< 无此概念时留空
  std::string collation;
  uint64_t    rows_estimate = 0;
  uint64_t    data_length = 0;
  uint64_t    index_length = 0;
  std::string comment;
  std::string schema;       ///< SQL Server：对象所属 schema（dbo 等）
};

struct ColumnInfo {
  std::string name;
  std::string data_type;
  std::string column_type;
  std::string is_nullable;
  std::string column_key;
  std::string column_default;
  std::string extra;
  std::string comment;
  uint32_t    ordinal = 0;
};

struct IndexInfo {
  std::string name;
  bool        unique = false;
  std::string column;
  uint32_t    seq = 0;
  std::string index_type;
};

struct ForeignKeyInfo {
  std::string name;
  std::string column;
  std::string ref_schema;
  std::string ref_table;
  std::string ref_column;
  std::string on_update;
  std::string on_delete;
};

struct TriggerInfo {
  std::string name;
  std::string event;
  std::string table;
  std::string timing;
  std::string statement;
  /// 完整 CREATE TRIGGER 定义（后端可得时给出；MySQL 走 SHOW CREATE TRIGGER，
  /// PG/SQL Server/SQLite 直接取元数据里的定义，Oracle 由字段合成）。
  std::string ddl;
  std::string schema;       ///< SQL Server：对象所属 schema
  std::string comment;      ///< 注释（后端可得时）
};

struct RoutineInfo {
  std::string name;
  std::string type;        ///< PROCEDURE / FUNCTION
  std::string ddl;         ///< SHOW CREATE {PROCEDURE|FUNCTION}
  std::string signature;   ///< 参数签名，如 "(x int4)"；`.uvb`/`.nb3` 的对象名要用 name+signature
  std::string schema;      ///< SQL Server：对象所属 schema
  std::string comment;     ///< 注释（后端可得时）
};

struct EventInfo {
  std::string name;
  std::string status;      ///< ENABLED / DISABLED
  std::string ddl;         ///< SHOW CREATE EVENT
  std::string last_executed;   ///< 上次执行时间（无则空）
  std::string starts;          ///< STARTS 时间
  std::string ends;            ///< ENDS 时间
  std::string interval_value;  ///< 间隔数值（EVERY n ...）
  std::string interval_field;  ///< 间隔单位（DAY / HOUR ...）
  std::string execute_at;      ///< 单次执行时间（AT ...）
  std::string body;            ///< EVENT_DEFINITION（DO 后面的语句）
  std::string comment;         ///< EVENT_COMMENT
};

struct UserInfo {
  std::string name;
  std::string host;        ///< MySQL 用；PG 为空
  std::string plugin;      ///< 认证插件
  std::string privileges;  ///< 权限摘要
};

struct ViewInfo {
  std::string name;
  std::string is_updatable;
  std::string definition;
  std::string schema;      ///< SQL Server：对象所属 schema
  std::string comment;     ///< 注释（后端可得时）
};

// ---- 表空间 / 分区 ----

/// 一个表空间。字段按各后端能拿到的程度填充，拿不到的留空。
struct TablespaceInfo {
  std::string name;
  std::string type;        ///< MySQL: SPACE_TYPE；Oracle: PERMANENT/TEMPORARY/UNDO；PG: 空
  uint64_t size_bytes = 0; ///< 总大小；0 = 后端报不出
  uint64_t used_bytes = 0; ///< 已用；0 = 后端报不出
  bool     used_known = false;  ///< true 时 used_bytes 才是有效值（0 也可能是真实值）
  bool     autoextend = false;  ///< 自动扩展；拿不到时 false
};

/// 一个分区。`subpartition` 非空表示这是二级分区。
struct PartitionInfo {
  std::string partition;
  std::string subpartition;   ///< 该行是子分区时非空
  uint64_t    rows = 0;       ///< 行数估算
  uint64_t    size_bytes = 0; ///< 分区段大小；0 = 后端报不出
  std::string high_value;     ///< 边界值原文（MySQL PARTITION_DESCRIPTION / PG 边界 / Oracle HIGH_VALUE）
  std::string tablespace;     ///< 分区所在表空间（能报出时）
  std::string method;         ///< RANGE / LIST / HASH / KEY 等，表级属性
};

// ---- 外键关系图（ER 图数据）----

/// 关系图的一个节点：一张表。`table` 在 `schema` 内唯一。
///
/// `rows` 是**真实行数**（`COUNT(*)`），不是估算值 —— 前端在节点上直接显示
/// 它会和用户 `SELECT COUNT(*)` 的结果对不上就没人信了。视图不参与，只列基表。
struct RelationNode {
  std::string              table;
  std::vector<std::string> columns;
  uint64_t                 rows = 0;
};

/// 关系图的一条边：一条外键。`from` / `to` 都是同一 `schema` 内的表名，
/// 与节点的 `table` 对应。
struct RelationEdge {
  std::string from;
  std::string to;
  std::string column;
  std::string ref_column;
  std::string on_delete;   ///< CASCADE / SET NULL / RESTRICT / NO ACTION / SET DEFAULT
  std::string on_update;   ///< 同上；图里不画，但信息完整
  std::string name;        ///< 约束名
};

/// 一个 schema 的外键关系图。
struct RelationGraph {
  std::string              schema;
  std::vector<RelationNode> nodes;
  std::vector<RelationEdge> edges;
};


// ---- 对象搜索 ----

/// 搜索范围。`columns` 只覆盖基表的列（视图列不参与，避免同一逻辑表
/// 因视图出现两条同名结果）。
enum class SearchScope {
  Tables,   ///< 表名 / 视图名
  Columns,  ///< 列名（仅基表）
  Both,
};

struct SearchOptions {
  std::string pattern;              ///< LIKE 语义，`%` / `_` 由调用方给出
  SearchScope scope = SearchScope::Both;
  bool        case_sensitive = false;
  size_t      limit = 200;
};

/// 一条搜索结果。
///
/// - 表 / 视图命中：`column` 留空（JSON 里不出现该字段），`kind` 为
///   "table" 或 "view"，`match` 是表名；
/// - 列命中：`column` 为列名，`kind` 为 "column"，`match` 是列名。
struct SearchHit {
  std::string schema;
  std::string table;
  std::string column;
  std::string kind;
  std::string match;
};

/// 元数据提供者接口。
///
/// 每个后端实现一个。能力不支持的方法返回 true + 空结果
/// （这样上层不需要判断能力位，直接展示空列表）。
class MetadataProvider {
 public:
  virtual ~MetadataProvider() = default;

  /// SQL Server：设置本次元数据查询针对的数据库（dbo 等 schema 都在库内）。
  virtual void set_database(const std::string& db) { (void)db; }
  virtual std::string database() const { return std::string(); }
  /// 服务器级数据库列表；不支持的后端返回 false。
  virtual bool list_databases(std::vector<DatabaseInfo>* out, std::string* err) {
    (void)out;
    if (err) *err = "该后端不支持数据库列表";
    return false;
  }
  /// 完整表名（SQL Server 为 [db].[schema].[table]；其它后端 schema.table）
  virtual std::string table_ref(const std::string& schema,
                                const std::string& table) {
    if (schema.empty()) return quote_ident(table);
    return quote_ident(schema) + "." + quote_ident(table);
  }
  /// 当前数据库的系统目录前缀（SQL Server: [db].；其它后端留空）
  virtual std::string catalog_prefix() { return std::string(); }

  virtual bool list_schemas(std::vector<SchemaInfo>* out, std::string* err) = 0;
  virtual bool list_tables(const std::string& schema,
                           std::vector<TableInfo>* out, std::string* err) = 0;
  virtual bool list_columns(const std::string& schema, const std::string& table,
                            std::vector<ColumnInfo>* out, std::string* err) = 0;
  virtual bool list_indexes(const std::string& schema, const std::string& table,
                            std::vector<IndexInfo>* out, std::string* err) = 0;
  virtual bool list_foreign_keys(const std::string& schema,
                                 const std::string& table,
                                 std::vector<ForeignKeyInfo>* out,
                                 std::string* err) = 0;
  virtual bool list_triggers(const std::string& schema,
                             std::vector<TriggerInfo>* out, std::string* err) = 0;
  virtual bool list_views(const std::string& schema,
                          std::vector<ViewInfo>* out, std::string* err) = 0;
  /// 存储过程 / 函数
  virtual bool list_routines(const std::string& schema,
                             std::vector<RoutineInfo>* out,
                             std::string* err) { (void)schema;(void)out;(void)err; return true; }

  /// 事件调度器
  virtual bool list_events(const std::string& schema,
                           std::vector<EventInfo>* out,
                           std::string* err) { (void)schema;(void)out;(void)err; return true; }

  /// 数据库用户 / 角色
  virtual bool list_users(std::vector<UserInfo>* out, std::string* err) {
    (void)out; (void)err; return true;
  }

  /// 表空间列表。
  ///
  /// 默认实现返回 `false` 并写 `err`：表空间不是所有后端都有的概念，调用方
  /// 需要据此回 `ok:false`，**不能**用空数组冒充「一个都没有」。
  /// `source` 非空时写回数据来源（`"catalog"` / `"user_view"`），权限不足
  /// 降级到 USER_* 视图的实现在这里标 `"user_view"`。
  virtual bool list_tablespaces(std::vector<TablespaceInfo>* out,
                                std::string* err,
                                std::string* source = nullptr) {
    (void)out;
    (void)source;
    if (err) *err = "该后端不支持表空间浏览";
    return false;
  }

  /// 指定表的分区列表。`source` 语义同 list_tablespaces。
  ///
  /// 非分区表返回 `true` + 空列表（这是真实结果，不是「查不到」）；
  /// 后端没有分区概念时返回 `false`，由路由回 `ok:false` + `unsupported`。
  virtual bool list_partitions(const std::string& schema,
                               const std::string& table,
                               std::vector<PartitionInfo>* out,
                               std::string* err,
                               std::string* source = nullptr) {
    (void)schema; (void)table; (void)out; (void)source;
    if (err) *err = "该后端不支持分区浏览";
    return false;
  }

  /// 一个 schema 的外键关系图（ER 图数据）：全部基表的列与真实行数，加上
  /// 所有外键边。
  ///
  /// 与 `list_foreign_keys`（单表、按需）不同，这里一次返回整个 schema：
  /// 前端画图需要完整的节点集合，逐表往返既慢又会漏掉孤立表。
  /// 默认实现返回 `false` 并写 `err`：没有可靠外键目录的后端（Mongo / Redis）
  /// 必须由路由回 `ok:false` + `code:"unsupported"`，**不能**用空图冒充
  /// 「这个库没有关系」。
  virtual bool relations(const std::string& schema, RelationGraph* out,
                         std::string* err) {
    (void)schema;
    (void)out;
    if (err) *err = "该后端不支持外键关系图";
    return false;
  }

  /// 跨 schema 按名搜索表 / 列。
  ///
  /// `schemas` 为待搜索的 schema 列表（调用方负责决定省略时取哪些）。
  /// 结果按 (schema, table, column) 排序，最多 `opts.limit` 条；被截断时
  /// `truncated` 置 true。
  ///
  /// 默认实现基于 list_tables / list_columns 逐个列举后在内存里做 LIKE
  /// 匹配；MySQL / PostgreSQL 覆写为单条 information_schema / pg_catalog
  /// 查询，大小写规则交给各自的排序规则（PG 用 ILIKE）。
  virtual bool search_objects(const std::vector<std::string>& schemas,
                              const SearchOptions& opts,
                              std::vector<SearchHit>* out,
                              bool* truncated,
                              std::string* err = nullptr);

  virtual bool show_create_table(const std::string& schema,
                                 const std::string& table,
                                 std::string* ddl, std::string* err) = 0;

  /// 参数占位符：MySQL/SQLite 是 "?"，PostgreSQL 是 "$1"、"$2"...
  /// @param ordinal 从 1 开始的参数序号
  virtual std::string placeholder(size_t ordinal) {
    (void)ordinal;
    return "?";
  }

  /// 标识符转义（各后端规则不同）
  virtual std::string quote_ident(const std::string& ident) = 0;
  /// 字符串字面量转义
  virtual std::string quote_literal(const std::string& v) = 0;
};

/// 按后端类型创建元数据提供者；不支持的返回 nullptr。
std::unique_ptr<MetadataProvider> make_metadata_provider(DbKind kind,
                                                        DbSession& session);

/// Oracle 专用实现（定义在 oracle_metadata.cpp）
std::unique_ptr<MetadataProvider> make_oracle_metadata_provider(DbSession& session);

/// SQL Server 专用实现（定义在 mssql_metadata.cpp）
std::unique_ptr<MetadataProvider> make_mssql_metadata_provider(DbSession& session);

/// SQLite 专用实现（定义在 sqlite_metadata.cpp）
std::unique_ptr<MetadataProvider> make_sqlite_metadata_provider(DbSession& session);

/// PostgreSQL 专用实现（定义在 pg_metadata.cpp）
std::unique_ptr<MetadataProvider> make_pg_metadata_provider(DbSession& session);

}  // namespace uvcat
