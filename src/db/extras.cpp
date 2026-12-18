#include "uvcat/db/extras.h"

#include <climits>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unistd.h>

namespace uvcat {

namespace {
std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}

/// 去掉结尾分号与空白（EXPLAIN 前缀后面直接接语句）。
std::string strip_trailing(const std::string& sql) {
  std::string q = sql;
  while (!q.empty() && (q.back() == ';' || q.back() == ' ' ||
                        q.back() == '\n' || q.back() == '\t' ||
                        q.back() == '\r'))
    q.pop_back();
  return q;
}

/// SQL Server 的计划需要会话级 SET SHOWPLAN_ALL ON。同一个后端里其它请求
/// 也可能在跑（HTTP 层是并发的），所以对 `backend()=="sqlserver"` 的会话
/// 加一把进程内的锁，保证 SET → 取计划 → SET OFF 之间不插进别的语句。
std::mutex& sqlserver_showplan_lock() {
  static std::mutex m;
  return m;
}

}  // namespace

ExplainResult ExtrasService::explain(const std::string& sql) {
  const std::string be = sess_.backend();
  ExplainResult r;

  // 去掉结尾分号（EXPLAIN 后直接接语句）
  std::string q = sql;
  while (!q.empty() && (q.back() == ';' || q.back() == ' ' || q.back() == '\n'))
    q.pop_back();

  std::string explain_sql;
  if (be == "mysql" || be == "mariadb") {
    explain_sql = "EXPLAIN FORMAT=JSON " + q;
    r.format = "json";
  } else if (be == "postgres") {
    explain_sql = "EXPLAIN (FORMAT JSON) " + q;
    r.format = "json";
  } else if (be == "sqlite") {
    explain_sql = "EXPLAIN QUERY PLAN " + q;
    r.format = "table";
  } else if (be == "sqlserver") {
    // SQL Server 的执行计划需要会话级 SET SHOWPLAN_XML ON，但该 SET 之后
    // 会话里**只能**执行计划语句；FreeTDS 的 ODBC 对这种会话状态切换支持不好。
    // 这里退而用 SET STATISTICS PROFILE（把实际执行统计当计划返回）。
    r.error = "SQL Server 执行计划需会话级 SHOWPLAN；当前 ODBC 通路不支持，"
              "请用 sqlcmd/SSMS 查看，或改用 SET STATISTICS PROFILE 手工执行";
    return r;
  } else {
    r.error = "该后端不支持执行计划: " + be;
    return r;
  }

  ResultSet rs = sess_.query(explain_sql);
  if (!rs.ok) { r.error = rs.error; return r; }
  r.ok = true;

  if (r.format == "json") {
    // MySQL/PG 返回单元格里是 JSON 文本
    for (const auto& row : rs.rows) {
      for (const auto& c : row) {
        if (!r.plan.empty()) r.plan += "\n";
        r.plan += c;
      }
    }
  } else {
    for (const auto& col : rs.columns) r.columns.push_back(col.name);
    r.rows = rs.rows;
  }
  return r;
}

