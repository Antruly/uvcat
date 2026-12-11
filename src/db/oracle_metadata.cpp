/**
 * Oracle 元数据（ALL_* / USER_* 数据字典视图）。
 *
 * Oracle 的「schema」就是用户（owner）。所以 list_schemas 返回所有可见
 * owner，表/列等按 owner = schema 过滤。
 */
#include "uvcat/db/metadata.h"
#include <sstream>

namespace uvcat {
namespace {

std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}
uint64_t u64(const ResultSet& rs, size_t r, size_t c) {
  try { return std::stoull(cell(rs,r,c)); } catch (...) { return 0; }
}
uint32_t u32(const ResultSet& rs, size_t r, size_t c) {
  try { return (uint32_t)std::stoul(cell(rs,r,c)); } catch (...) { return 0; }
}

class OracleMetadata final : public MetadataProvider {
 public:
  explicit OracleMetadata(DbSession& s) : sess_(s) {}

  std::string placeholder(size_t n) override { return ":" + std::to_string(n); }

  std::string quote_ident(const std::string& id) override {
    // Oracle 未加引号的标识符自动转大写；这里按原样加双引号
    std::string o = "\"";
    for (char c : id) { if (c == '"') o += "\"\""; o.push_back(c); }
    return o + "\"";
  }
  std::string quote_literal(const std::string& v) override {
    std::string o = "'";
    for (char c : v) { if (c == '\'') o += "''"; o.push_back(c); }
    return o + "'";
  }

  // Oracle 的 schema = 用户
  bool list_schemas(std::vector<SchemaInfo>* out, std::string* err) override {
    ResultSet rs = sess_.query(
      "SELECT username FROM all_users "
      "WHERE oracle_maintained = 'N' ORDER BY username");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i)
      out->push_back({cell(rs,i,0), "", ""});
    return true;
  }

