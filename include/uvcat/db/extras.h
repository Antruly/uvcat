#pragma once
/**
 * 附加元数据：执行计划、权限、序列、字符集。
 *
 * 这些各后端差异很大，所以每个操作在实现里按 backend() 分支。
 * 上层只看到一个统一的 JSON。
 */
#include <string>
#include <vector>

#include "uvcat/db/explain_tree.h"
#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

/// 序列（PostgreSQL / Oracle 有；MySQL 8 无）
struct SequenceInfo {
  std::string name;
  std::string start_value;
  std::string increment;
  std::string min_value;
  std::string max_value;
  std::string cycle;
};

/// 权限条目（谁对什么有什么权限）
struct PrivilegeInfo {
  std::string grantee;    ///< 用户/角色
  std::string grantee_host; ///< MySQL 专用
  std::string privilege;  ///< SELECT / INSERT / ALL PRIVILEGES ...
  std::string object;     ///< 对象名（*.* 表示全局）
  std::string grantable;  ///< YES / NO
};

/// 字符集 / 排序规则
struct CharsetInfo {
  std::string charset;
  std::string description;
  std::string default_collation;
  std::string maxlen;
};

struct ExplainResult {
  bool ok = false;
  std::string format;         ///< "json" / "text"
  std::string plan;           ///< 原生计划文本（JSON 或表格）
  std::vector<std::vector<std::string>> rows;  ///< 表格形式（非 JSON）
  std::vector<std::string> columns;
  std::string error;
};

class ExtrasService {
 public:
  ExtrasService(DbSession& sess, MetadataProvider& meta)
      : sess_(sess), meta_(meta) {}

  /// 执行计划：MySQL/PG/SQL Server/Oracle 支持 JSON，SQLite 用 QUERY PLAN
  ExplainResult explain(const std::string& sql);

  /// 结构化执行计划（`/api/explain` 的 `format:"tree"`）：
  /// 重新按后端取一次原生计划并解析成 `ExplainNode` 树。
  ExplainTree explain_tree(const std::string& sql);

  /// 序列列表（PG/Oracle）；其它返回空
  bool list_sequences(const std::string& schema,
                      std::vector<SequenceInfo>* out, std::string* err);

  /// 权限列表
  bool list_privileges(const std::string& schema,
                       std::vector<PrivilegeInfo>* out, std::string* err);

  /// 授予权限（生成并执行 GRANT）
  bool grant(const std::string& grantee, const std::string& privileges,
             const std::string& object, bool with_grant_option,
             std::string* sql_out, std::string* err);

  /// 回收权限
  bool revoke(const std::string& grantee, const std::string& privileges,
              const std::string& object, std::string* sql_out, std::string* err);

  /// 字符集/排序规则列表
  bool list_charsets(std::vector<CharsetInfo>* out, std::string* err);

  // ---------- 用户管理 ----------

  /// 修改密码
  bool alter_password(const std::string& user, const std::string& host,
                      const std::string& new_password, std::string* sql_out,
                      std::string* err);

  /// 修改用户属性（MySQL: ACCOUNT LOCK/UNLOCK / PASSWORD EXPIRE；
  /// PG: LOGIN/NOLOGIN / SUPERUSER / CREATEDB / CREATEROLE）
  bool alter_user(const std::string& user, const std::string& host,
                  const std::string& attributes, std::string* sql_out,
                  std::string* err);

  /// 删除用户
  bool drop_user(const std::string& user, const std::string& host,
                 std::string* sql_out, std::string* err);

  /// 用户详情（含属性）
  struct UserDetail {
    std::string name;
    std::string host;
    std::string attributes;   ///< 原样展示的属性串
    std::string created;
  };
  bool list_user_details(std::vector<UserDetail>* out, std::string* err);

  /// 服务器级权限（MySQL: *.*；PG: 角色属性 + 库级权限）
  bool list_server_privileges(std::vector<PrivilegeInfo>* out, std::string* err);

 private:
  /// Oracle PLAN_TABLE 的 STATEMENT_ID：进程内唯一、<= 30 字符。
  static std::string oracle_statement_id();

  DbSession& sess_;
  MetadataProvider& meta_;
};

}  // namespace uvcat