ExplainTree ExtrasService::explain_tree(const std::string& sql) {
  const std::string be = sess_.backend();
  const std::string q = strip_trailing(sql);

  if (be == "mysql" || be == "mariadb") {
    ResultSet rs = sess_.query("EXPLAIN FORMAT=JSON " + q);
    if (!rs.ok) {
      ExplainTree t;
      t.error = rs.error.empty() ? "EXPLAIN 执行失败" : rs.error;
      return t;
    }
    // 结果只有一行一列（JSON 文本）；MariaDB 可能把它按行折开，拼回去。
    std::string raw;
    for (const auto& row : rs.rows)
      for (const auto& c : row) raw += (c == "\\N" ? std::string() : c);
    return explain_tree_from_mysql_json(raw);
  }

  if (be == "postgres") {
    ResultSet rs = sess_.query("EXPLAIN (FORMAT JSON) " + q);
    if (!rs.ok) {
      ExplainTree t;
      t.error = rs.error.empty() ? "EXPLAIN 执行失败" : rs.error;
      return t;
    }
    std::string raw;
    for (const auto& row : rs.rows)
      for (const auto& c : row) raw += (c == "\\N" ? std::string() : c);
    return explain_tree_from_pg_json(raw);
  }

  if (be == "sqlite") {
    ResultSet rs = sess_.query("EXPLAIN QUERY PLAN " + q);
    if (!rs.ok) {
      ExplainTree t;
      t.error = rs.error.empty() ? "EXPLAIN QUERY PLAN 执行失败" : rs.error;
      return t;
    }
    return explain_tree_from_sqlite_rows(rs.rows);
  }

  if (be == "sqlserver") {
    // SHOWPLAN_ALL 是会话级开关，期间所有语句只编译不执行。必须保证
    // SET OFF 一定执行（失败也要关），否则这个会话后面的查询都不再真正执行。
    std::lock_guard<std::mutex> lk(sqlserver_showplan_lock());
    ResultSet on = sess_.query("SET SHOWPLAN_ALL ON");
    if (!on.ok) {
      ExplainTree t;
      t.code = "UNSUPPORTED";
      t.error = on.error.empty()
                    ? "SQL Server 不支持 SHOWPLAN_ALL（当前驱动/权限）"
                    : on.error;
      return t;
    }
    ResultSet rs = sess_.query(q);
    ResultSet off = sess_.query("SET SHOWPLAN_ALL OFF");
    (void)off;  // 关不上时只能靠连接重建；这里不额外报错。
    if (!rs.ok) {
      ExplainTree t;
      t.error = rs.error.empty() ? "SHOWPLAN_ALL 执行失败" : rs.error;
      return t;
    }
    std::vector<std::string> cols;
    for (const auto& c : rs.columns) cols.push_back(c.name);
    return explain_tree_from_sqlserver_rows(cols, rs.rows);
  }

  if (be == "oracle") {
    // Oracle 没有 EXPLAIN 的 JSON 形式，走 PLAN_TABLE：EXPLAIN PLAN 写入后
    // 按 STATEMENT_ID + 最大 PLAN_ID 读出（PLAN_ID 每次递增，同一条 SQL
    // 重复 EXPLAIN 不会被旧行干扰）。
    const std::string tag = oracle_statement_id();
    ResultSet ex = sess_.query("EXPLAIN PLAN SET STATEMENT_ID='" + tag +
                               "' FOR " + q);
    if (!ex.ok) {
      ExplainTree t;
      t.error = ex.error.empty() ? "EXPLAIN PLAN 执行失败" : ex.error;
      return t;
    }
    ResultSet rs = sess_.query(
        "SELECT ID, PARENT_ID, OPERATION, OPTIONS, OBJECT_NAME, OBJECT_TYPE, "
        "COST, CARDINALITY, ACCESS_PREDICATES, FILTER_PREDICATES "
        "FROM PLAN_TABLE WHERE STATEMENT_ID='" +
        tag + "' AND PLAN_ID=(SELECT MAX(PLAN_ID) FROM PLAN_TABLE "
              "WHERE STATEMENT_ID='" + tag + "') ORDER BY ID");
    // 清理这次写入的计划行（PLAN_TABLE 是真实表，不清理会越积越多）。
    sess_.query("DELETE FROM PLAN_TABLE WHERE STATEMENT_ID='" + tag + "'");
    if (!rs.ok) {
      ExplainTree t;
      t.error = rs.error.empty() ? "读取 PLAN_TABLE 失败" : rs.error;
      return t;
    }
    std::vector<std::string> cols;
    for (const auto& c : rs.columns) cols.push_back(c.name);
    return explain_tree_from_oracle_rows(cols, rs.rows);
  }

  ExplainTree t;
  t.code = "UNSUPPORTED";
  t.error = "该后端不支持结构化执行计划: " + be;
  return t;
}