  bool list_tables(const std::string& schema,
                   std::vector<TableInfo>* out, std::string* err) override {
    // all_tables 没有 table_type 列（那是 all_objects 的列）；这里把表统一报成
    // BASE TABLE，视图由下面的 UNION ALL 单独取。
    std::string sql =
      "SELECT t.table_name, 'BASE TABLE', "
      "  '', '', NVL(t.num_rows, 0), NVL(t.blocks, 0) * 8192, 0, "
      "  NVL(c.comments, '') "
      "FROM all_tables t "
      "LEFT JOIN all_tab_comments c "
      "  ON c.owner = t.owner AND c.table_name = t.table_name "
      "WHERE t.owner = " + quote_literal(schema) +
      " AND t.table_name NOT LIKE 'BIN$%' "       // 排除回收站
      "UNION ALL "
      "SELECT v.view_name, 'VIEW', '', '', 0, 0, 0, NVL(c.comments,'') "
      "FROM all_views v "
      "LEFT JOIN all_tab_comments c "
      "  ON c.owner = v.owner AND c.table_name = v.view_name "
      "WHERE v.owner = " + quote_literal(schema) +
      " ORDER BY 1";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      TableInfo t;
      t.name = cell(rs,i,0); t.type = cell(rs,i,1);
      t.rows_estimate = u64(rs,i,4); t.data_length = u64(rs,i,5);
      t.comment = cell(rs,i,7);
      out->push_back(std::move(t));
    }
    return true;
  }

  bool list_columns(const std::string& schema, const std::string& table,
                    std::vector<ColumnInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT c.column_name, c.data_type, c.data_type, c.nullable, "
      "  '', NVL(c.data_default,''), '', NVL(cc.comments,''), c.column_id "
      "FROM all_tab_columns c "
      "LEFT JOIN all_col_comments cc "
      "  ON cc.owner = c.owner AND cc.table_name = c.table_name "
      " AND cc.column_name = c.column_name "
      "WHERE c.owner = " + quote_literal(schema) +
      " AND c.table_name = " + quote_literal(table) +
      " ORDER BY c.column_id";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    // 主键列
    std::vector<std::string> pk;
    {
      ResultSet pr = sess_.query(
        "SELECT cc.column_name FROM all_constraints c "
        "JOIN all_cons_columns cc "
        "  ON cc.owner = c.owner AND cc.constraint_name = c.constraint_name "
        "WHERE c.owner = " + quote_literal(schema) +
        " AND c.table_name = " + quote_literal(table) +
        " AND c.constraint_type = 'P' ORDER BY cc.position");
      if (pr.ok) for (size_t i = 0; i < pr.rows.size(); ++i) pk.push_back(cell(pr,i,0));
    }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ColumnInfo c;
      c.name = cell(rs,i,0); c.data_type = cell(rs,i,1);
      c.column_type = cell(rs,i,2);
      c.is_nullable = cell(rs,i,3); c.column_default = cell(rs,i,5);
      c.comment = cell(rs,i,7); c.ordinal = u32(rs,i,8);
      for (const auto& k : pk) if (k == c.name) { c.column_key = "PRI"; break; }
      out->push_back(std::move(c));
    }
    return true;
  }

  bool list_indexes(const std::string& schema, const std::string& table,
                    std::vector<IndexInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT i.index_name, i.uniqueness, ic.column_name, ic.column_position, "
      "  NVL(i.index_type,'') "
      "FROM all_indexes i "
      "JOIN all_ind_columns ic "
      "  ON ic.index_owner = i.owner AND ic.index_name = i.index_name "
      "WHERE i.table_owner = " + quote_literal(schema) +
      " AND i.table_name = " + quote_literal(table) +
      " ORDER BY i.index_name, ic.column_position";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      IndexInfo x;
      x.name = cell(rs,i,0);
      x.unique = (cell(rs,i,1) == "UNIQUE");
      x.column = cell(rs,i,2); x.seq = u32(rs,i,3);
      x.index_type = cell(rs,i,4);
      out->push_back(std::move(x));
    }
    return true;
  }

  bool list_foreign_keys(const std::string& schema, const std::string& table,
                         std::vector<ForeignKeyInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT c.constraint_name, cc.column_name, r.owner, "
      "  r.table_name, rc.column_name, c.delete_rule, c.delete_rule "
      "FROM all_constraints c "
      "JOIN all_cons_columns cc "
      "  ON cc.owner = c.owner AND cc.constraint_name = c.constraint_name "
      "JOIN all_constraints r "
      "  ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name "
      "JOIN all_cons_columns rc "
      "  ON rc.owner = r.owner AND rc.constraint_name = r.constraint_name "
      " AND rc.position = cc.position "
      "WHERE c.owner = " + quote_literal(schema) +
      " AND c.table_name = " + quote_literal(table) +
      " AND c.constraint_type = 'R' ORDER BY c.constraint_name, cc.position";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ForeignKeyInfo f;
      f.name = cell(rs,i,0); f.column = cell(rs,i,1);
      f.ref_schema = cell(rs,i,2); f.ref_table = cell(rs,i,3);
      f.ref_column = cell(rs,i,4); f.on_delete = cell(rs,i,5);
      out->push_back(std::move(f));
    }
    return true;
  }

  bool list_triggers(const std::string& schema,
                     std::vector<TriggerInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT trigger_name, triggering_event, table_name, "
      "  NVL(triggering_event,''), '' "
      "FROM all_triggers WHERE owner = " + quote_literal(schema) +
      " ORDER BY trigger_name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i)
      out->push_back({cell(rs,i,0), cell(rs,i,1), cell(rs,i,2),
                      cell(rs,i,3), cell(rs,i,4)});
    return true;
  }

  bool list_views(const std::string& schema,
                  std::vector<ViewInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT view_name, '', 'SELECT ' FROM all_views WHERE owner = " +
      quote_literal(schema) + " ORDER BY view_name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i)
      out->push_back({cell(rs,i,0), cell(rs,i,1), cell(rs,i,2)});
    return true;
  }

  bool list_routines(const std::string& schema,
                     std::vector<RoutineInfo>* out, std::string* err) override {
    ResultSet rs = sess_.query(
      "SELECT object_name, object_type FROM all_objects "
      "WHERE owner = " + quote_literal(schema) +
      " AND object_type IN ('PROCEDURE','FUNCTION','PACKAGE') "
      "ORDER BY object_name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RoutineInfo r;
      r.name = cell(rs,i,0); r.type = cell(rs,i,1);
      out->push_back(std::move(r));
    }
    return true;
  }

  bool list_users(std::vector<UserInfo>* out, std::string* err) override {
    ResultSet rs = sess_.query(
      "SELECT username, '', '', "
      "  CASE WHEN account_status LIKE 'OPEN%' THEN 'OPEN' ELSE account_status END "
      "FROM all_users ORDER BY username");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserInfo u;
      u.name = cell(rs,i,0); u.privileges = cell(rs,i,3);
      out->push_back(std::move(u));
    }
    return true;
  }

  bool show_create_table(const std::string& schema, const std::string& table,
                         std::string* ddl, std::string* err) override {
    // Oracle 没有 SHOW CREATE TABLE；用 DBMS_METADATA.GET_DDL
    std::string sql =
      "SELECT DBMS_METADATA.GET_DDL('TABLE', " + quote_literal(table) +
      ", " + quote_literal(schema) + ") FROM dual";
    ResultSet rs = sess_.query(sql);
    if (rs.ok && !rs.rows.empty() && !cell(rs,0,0).empty()) {
      *ddl = cell(rs,0,0);
      return true;
    }
    // 视图
    ResultSet rv = sess_.query(
      "SELECT DBMS_METADATA.GET_DDL('VIEW', " + quote_literal(table) +
      ", " + quote_literal(schema) + ") FROM dual");
    if (rv.ok && !rv.rows.empty() && !cell(rv,0,0).empty()) {
      *ddl = cell(rv,0,0);
      return true;
    }
    if (err) *err = "DBMS_METADATA.GET_DDL 失败（可能权限不足）: " +
                    (rs.ok ? rv.error : rs.error);
    return false;
  }

 private:
  DbSession& sess_;
};

}  // namespace

std::unique_ptr<MetadataProvider> make_oracle_metadata_provider(DbSession& s) {
  return std::make_unique<OracleMetadata>(s);
}

}  // namespace uvcat
