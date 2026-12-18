#pragma once
/**
 * 对象定义编辑 —— 视图 / 例程 / 触发器 / 事件（Navicat Object Designer 的后端）。
 *
 * 与 `TableAlterer` 的分工：改表走 `alter.h`；这里是已经存在的非表对象：
 *   - 视图：改 SELECT 定义（MySQL/PG/Oracle `CREATE OR REPLACE VIEW`，
 *     SQL Server `CREATE OR ALTER VIEW`，SQLite 事务内 DROP + CREATE）；
 *   - 例程（存储过程/函数）：改定义。MySQL 没有 CREATE OR REPLACE
 *     PROCEDURE/FUNCTION，走 DROP + CREATE；PG/Oracle `CREATE OR REPLACE`；
 *     SQL Server `CREATE OR ALTER`；SQLite 无例程 → UNSUPPORTED；
 *   - 触发器：改定义/局部字段。MySQL 与 SQLite 走 DROP + CREATE
 *     （SQLite 包事务）；PG 14+ / SQL Server / Oracle 用 OR REPLACE / OR ALTER；
 *   - 事件（MySQL/MariaDB 专有）：ENABLE / DISABLE 或改 ON SCHEDULE / DO /
 *     COMMENT；其它后端 UNSUPPORTED。
 *
 * 所有入口都先按元数据确认对象存在并解析实际名字（Oracle 大写标识符），
 * 生成 SQL 列表可由 preview 只预览不执行。
 */
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

struct AlterObjectResult {
  bool ok = false;
  bool unsupported = false;
  std::string code;
  std::string error;
  std::string object;
  std::string schema;
  std::string name;
  std::vector<std::string> sql;
  bool preview = false;
};

struct AlterViewOptions {
  std::string schema;
  std::string name;
  std::string select_sql;   ///< SELECT 定义（不含 CREATE VIEW ... AS）
  bool preview = false;
};

struct AlterRoutineOptions {
  std::string schema;
  std::string name;
  std::string routine_type;  ///< PROCEDURE / FUNCTION（可空，按元数据推断）
  std::string definition;    ///< 完整 CREATE/ALTER 语句；非空时优先使用
  std::string params;        ///< 无 definition 时构造 CREATE 用
  std::string returns;
  std::string body;
  std::string characteristics;
  bool preview = false;
};

struct AlterTriggerOptions {
  std::string schema;
  std::string name;
  std::string action;        ///< 空 = 修改已有；create / drop
  std::string definition;    ///< 完整 CREATE TRIGGER；可空（按字段构造）
  std::string timing;        ///< BEFORE / AFTER / INSTEAD OF
  std::string event;         ///< INSERT / UPDATE / DELETE
  std::string table;
  std::string statement;     ///< FOR EACH ROW 后面的语句
  bool preview = false;
};

struct AlterEventOptions {
  std::string schema;
  std::string name;
  std::string action;        ///< enable / disable / create / drop
  std::string definition;    ///< 完整 CREATE EVENT
  std::string schedule;      ///< ON SCHEDULE 后面的原文
  std::string body;          ///< DO 后面的语句
  std::string comment;
  bool has_comment = false;
  bool enabled = false;
  bool has_enabled = false;
  bool preview = false;
};

class ObjectAlterer {
 public:
  ObjectAlterer(DbSession& sess, MetadataProvider& meta)
      : sess_(sess), meta_(meta) {}

  AlterObjectResult alter_view(const AlterViewOptions& opt);
  AlterObjectResult alter_routine(const AlterRoutineOptions& opt);
  AlterObjectResult alter_trigger(const AlterTriggerOptions& opt);
  AlterObjectResult alter_event(const AlterEventOptions& opt);

 private:
  AlterObjectResult run_steps(const AlterObjectResult& base, bool transactional);
  DbSession& sess_;
  MetadataProvider& meta_;
};

}  // namespace uvcat