std::string ExtrasService::oracle_statement_id() {
  // 进程唯一：以 pid 与一个递增序号拼成 <= 30 字符的标识。
  static unsigned long counter = 0;
  std::ostringstream o;
  o << "UVCAT" << static_cast<unsigned long>(::getpid()) << "_" << ++counter;
  std::string s = o.str();
  if (s.size() > 30) s = s.substr(s.size() - 30);
  return s;
}

bool ExtrasService::list_sequences(const std::string& schema,
                                   std::vector<SequenceInfo>* out,
                                   std::string* err) {
  const std::string be = sess_.backend();
  out->clear();
  if (be == "postgres") {
    std::string sql =
      "SELECT sequence_name, start_value, increment, minimum_value, maximum_value, cycle_option "
      "FROM information_schema.sequences WHERE sequence_schema = " +
      meta_.quote_literal(schema) + " ORDER BY sequence_name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      SequenceInfo s;
      s.name = cell(rs,i,0); s.start_value = cell(rs,i,1);
      s.increment = cell(rs,i,2); s.min_value = cell(rs,i,3);
      s.max_value = cell(rs,i,4); s.cycle = cell(rs,i,5);
      out->push_back(std::move(s));
    }
    return true;
  }
  if (be == "oracle") {
    std::string sql =
      "SELECT sequence_name, last_number, increment_by, min_value, max_value, cycle_flag "
      "FROM all_sequences WHERE sequence_owner = " +
      meta_.quote_literal(schema) + " ORDER BY sequence_name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      SequenceInfo s;
      s.name = cell(rs,i,0); s.start_value = cell(rs,i,1);
      s.increment = cell(rs,i,2); s.min_value = cell(rs,i,3);
      s.max_value = cell(rs,i,4); s.cycle = cell(rs,i,5);
      out->push_back(std::move(s));
    }
    return true;
  }
  // MySQL/MariaDB/SQLite/SQL Server 没有独立序列概念（MySQL 8 无 SEQUENCE）
  return true;
}

bool ExtrasService::list_privileges(const std::string& schema,
                                    std::vector<PrivilegeInfo>* out,
                                    std::string* err) {
  const std::string be = sess_.backend();
  out->clear();

  if (be == "mysql" || be == "mariadb") {
    // 从 information_schema 的 USER_PRIVILEGES / SCHEMA_PRIVILEGES 汇总
    std::string sql =
      "SELECT GRANTEE, PRIVILEGE_TYPE, '全局' AS obj, IS_GRANTABLE "
      "FROM information_schema.USER_PRIVILEGES "
      "UNION ALL "
      "SELECT GRANTEE, PRIVILEGE_TYPE, CONCAT(TABLE_SCHEMA,'.*'), IS_GRANTABLE "
      "FROM information_schema.SCHEMA_PRIVILEGES "
      "WHERE TABLE_SCHEMA = " + meta_.quote_literal(schema) +
      " ORDER BY GRANTEE, PRIVILEGE_TYPE";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      PrivilegeInfo p;
      std::string grantee = cell(rs,i,0);
      auto at = grantee.find('@');
      if (at != std::string::npos) {
        p.grantee = grantee.substr(0, at);
        std::string h = grantee.substr(at + 1);
        if (!h.empty() && h.front() == '\'' && h.back() == '\'')
          h = h.substr(1, h.size() - 2);
        p.grantee_host = h;
      } else {
        p.grantee = grantee;
      }
      p.privilege = cell(rs,i,1);
      p.object = cell(rs,i,2);
      p.grantable = cell(rs,i,3);
      out->push_back(std::move(p));
    }
    return true;
  }

  if (be == "postgres") {
    std::string sql =
      "SELECT grantee, privilege_type, table_schema || '.' || table_name, is_grantable "
      "FROM information_schema.role_table_grants "
      "WHERE table_schema = " + meta_.quote_literal(schema) +
      " ORDER BY grantee, table_name, privilege_type";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      PrivilegeInfo p;
      p.grantee = cell(rs,i,0); p.privilege = cell(rs,i,1);
      p.object = cell(rs,i,2); p.grantable = cell(rs,i,3);
      out->push_back(std::move(p));
    }
    return true;
  }

  if (be == "sqlserver") {
    std::string sql =
      "SELECT dp.name, pm.permission_name, "
      "  ISNULL(OBJECT_NAME(pm.major_id),'数据库级') AS obj, "
      "  CASE pm.state WHEN 'W' THEN 'YES' ELSE 'NO' END "
      "FROM sys.database_permissions pm "
      "JOIN sys.database_principals dp ON dp.principal_id = pm.grantee_principal_id "
      "ORDER BY dp.name, pm.permission_name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      PrivilegeInfo p;
      p.grantee = cell(rs,i,0); p.privilege = cell(rs,i,1);
      p.object = cell(rs,i,2); p.grantable = cell(rs,i,3);
      out->push_back(std::move(p));
    }
    return true;
  }

  // SQLite 无权限系统
  return true;
}

