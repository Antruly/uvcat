#pragma once
/**
 * 改表（ALTER 设计器）—— 只做表结构变更，不做数据迁移。
 *
 * 与 `ObjectCreator` 的分工
 * ------------------------
 * `ObjectCreator` 只生成 CREATE；这里生成并执行 ALTER TABLE。两者都按方言
 * 分开拼 SQL —— 同样的「加一列」在 SQL Server / Oracle 上并不是
 * `ADD COLUMN`（前者是 `ADD`，后者是 `ADD (col type)`），不能一份 SQL 打天下。
 *
 * 设计约束
 * --------
 *   1. **不猜**：生成前先用 `MetadataProvider` 校验表 / 列 / 索引是否存在，
 *      列名取元数据里的实际大小写（Oracle 未加引号的对象是大写）。
 *   2. **不支持就明说**：返回 `code:"UNSUPPORTED"`，错误串里带后端名，
 *      不生成一条注定失败的 SQL。
 *   3. **SQL 可见**：`build()` 只生成、不执行；路由的 preview 直接用它。
 *   4. 一个事务内执行（MySQL / Oracle 的 DDL 会隐式提交，见 `AlterResult`
 *      的 `ddl_implicit_commit` 标记与警告）。
 *
 * SQLite 的特殊之处
 * -----------------
 * SQLite 没有 `ALTER COLUMN TYPE`，也不能直接改列的 NULL / DEFAULT 约束；
 * 3.35 之前也没有 `DROP COLUMN`。这些都走「临时表 + 数据搬迁 + 索引/触发器重建」：
 *
 *   PRAGMA foreign_keys=OFF;
 *   CREATE TABLE "<t>__uvcat_new" (...);
 *   INSERT INTO "<t>__uvcat_new" (...) SELECT ... FROM "<t>";
 *   DROP TABLE "<t>";
 *   ALTER TABLE "<t>__uvcat_new" RENAME TO "<t>";
 *   -- 重新创建原显式索引、UNIQUE/FK 约束、触发器，并恢复 AUTOINCREMENT 序号
 *   PRAGMA foreign_keys=ON;
 *
 * 重建默认不开启（`plan.rebuild=false` 时 modify 回 UNSUPPORTED），因为重建
 * 会重写 DDL，用户应当先看 preview 再决定；失败整体回滚。
 */
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

enum class AlterDialect { MySQL, PostgreSQL, SQLServer, Oracle, SQLite };

/// `DbSession::backend()` -> 方言。不认识的 SQL 后端（redis/mongodb）返回
/// false，由路由回 UNSUPPORTED。
bool alter_dialect_from_backend(const std::string& backend, AlterDialect* out);

/// 人类可读名："MySQL" / "PostgreSQL" / "SQL Server" / "Oracle" / "SQLite"。
const char* alter_dialect_name(AlterDialect d);

struct AlterAddColumn {
  std::string name;
  std::string type;            ///< 完整类型串，如 "VARCHAR(200)"
  bool        nullable = true;
  bool        has_default = false;
  std::string default_value;   ///< 原样拼接（可写 0 / CURRENT_TIMESTAMP）
  bool        auto_increment = false;
};

struct AlterModifyColumn {
  std::string name;
  std::string type;            ///< 为空表示沿用现有类型
  bool        has_nullable = false;
  bool        nullable = true;
  bool        has_default = false;
  std::string default_value;
};

struct AlterAddIndex {
  std::string              name;
  std::vector<std::string> columns;
  bool                     unique = false;
};

struct AlterAddForeignKey {
  std::string              name;
  std::vector<std::string> columns;
  std::string              ref_schema;   ///< 空 = 当前 schema
  std::string              ref_table;
  std::vector<std::string> ref_columns;
  std::string              on_update;    ///< "" / NO ACTION / RESTRICT / CASCADE / SET NULL / SET DEFAULT
  std::string              on_delete;
};

struct AlterAddConstraint {
  std::string              kind;         ///< primary_key | unique | check
  std::string              name;
  std::vector<std::string> columns;      ///< primary_key / unique
  std::string              expression;   ///< check 表达式（原样拼接）
};

struct AlterColumnComment {
  std::string name;
  std::string comment;
};