bool ExtrasService::grant(const std::string& grantee, const std::string& privileges,
                          const std::string& object, bool with_grant_option,
                          std::string* sql_out, std::string* err) {
  const std::string be = sess_.backend();
  std::string sql;

  if (be == "mysql" || be == "mariadb") {
    // object 形式：db.* 或 db.table 或 *.*
    std::string obj_sql;
    if (object == "*.*") obj_sql = "*.*";
    else {
      auto dot = object.find('.');
      if (dot == std::string::npos) obj_sql = meta_.quote_ident(object) + ".*";
      else {
        const std::string db = object.substr(0, dot);
        const std::string tbl = object.substr(dot + 1);
        obj_sql = meta_.quote_ident(db) + "." +
                  (tbl == "*" ? std::string("*") : meta_.quote_ident(tbl));
      }
    }
    // grantee 支持 user@host
    std::string who = meta_.quote_literal(grantee);
    if (grantee.find('@') == std::string::npos) {
      // 默认给 '%'
      who = meta_.quote_literal(grantee) + "@'%'";
    } else {
      auto at = grantee.find('@');
      who = meta_.quote_literal(grantee.substr(0, at)) +
            meta_.quote_literal(grantee.substr(at + 1));
    }
    sql = "GRANT " + privileges + " ON " + obj_sql + " TO " + who;
    if (with_grant_option) sql += " WITH GRANT OPTION";
  } else if (be == "postgres") {
    sql = "GRANT " + privileges + " ON " + object + " TO " +
          meta_.quote_ident(grantee);
    if (with_grant_option) sql += " WITH GRANT OPTION";
  } else if (be == "sqlserver") {
    sql = "GRANT " + privileges + " ON " + object + " TO " +
          meta_.quote_ident(grantee);
    if (with_grant_option) sql += " WITH GRANT OPTION";
  } else {
    if (err) *err = "该后端不支持 GRANT: " + be;
    return false;
  }

  if (sql_out) *sql_out = sql;
  ResultSet rs = sess_.query(sql);
  if (!rs.ok) { if (err) *err = rs.error; return false; }
  return true;
}

bool ExtrasService::revoke(const std::string& grantee, const std::string& privileges,
                           const std::string& object, std::string* sql_out,
                           std::string* err) {
  const std::string be = sess_.backend();
  std::string sql;
  if (be == "mysql" || be == "mariadb") {
    std::string who = meta_.quote_literal(grantee);
    if (grantee.find('@') == std::string::npos) {
      who = meta_.quote_literal(grantee) + "@'%'";
    } else {
      auto at = grantee.find('@');
      who = meta_.quote_literal(grantee.substr(0, at)) +
            meta_.quote_literal(grantee.substr(at + 1));
    }
    std::string obj_sql = (object == "*.*") ? "*.*" : object;
    sql = "REVOKE " + privileges + " ON " + obj_sql + " FROM " + who;
  } else if (be == "postgres" || be == "sqlserver") {
    sql = "REVOKE " + privileges + " ON " + object + " FROM " +
          meta_.quote_ident(grantee);
  } else {
    if (err) *err = "该后端不支持 REVOKE: " + be;
    return false;
  }
  if (sql_out) *sql_out = sql;
  ResultSet rs = sess_.query(sql);
  if (!rs.ok) { if (err) *err = rs.error; return false; }
  return true;
}

bool ExtrasService::list_charsets(std::vector<CharsetInfo>* out, std::string* err) {
  const std::string be = sess_.backend();
  out->clear();
  if (be == "mysql" || be == "mariadb") {
    ResultSet rs = sess_.query(
      "SELECT CHARACTER_SET_NAME, DESCRIPTION, DEFAULT_COLLATE_NAME, MAXLEN "
      "FROM information_schema.CHARACTER_SETS ORDER BY CHARACTER_SET_NAME");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      out->push_back({cell(rs,i,0), cell(rs,i,1), cell(rs,i,2), cell(rs,i,3)});
    }
    return true;
  }
  if (be == "postgres") {
    ResultSet rs = sess_.query(
      "SELECT pg_encoding_to_char(encoding) AS charset, "
      "       '' AS descr, "
      "       (SELECT collname FROM pg_collation WHERE collencoding = pg_char_to_encoding(pg_encoding_to_char(encoding)) LIMIT 1) AS coll, "
      "       '' AS maxlen "
      "FROM pg_database WHERE datname = current_database()");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      out->push_back({cell(rs,i,0), cell(rs,i,1), cell(rs,i,2), cell(rs,i,3)});
    }
    return true;
  }
  if (be == "sqlserver") {
    ResultSet rs = sess_.query(
      "SELECT name, description, '', '' FROM sys.fn_helpcollations()");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    size_t n = std::min<size_t>(rs.rows.size(), 50);
    for (size_t i = 0; i < n; ++i)
      out->push_back({cell(rs,i,0), cell(rs,i,1), "", ""});
    return true;
  }
  if (be == "sqlite") {
    out->push_back({"UTF-8", "SQLite 固定使用 UTF-8", "BINARY", "1-4"});
    return true;
  }
  return true;
}

// ---------- 用户管理 ----------

bool ExtrasService::alter_password(const std::string& user, const std::string& host,
                                   const std::string& new_password,
                                   std::string* sql_out, std::string* err) {
  const std::string be = sess_.backend();
  std::string sql;
  if (be == "mysql" || be == "mariadb") {
    const std::string who = host.empty()
        ? meta_.quote_literal(user) + "@'%'"
        : meta_.quote_literal(user) + "@" + meta_.quote_literal(host);
    sql = "ALTER USER " + who + " IDENTIFIED BY " + meta_.quote_literal(new_password);
  } else if (be == "postgres") {
    sql = "ALTER ROLE " + meta_.quote_ident(user) + " WITH PASSWORD " +
          meta_.quote_literal(new_password);
  } else if (be == "sqlserver") {
    sql = "ALTER LOGIN " + meta_.quote_ident(user) + " WITH PASSWORD = " +
          meta_.quote_literal(new_password);
  } else if (be == "oracle") {
    // Oracle 口令必须是双引号标识符形式（IDENTIFIED BY "..."），单引号会报 ORA-00988
    sql = "ALTER USER " + meta_.quote_ident(user) + " IDENTIFIED BY " +
          meta_.quote_ident(new_password);
  } else {
    if (err) *err = "该后端不支持改密码: " + be;
    return false;
  }
  if (sql_out) *sql_out = sql;
  ResultSet rs = sess_.query(sql);
  if (!rs.ok) { if (err) *err = rs.error; return false; }
  return true;
}