struct AlterPlan {
  std::vector<AlterAddColumn>    add_columns;
  std::vector<std::string>       drop_columns;
  std::vector<AlterModifyColumn> modify_columns;
  std::vector<AlterAddIndex>     add_indexes;
  std::vector<std::string>       drop_indexes;
  std::vector<AlterAddForeignKey> add_foreign_keys;
  std::vector<std::string>       drop_foreign_keys;
  std::vector<AlterAddConstraint> add_constraints;
  std::vector<std::string>       drop_constraints;
  bool has_table_comment = false;
  std::string table_comment;
  std::vector<AlterColumnComment> column_comments;
  /// SQLite：允许为 modify（以及 <3.35 的 drop column）重建表。
  bool rebuild = false;

  bool empty() const {
    return add_columns.empty() && drop_columns.empty() &&
           modify_columns.empty() && add_indexes.empty() &&
           drop_indexes.empty() && add_foreign_keys.empty() &&
           drop_foreign_keys.empty() && add_constraints.empty() &&
           drop_constraints.empty() && !has_table_comment &&
           column_comments.empty();
  }
};

struct AlterStep {
  AlterStep() {}
  AlterStep(std::string a, std::string s)
      : action(std::move(a)), sql(std::move(s)) {}
  std::string action;   ///< add_column / drop_column / modify_column / ...
  std::string sql;
};

struct AlterResult {
  bool        ok = false;
  bool        unsupported = false;
  std::string code;            ///< 失败时的机器码；UNSUPPORTED / invalid_plan
  std::string error;
  std::string backend;         ///< DbSession::backend()
  std::string dialect_name;    ///< "MySQL" ...
  std::vector<AlterStep> steps;
  std::vector<std::string> warnings;
  bool rebuilt = false;
  /// 本次是否借用了调用方已经打开的事务（不再自行 begin/commit）。
  bool in_outer_transaction = false;
  /// MySQL / Oracle 的 DDL 会隐式提交，失败时无法回滚已执行的语句。
  bool ddl_implicit_commit = false;
  /// 控制连接（ODBC 的 SQL Server / Oracle）在事务内遇到 DDL 失败后会留下
  /// 一条「无对应 BEGIN」的悬挂事务，驱动不让我们再 begin/commit。这里记下
  /// 来，路由层据此重建会话，别把坏连接留给下一次请求。
  bool connection_unusable = false;
};

/// 表结构 ALTER 生成 + 执行。
class TableAlterer {
 public:
  TableAlterer(DbSession& sess, MetadataProvider& meta, AlterDialect dialect)
      : sess_(sess), meta_(meta), dialect_(dialect) {}

  /// 只生成 SQL，不执行（preview）。
  AlterResult build(const std::string& schema, const std::string& table,
                    const AlterPlan& plan);

  /// 生成并在一个事务里执行。失败时尽量整体回滚。
  AlterResult apply(const std::string& schema, const std::string& table,
                    const AlterPlan& plan);

 private:
  DbSession&        sess_;
  MetadataProvider& meta_;
  AlterDialect      dialect_;

  /// 生成索引 DDL（各后端 schema 前缀规则不同）
  std::string create_index_sql(const std::string& schema,
                               const std::string& table,
                               const std::string& name,
                               const std::vector<std::string>& cols,
                               bool unique) const;

  /// 索引若由约束（主键/唯一）支撑，返回约束名；否则空串。
  /// PG / SQL Server / Oracle 删这类索引必须删约束。
  std::string resolve_index_constraint(const std::string& schema,
                                       const std::string& table,
                                       const std::string& index) const;

  /// 该索引是否支撑主键（PG / SQL Server / Oracle）。名字各后端不同，
  /// 不能只认 "PRIMARY"。
  bool is_primary_index(const std::string& schema, const std::string& table,
                        const std::string& index) const;

  /// SQL Server 列的 DEFAULT 约束名（其它后端返回空串）。删列前要先删它。
  std::string resolve_default_constraint(const std::string& schema,
                                         const std::string& table,
                                         const std::string& column) const;

  /// MySQL MODIFY 需要把原默认值一起写回，否则改类型会把默认值丢掉。
  /// 数值原样、时间函数原样、其它按字符串字面量转义。
  std::string mysql_default_expr(const ColumnInfo& c) const;

  /// SQLite 临时表重建（modify 类型 / 3.35 前的删列）。
  bool build_sqlite_rebuild(const std::string& schema,
                            const std::string& table,
                            const std::vector<ColumnInfo>& cols,
                            const std::string& ddl, const AlterPlan& plan,
                            std::vector<AlterStep>* steps,
                            std::vector<std::string>* warnings,
                            std::string* err, bool* unsupported);
};

}  // namespace uvcat