bool ExtrasService::alter_user(const std::string& user, const std::string& host,
                               const std::string& attributes,
                               std::string* sql_out, std::string* err) {
  const std::string be = sess_.backend();
  if (attributes.empty()) { if (err) *err = "attributes 不能为空"; return false; }
  std::string sql;
  if (be == "mysql" || be == "mariadb") {
    const std::string who = host.empty()
        ? meta_.quote_literal(user) + "@'%'"
        : meta_.quote_literal(user) + "@" + meta_.quote_literal(host);
    sql = "ALTER USER " + who + " " + attributes;
  } else if (be == "postgres") {
    sql = "ALTER ROLE " + meta_.quote_ident(user) + " " + attributes;
  } else if (be == "sqlserver") {
    sql = "ALTER LOGIN " + meta_.quote_ident(user) + " " + attributes;
  } else if (be == "oracle") {
    sql = "ALTER USER " + meta_.quote_ident(user) + " " + attributes;
  } else {
    if (err) *err = "该后端不支持修改用户: " + be;
    return false;
  }
  if (sql_out) *sql_out = sql;
  ResultSet rs = sess_.query(sql);
  if (!rs.ok) { if (err) *err = rs.error; return false; }
  return true;
}

bool ExtrasService::drop_user(const std::string& user, const std::string& host,
                              std::string* sql_out, std::string* err) {
  const std::string be = sess_.backend();
  std::string sql;
  if (be == "mysql" || be == "mariadb") {
    const std::string who = host.empty()
        ? meta_.quote_literal(user) + "@'%'"
        : meta_.quote_literal(user) + "@" + meta_.quote_literal(host);
    sql = "DROP USER " + who;
  } else if (be == "postgres") {
    sql = "DROP ROLE " + meta_.quote_ident(user);
  } else if (be == "sqlserver") {
    sql = "DROP LOGIN " + meta_.quote_ident(user);
  } else if (be == "oracle") {
    sql = "DROP USER " + meta_.quote_ident(user) + " CASCADE";
  } else {
    if (err) *err = "该后端不支持删除用户: " + be;
    return false;
  }
  if (sql_out) *sql_out = sql;
  ResultSet rs = sess_.query(sql);
  if (!rs.ok) { if (err) *err = rs.error; return false; }
  return true;
}

bool ExtrasService::list_user_details(std::vector<UserDetail>* out, std::string* err) {
  const std::string be = sess_.backend();
  out->clear();
  if (be == "mysql" || be == "mariadb") {
    ResultSet rs = sess_.query(
      "SELECT User, Host, IFNULL(plugin,''), IFNULL(account_locked,'N') "
      "FROM mysql.user ORDER BY User, Host");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserDetail d;
      d.name = cell(rs,i,0); d.host = cell(rs,i,1);
      d.attributes = "plugin=" + cell(rs,i,2) +
                     (cell(rs,i,3)=="Y" ? " LOCKED" : "");
      out->push_back(std::move(d));
    }
    return true;
  }
  if (be == "postgres") {
    ResultSet rs = sess_.query(
      "SELECT rolname, "
      "  CASE WHEN rolsuper THEN 'SUPERUSER ' ELSE '' END || "
      "  CASE WHEN rolcreatedb THEN 'CREATEDB ' ELSE '' END || "
      "  CASE WHEN rolcreaterole THEN 'CREATEROLE ' ELSE '' END || "
      "  CASE WHEN rolcanlogin THEN 'LOGIN' ELSE 'NOLOGIN' END, "
      "  '' "
      "FROM pg_roles WHERE rolname NOT LIKE 'pg\\_%' ORDER BY rolname");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserDetail d;
      d.name = cell(rs,i,0); d.attributes = cell(rs,i,1);
      out->push_back(std::move(d));
    }
    return true;
  }
  if (be == "sqlserver") {
    ResultSet rs = sess_.query(
      "SELECT name, "
      "  CASE WHEN is_disabled=1 THEN 'DISABLED ' ELSE '' END + "
      "  type_desc, create_date "
      "FROM sys.server_principals WHERE type IN ('S','U','G') "
      "AND name NOT LIKE '##%' ORDER BY name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserDetail d;
      d.name = cell(rs,i,0); d.attributes = cell(rs,i,1);
      d.created = cell(rs,i,2);
      out->push_back(std::move(d));
    }
    return true;
  }
  if (be == "oracle") {
    // DBA_USERS 含 account_status/created（需要 DBA 权限）；普通账号降级到 ALL_USERS。
    ResultSet rs = sess_.query(
      "SELECT username, account_status, "
      "  TO_CHAR(created, 'YYYY-MM-DD HH24:MI:SS') "
      "FROM dba_users ORDER BY username");
    if (!rs.ok) {
      rs = sess_.query("SELECT username, '', '' FROM all_users ORDER BY username");
    }
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserDetail d;
      d.name = cell(rs,i,0); d.attributes = cell(rs,i,1);
      d.created = cell(rs,i,2);
      out->push_back(std::move(d));
    }
    return true;
  }
  return true;
}

bool ExtrasService::list_server_privileges(std::vector<PrivilegeInfo>* out,
                                           std::string* err) {
  const std::string be = sess_.backend();
  out->clear();
  if (be == "mysql" || be == "mariadb") {
    ResultSet rs = sess_.query(
      "SELECT GRANTEE, PRIVILEGE_TYPE, '*.*' AS obj, IS_GRANTABLE "
      "FROM information_schema.USER_PRIVILEGES ORDER BY GRANTEE, PRIVILEGE_TYPE");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      PrivilegeInfo p;
      std::string g = cell(rs,i,0);
      auto at = g.find('@');
      if (at != std::string::npos) {
        p.grantee = g.substr(0, at);
        std::string h = g.substr(at + 1);
        if (!h.empty() && h.front() == '\'' && h.back() == '\'')
          h = h.substr(1, h.size() - 2);
        p.grantee_host = h;
      } else p.grantee = g;
      p.privilege = cell(rs,i,1);
      p.object = cell(rs,i,2);
      p.grantable = cell(rs,i,3);
      out->push_back(std::move(p));
    }
    return true;
  }
  if (be == "postgres") {
    ResultSet rs = sess_.query(
      "SELECT rolname, "
      "  CASE WHEN rolsuper THEN 'SUPERUSER' "
      "       WHEN rolcreatedb THEN 'CREATEDB' "
      "       WHEN rolcreaterole THEN 'CREATEROLE' ELSE 'LOGIN' END, "
      "  '*.*', '' "
      "FROM pg_roles WHERE rolname NOT LIKE 'pg\\_%' ORDER BY rolname");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      PrivilegeInfo p;
      p.grantee = cell(rs,i,0); p.privilege = cell(rs,i,1);
      p.object = cell(rs,i,2); p.grantable = cell(rs,i,3);
      out->push_back(std::move(p));
    }
    return true;
  }
  if (be == "sqlserver") {
    ResultSet rs = sess_.query(
      "SELECT pr.name, sp.permission_name, '*.*', "
      "  CASE sp.state WHEN 'W' THEN 'YES' ELSE 'NO' END "
      "FROM sys.server_permissions sp "
      "JOIN sys.server_principals pr ON pr.principal_id = sp.grantee_principal_id "
      "ORDER BY pr.name, sp.permission_name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      PrivilegeInfo p;
      p.grantee = cell(rs,i,0); p.privilege = cell(rs,i,1);
      p.object = cell(rs,i,2); p.grantable = cell(rs,i,3);
      out->push_back(std::move(p));
    }
    return true;
  }
  return true;
}

}  // namespace uvcat
