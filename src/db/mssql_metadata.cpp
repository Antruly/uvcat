/**
 * SQL Server 元数据（INFORMATION_SCHEMA + sys 目录视图）。
 */
#include "uvcat/db/metadata.h"
#include "uvcat/compat.h"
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

class MssqlMetadata final : public MetadataProvider {
 public:
  explicit MssqlMetadata(DbSession& s) : sess_(s) {}

  std::string placeholder(size_t) override { return "?"; }
  std::string quote_ident(const std::string& id) override {
    std::string o = "[";
    for (char c : id) { if (c == ']') o += "]]"; o.push_back(c); }
    return o + "]";
  }
  std::string quote_literal(const std::string& v) override {
    std::string o = "N'";
    for (char c : v) { if (c == '\'') o += "''"; o.push_back(c); }
    return o + "'";
  }

  void set_database(const std::string& db) override { db_ = db; }
  std::string database() const override { return db_; }
  std::string catalog_prefix() override {
    return db_.empty() ? std::string() : quote_ident(db_) + ".";
  }
  std::string table_ref(const std::string& schema, const std::string& table) override {
    const std::string sch = schema.empty() ? std::string("dbo") : schema;
    if (db_.empty()) return quote_ident(sch) + "." + quote_ident(table);
    return quote_ident(db_) + "." + quote_ident(sch) + "." + quote_ident(table);
  }

  /// SQL Server 的数据库在服务器级（sys.databases），schema 是库内命名空间。
  bool list_databases(std::vector<DatabaseInfo>* out, std::string* err) override {
    ResultSet rs = sess_.query(
      "SELECT name, CASE WHEN name IN (N'master',N'model',N'msdb',N'tempdb') THEN 1 ELSE 0 END, "
      "state_desc FROM sys.databases "
      "ORDER BY CASE WHEN name IN (N'master',N'model',N'msdb',N'tempdb') THEN 0 ELSE 1 END, name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      DatabaseInfo d;
      d.name = cell(rs, i, 0);
      d.is_system = (cell(rs, i, 1) == "1");
      d.state = cell(rs, i, 2);
      out->push_back(std::move(d));
    }
    return true;
  }

  bool list_schemas(std::vector<SchemaInfo>* out, std::string* err) override {
    const std::string b = catalog_prefix();
    ResultSet rs = sess_.query(
      "SELECT s.name FROM " + b + "sys.schemas s "
      "LEFT JOIN " + b + "sys.database_principals p ON p.principal_id = s.principal_id "
      "WHERE s.name NOT IN (N'sys',N'INFORMATION_SCHEMA',N'guest') "
      "  AND (p.type IS NULL OR p.type <> 'R') ORDER BY s.name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i)
      out->push_back({cell(rs,i,0), "", ""});
    return true;
  }

  bool list_tables(const std::string& schema,
                   std::vector<TableInfo>* out, std::string* err) override {
    const std::string b = catalog_prefix();
    std::string sql =
      "SELECT t.TABLE_SCHEMA, t.TABLE_NAME, t.TABLE_TYPE, '', '', "
      "  (SELECT SUM(p.rows) FROM " + b + "sys.partitions p "
      "   JOIN " + b + "sys.objects o2 ON o2.object_id=p.object_id "
      "   JOIN " + b + "sys.schemas s2 ON s2.schema_id=o2.schema_id "
      "   WHERE s2.name=t.TABLE_SCHEMA AND o2.name=t.TABLE_NAME "
      "     AND p.index_id IN (0,1)), 0, 0, '', "
      "  ISNULL((SELECT CAST(ep.value AS NVARCHAR(4000)) FROM " + b + "sys.extended_properties ep "
      "    WHERE ep.class=1 AND ep.minor_id=0 AND ep.name='MS_Description' "
      "      AND ep.major_id=OBJECT_ID(QUOTENAME(t.TABLE_SCHEMA)+'.'+QUOTENAME(t.TABLE_NAME))),'') "
      "FROM " + b + "INFORMATION_SCHEMA.TABLES t ";
    if (!schema.empty()) sql += "WHERE t.TABLE_SCHEMA = " + quote_literal(schema) + " ";
    sql += "ORDER BY t.TABLE_SCHEMA, t.TABLE_NAME";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      TableInfo t;
      t.schema = cell(rs,i,0);
      t.name = cell(rs,i,1);
      const std::string ty = cell(rs,i,2);
      t.type = (ty == "VIEW") ? "VIEW" : "BASE TABLE";
      t.rows_estimate = u64(rs,i,5);
      t.comment = cell(rs,i,9);
      out->push_back(std::move(t));
    }
    return true;
  }

  bool list_columns(const std::string& schema, const std::string& table,
                    std::vector<ColumnInfo>* out, std::string* err) override {
    const std::string b = catalog_prefix();
    std::string sql =
      "SELECT c.COLUMN_NAME, c.DATA_TYPE, "
      "  c.DATA_TYPE + CASE "
      "    WHEN c.CHARACTER_MAXIMUM_LENGTH IS NOT NULL THEN "
      "      '(' + CASE WHEN c.CHARACTER_MAXIMUM_LENGTH = -1 THEN 'MAX' "
      "                  ELSE CAST(c.CHARACTER_MAXIMUM_LENGTH AS VARCHAR(10)) END + ')' "
      "    WHEN c.NUMERIC_PRECISION IS NOT NULL AND c.DATA_TYPE IN ('decimal','numeric') THEN "
      "      '(' + CAST(c.NUMERIC_PRECISION AS VARCHAR(10)) + ',' + "
      "       CAST(c.NUMERIC_SCALE AS VARCHAR(10)) + ')' "
      "    ELSE '' END, "
      "  c.IS_NULLABLE, "
      "  CASE WHEN EXISTS (SELECT 1 FROM " + b + "INFORMATION_SCHEMA.TABLE_CONSTRAINTS tc "
      "        JOIN " + b + "INFORMATION_SCHEMA.KEY_COLUMN_USAGE k ON "
      "          k.CONSTRAINT_NAME=tc.CONSTRAINT_NAME AND k.CONSTRAINT_SCHEMA=tc.CONSTRAINT_SCHEMA "
      "          AND k.TABLE_SCHEMA=c.TABLE_SCHEMA AND k.TABLE_NAME=c.TABLE_NAME "
      "          AND k.COLUMN_NAME=c.COLUMN_NAME "
      "        WHERE tc.CONSTRAINT_TYPE='PRIMARY KEY' AND tc.TABLE_SCHEMA=c.TABLE_SCHEMA "
      "          AND tc.TABLE_NAME=c.TABLE_NAME) THEN 'PRI' "
      "       WHEN EXISTS (SELECT 1 FROM " + b + "INFORMATION_SCHEMA.TABLE_CONSTRAINTS tc "
      "        JOIN " + b + "INFORMATION_SCHEMA.KEY_COLUMN_USAGE k ON "
      "          k.CONSTRAINT_NAME=tc.CONSTRAINT_NAME AND k.CONSTRAINT_SCHEMA=tc.CONSTRAINT_SCHEMA "
      "          AND k.TABLE_SCHEMA=c.TABLE_SCHEMA AND k.TABLE_NAME=c.TABLE_NAME "
      "          AND k.COLUMN_NAME=c.COLUMN_NAME "
      "        WHERE tc.CONSTRAINT_TYPE='UNIQUE' AND tc.TABLE_SCHEMA=c.TABLE_SCHEMA "
      "          AND tc.TABLE_NAME=c.TABLE_NAME) THEN 'UNI' ELSE '' END, "
      "  ISNULL(CAST(c.COLUMN_DEFAULT AS NVARCHAR(4000)),''), '', "
      "  ISNULL((SELECT CAST(ep.value AS NVARCHAR(4000)) FROM " + b + "sys.extended_properties ep "
      "    WHERE ep.class=1 AND ep.name='MS_Description' AND ep.major_id=OBJECT_ID(QUOTENAME(c.TABLE_SCHEMA)+'.'+QUOTENAME(c.TABLE_NAME)) "
      "      AND ep.minor_id=COLUMNPROPERTY(OBJECT_ID(QUOTENAME(c.TABLE_SCHEMA)+'.'+QUOTENAME(c.TABLE_NAME)), c.COLUMN_NAME, 'ColumnId')),''), "
      "  c.ORDINAL_POSITION "
      "FROM " + b + "INFORMATION_SCHEMA.COLUMNS c "
      "WHERE c.TABLE_SCHEMA = " + quote_literal(schema) +
      " AND c.TABLE_NAME = " + quote_literal(table) +
      " ORDER BY c.ORDINAL_POSITION";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ColumnInfo c;
      c.name = cell(rs,i,0); c.data_type = cell(rs,i,1);
      c.column_type = cell(rs,i,2); c.is_nullable = cell(rs,i,3);
      c.column_key = cell(rs,i,4); c.column_default = cell(rs,i,5);
      c.comment = cell(rs,i,7);
      c.ordinal = u32(rs,i,8);
      out->push_back(std::move(c));
    }
    return true;
  }

  bool list_indexes(const std::string& schema, const std::string& table,
                    std::vector<IndexInfo>* out, std::string* err) override {
    const std::string b = catalog_prefix();
    std::string sql =
      "SELECT i.name, i.is_unique, c.name, ic.key_ordinal, i.type_desc "
      "FROM " + b + "sys.indexes i "
      "JOIN " + b + "sys.index_columns ic ON ic.object_id=i.object_id AND ic.index_id=i.index_id "
      "JOIN " + b + "sys.columns c ON c.object_id=ic.object_id AND c.column_id=ic.column_id "
      "JOIN " + b + "sys.objects o ON o.object_id=i.object_id "
      "JOIN " + b + "sys.schemas s ON s.schema_id=o.schema_id "
      "WHERE s.name = " + quote_literal(schema) +
      " AND o.name = " + quote_literal(table) +
      " AND ic.is_included_column = 0 "
      "ORDER BY i.name, ic.key_ordinal";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      IndexInfo x;
      x.name = cell(rs,i,0);
      const std::string u = cell(rs,i,1);
      x.unique = (u == "1" || u == "true");
      x.column = cell(rs,i,2);
      x.seq = u32(rs,i,3);
      x.index_type = cell(rs,i,4);
      out->push_back(std::move(x));
    }
    return true;
  }

  bool list_foreign_keys(const std::string& schema, const std::string& table,
                         std::vector<ForeignKeyInfo>* out, std::string* err) override {
    const std::string b = catalog_prefix();
    std::string sql =
      "SELECT fk.name, pc.name, rs.name, rt.name, rc.name, "
      "  fk.update_referential_action_desc, fk.delete_referential_action_desc "
      "FROM " + b + "sys.foreign_keys fk "
      "JOIN " + b + "sys.foreign_key_columns fkc ON fkc.constraint_object_id=fk.object_id "
      "JOIN " + b + "sys.tables pt ON pt.object_id=fk.parent_object_id "
      "JOIN " + b + "sys.schemas ps ON ps.schema_id=pt.schema_id "
      "JOIN " + b + "sys.columns pc ON pc.object_id=fkc.parent_object_id AND pc.column_id=fkc.parent_column_id "
      "JOIN " + b + "sys.tables rt ON rt.object_id=fk.referenced_object_id "
      "JOIN " + b + "sys.schemas rs ON rs.schema_id=rt.schema_id "
      "JOIN " + b + "sys.columns rc ON rc.object_id=fkc.referenced_object_id AND rc.column_id=fkc.referenced_column_id "
      "WHERE ps.name = " + quote_literal(schema) +
      " AND pt.name = " + quote_literal(table) +
      " ORDER BY fk.name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ForeignKeyInfo f;
      f.name = cell(rs,i,0); f.column = cell(rs,i,1);
      f.ref_schema = cell(rs,i,2); f.ref_table = cell(rs,i,3);
      f.ref_column = cell(rs,i,4);
      f.on_update = cell(rs,i,5); f.on_delete = cell(rs,i,6);
      out->push_back(std::move(f));
    }
    return true;
  }

  bool list_views(const std::string& schema,
                  std::vector<ViewInfo>* out, std::string* err) override {
    const std::string b = catalog_prefix();
    std::string sql =
      "SELECT v.TABLE_SCHEMA, v.TABLE_NAME, '', ISNULL(v.VIEW_DEFINITION,''), "
      "  ISNULL((SELECT CAST(ep.value AS NVARCHAR(4000)) FROM " + b + "sys.extended_properties ep "
      "    WHERE ep.class=1 AND ep.minor_id=0 AND ep.name='MS_Description' "
      "      AND ep.major_id=OBJECT_ID(QUOTENAME(v.TABLE_SCHEMA)+'.'+QUOTENAME(v.TABLE_NAME))),'') "
      "FROM " + b + "INFORMATION_SCHEMA.VIEWS v ";
    if (!schema.empty()) sql += "WHERE v.TABLE_SCHEMA = " + quote_literal(schema) + " ";
    sql += "ORDER BY v.TABLE_SCHEMA, v.TABLE_NAME";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ViewInfo v;
      v.schema = cell(rs,i,0);
      v.name = cell(rs,i,1);
      v.is_updatable = cell(rs,i,2);
      v.definition = cell(rs,i,3);
      v.comment = cell(rs,i,4);
      out->push_back(std::move(v));
    }
    return true;
  }

  bool list_routines(const std::string& schema,
                     std::vector<RoutineInfo>* out, std::string* err) override {
    const std::string b = catalog_prefix();
    std::string sql =
      "SELECT o.name, CASE WHEN o.type = 'P' THEN 'PROCEDURE' ELSE 'FUNCTION' END, "
      "  ISNULL(m.definition, N''), s.name, "
      "  ISNULL((SELECT CAST(ep.value AS NVARCHAR(4000)) FROM " + b + "sys.extended_properties ep "
      "    WHERE ep.class=1 AND ep.minor_id=0 AND ep.name='MS_Description' AND ep.major_id=o.object_id), N'') "
      "FROM " + b + "sys.objects o "
      "JOIN " + b + "sys.schemas s ON s.schema_id = o.schema_id "
      "LEFT JOIN " + b + "sys.sql_modules m ON m.object_id = o.object_id "
      "WHERE o.type IN ('P','PC','FN','IF','TF','FS','FT') AND o.is_ms_shipped = 0";
    if (!schema.empty()) sql += " AND s.name = " + quote_literal(schema);
    sql += " ORDER BY s.name, o.name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RoutineInfo r;
      r.name = cell(rs,i,0);
      r.type = cell(rs,i,1);
      r.ddl = cell(rs,i,2);
      r.schema = cell(rs,i,3);
      r.comment = cell(rs,i,4);
      out->push_back(std::move(r));
    }
    return true;
  }

  /// 外键关系图：基表 + 真实行数 + `sys.foreign_keys` 的边。
  ///
  /// 只收 `sys.tables`（视图 / 外部表不参与）；复合外键按 `constraint_column_id`
  /// 逐列展开。只连同 schema 内的两端。
  bool relations(const std::string& schema, RelationGraph* out,
                 std::string* err) override {
    out->schema = schema;
    out->nodes.clear();
    out->edges.clear();
    const std::string b = catalog_prefix();

    std::string sql =
      "SELECT t.name FROM " + b + "sys.tables t "
      "JOIN " + b + "sys.schemas s ON s.schema_id = t.schema_id "
      "WHERE s.name = " + quote_literal(schema) + " ORDER BY t.name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }

    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RelationNode n;
      n.table = cell(rs,i,0);

      ResultSet cols = sess_.query(
        "SELECT c.name FROM " + b + "sys.columns c "
        "JOIN " + b + "sys.tables t ON t.object_id = c.object_id "
        "JOIN " + b + "sys.schemas s ON s.schema_id = t.schema_id "
        "WHERE s.name = " + quote_literal(schema) +
        " AND t.name = " + quote_literal(n.table) +
        " ORDER BY c.column_id");
      if (!cols.ok) { if (err) *err = cols.error; return false; }
      for (size_t k = 0; k < cols.rows.size(); ++k)
        n.columns.push_back(cell(cols,k,0));

      ResultSet cnt = sess_.query(
        "SELECT COUNT(*) FROM " + table_ref(schema, n.table));
      if (!cnt.ok) { if (err) *err = cnt.error; return false; }
      n.rows = u64(cnt, 0, 0);

      out->nodes.push_back(std::move(n));
    }

    sql =
      "SELECT pt.name, rt.name, fk.name, pc.name, rc.name, "
      "  fk.update_referential_action_desc, fk.delete_referential_action_desc "
      "FROM " + b + "sys.foreign_keys fk "
      "JOIN " + b + "sys.foreign_key_columns fkc "
      "  ON fkc.constraint_object_id = fk.object_id "
      "JOIN " + b + "sys.tables pt ON pt.object_id = fk.parent_object_id "
      "JOIN " + b + "sys.schemas ps ON ps.schema_id = pt.schema_id "
      "JOIN " + b + "sys.tables rt ON rt.object_id = fk.referenced_object_id "
      "JOIN " + b + "sys.schemas rs ON rs.schema_id = rt.schema_id "
      "JOIN " + b + "sys.columns pc ON pc.object_id = fkc.parent_object_id "
      "  AND pc.column_id = fkc.parent_column_id "
      "JOIN " + b + "sys.columns rc ON rc.object_id = fkc.referenced_object_id "
      "  AND rc.column_id = fkc.referenced_column_id "
      "WHERE ps.name = " + quote_literal(schema) +
      " AND rs.name = " + quote_literal(schema) +
      " ORDER BY pt.name, fk.name, fkc.constraint_column_id";
    ResultSet fks = sess_.query(sql);
    if (!fks.ok) { if (err) *err = fks.error; return false; }
    auto normalize = [](std::string s) {
      for (char& c : s) if (c == '_') c = ' ';
      return s;
    };
    for (size_t i = 0; i < fks.rows.size(); ++i) {
      RelationEdge e;
      e.from = cell(fks,i,0);
      e.to = cell(fks,i,1);
      e.name = cell(fks,i,2);
      e.column = cell(fks,i,3);
      e.ref_column = cell(fks,i,4);
      e.on_update = normalize(cell(fks,i,5));
      e.on_delete = normalize(cell(fks,i,6));
      out->edges.push_back(std::move(e));
    }
    return true;
  }

  bool list_triggers(const std::string& schema,
                     std::vector<TriggerInfo>* out, std::string* err) override {
    const std::string b = catalog_prefix();
    std::string sql =
      "SELECT tr.name, "
      "  CASE WHEN OBJECTPROPERTY(tr.object_id,'ExecIsInsertTrigger')=1 THEN 'INSERT' "
      "       WHEN OBJECTPROPERTY(tr.object_id,'ExecIsDeleteTrigger')=1 THEN 'DELETE' "
      "       WHEN OBJECTPROPERTY(tr.object_id,'ExecIsUpdateTrigger')=1 THEN 'UPDATE' "
      "       ELSE '' END, "
      "  o.name, "
      "  CASE WHEN OBJECTPROPERTY(tr.object_id,'ExecIsAfterTrigger')=1 THEN 'AFTER' "
      "       ELSE 'INSTEAD OF' END, "
      "  ISNULL(OBJECT_DEFINITION(tr.object_id),''), s.name, "
      "  ISNULL((SELECT CAST(ep.value AS NVARCHAR(4000)) FROM " + b + "sys.extended_properties ep "
      "    WHERE ep.class=1 AND ep.minor_id=0 AND ep.name='MS_Description' AND ep.major_id=tr.object_id),'') "
      "FROM " + b + "sys.triggers tr "
      "JOIN " + b + "sys.objects o ON o.object_id=tr.parent_id "
      "JOIN " + b + "sys.schemas s ON s.schema_id=o.schema_id "
      "WHERE tr.parent_class=1 ";
    if (!schema.empty()) sql += " AND s.name = " + quote_literal(schema) + " ";
    sql += "ORDER BY s.name, tr.name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      TriggerInfo t;
      t.name = cell(rs,i,0);
      t.event = cell(rs,i,1);
      t.table = cell(rs,i,2);
      t.timing = cell(rs,i,3);
      t.statement = cell(rs,i,4);
      t.ddl = t.statement;
      t.schema = cell(rs,i,5);
      t.comment = cell(rs,i,6);
      out->push_back(std::move(t));
    }
    return true;
  }

  /// 服务器级登录名。与 `ExtrasService::list_user_details` 保持同一过滤口径
  /// （type IN ('S','U','G') 且排除 ## 内部登录），这样两个接口的登录名集合
  /// 一致。`sys.sql_logins` 只有 SQL 登录有行，用 LEFT JOIN 补策略信息；
  /// 认证方式按 type 归类为 SQL / WINDOWS，权限摘要取首个服务器角色（优先
  /// sysadmin）并附加禁用状态。
  bool list_users(std::vector<UserInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT sp.name, "
      "  CASE WHEN sl.principal_id IS NOT NULL THEN 'SQL' "
      "       WHEN sp.type IN ('U','G') THEN 'WINDOWS' "
      "       ELSE sp.type_desc END, "
      "  CASE WHEN sp.is_disabled = 1 THEN '1' ELSE '0' END, "
      "  ISNULL((SELECT TOP 1 r.name "
      "          FROM sys.server_role_members rm "
      "          JOIN sys.server_principals r "
      "            ON r.principal_id = rm.role_principal_id "
      "          WHERE rm.member_principal_id = sp.principal_id "
      "          ORDER BY CASE WHEN r.name = 'sysadmin' THEN 0 ELSE 1 END, "
      "                   r.name), 'public') "
      "FROM sys.server_principals sp "
      "LEFT JOIN sys.sql_logins sl ON sl.principal_id = sp.principal_id "
      "WHERE sp.type IN ('S','U','G') AND sp.name NOT LIKE '##%' "
      "ORDER BY sp.name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserInfo u;
      u.name = cell(rs, i, 0);
      u.host = "";
      u.plugin = cell(rs, i, 1);
      const std::string disabled = cell(rs, i, 2);
      const std::string role = cell(rs, i, 3);
      std::string priv;
      if (disabled == "1" || disabled == "true") priv = "DISABLED";
      if (!role.empty()) {
        if (!priv.empty()) priv += " ";
        priv += role;
      }
      u.privileges = priv;
      out->push_back(std::move(u));
    }
    return true;
  }

  /// 表空间 = 文件组。`sys.filegroups` + `sys.database_files` 算出总大小与
  /// 已用（FILEPROPERTY SpaceUsed，单位页面）。`autogrow` 是该文件组下任一
  /// 文件配置了增长（growth > 0）。内存优化文件组没有文件，大小记 0。
  bool list_tablespaces(std::vector<TablespaceInfo>* out, std::string* err,
                        std::string* source) override {
    const std::string b = catalog_prefix();
    ResultSet rs = sess_.query(
      "SELECT fg.name, fg.type_desc, "
      "  ISNULL(SUM(mf.size), 0) * 8192, "
      "  ISNULL(SUM(CAST(FILEPROPERTY(mf.name, 'SpaceUsed') AS bigint)), 0) * 8192, "
      "  MAX(CAST(CASE WHEN mf.growth > 0 THEN 1 ELSE 0 END AS int)) "
      "FROM " + b + "sys.filegroups fg "
      "LEFT JOIN " + b + "sys.database_files mf ON mf.data_space_id = fg.data_space_id "
      "GROUP BY fg.name, fg.type_desc ORDER BY fg.name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      TablespaceInfo t;
      t.name = cell(rs, i, 0);
      t.type = cell(rs, i, 1);
      t.size_bytes = u64(rs, i, 2);
      t.used_bytes = u64(rs, i, 3);
      t.used_known = !cell(rs, i, 3).empty();
      t.autoextend = cell(rs, i, 4) == "1";
      out->push_back(std::move(t));
    }
    if (source) *source = "catalog";
    return true;
  }

  /// 分区。SQL Server 的分区是索引/堆属性：`sys.partitions` 每个物理分区
  /// 一行。没有分区方案时整张表就是一个物理分区（partition_number=1），
  /// 对外报成「非分区表」：返回空列表，与其他后端语义一致。边界值取
  /// `sys.partition_range_values`（RANGE LEFT 的边界属于左分区、RANGE RIGHT
  /// 属于右分区，编号语义由数据库自己维护，这里只报原始边界；首个分区之前
  /// 没有下界、最后一个分区之上没有上界，对应行 high_value 留空）。
  bool list_partitions(const std::string& schema, const std::string& table,
                       std::vector<PartitionInfo>* out, std::string* err,
                       std::string* source) override {
    const std::string b = catalog_prefix();
    std::string sql =
      "SELECT p.partition_number, ISNULL(p.rows, 0), "
      "  ISNULL((SELECT SUM(au.total_pages) FROM " + b + "sys.allocation_units au "
      "           WHERE au.container_id = p.partition_id), 0) * 8192, "
      "  ISNULL(CAST(rv.value AS nvarchar(64)), ''), ISNULL(ds.name, ''), "
      "  ISNULL(ps.name, '') "
      "FROM " + b + "sys.partitions p "
      "JOIN " + b + "sys.objects o ON o.object_id = p.object_id "
      "JOIN " + b + "sys.schemas s ON s.schema_id = o.schema_id "
      "LEFT JOIN " + b + "sys.indexes i ON i.object_id = p.object_id AND i.index_id = p.index_id "
      "LEFT JOIN " + b + "sys.data_spaces ds ON ds.data_space_id = i.data_space_id "
      "LEFT JOIN " + b + "sys.partition_schemes ps ON ps.data_space_id = i.data_space_id "
      "LEFT JOIN " + b + "sys.partition_range_values rv ON rv.function_id = ps.function_id "
      "  AND rv.boundary_id = p.partition_number "
      "WHERE s.name = " + quote_literal(schema) +
      " AND o.name = " + quote_literal(table) +
      " AND p.index_id IN (0,1) ORDER BY p.partition_number";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    // 没有分区方案的表只有 1 个「分区」（整张表），对外报成非分区：空列表。
    const bool has_scheme = !rs.rows.empty() && !cell(rs, 0, 5).empty();
    if (!has_scheme) { if (source) *source = "catalog"; return true; }
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      PartitionInfo p;
      p.partition = cell(rs, i, 0);
      p.rows = u64(rs, i, 1);
      p.size_bytes = u64(rs, i, 2);
      p.high_value = cell(rs, i, 3);
      p.tablespace = cell(rs, i, 4);
      out->push_back(std::move(p));
    }
    if (source) *source = "catalog";
    return true;
  }

  bool show_create_table(const std::string& schema, const std::string& table,
                         std::string* ddl, std::string* err) override {
    // SQL Server 无 SHOW CREATE TABLE；用列信息重建
    std::vector<ColumnInfo> cols;
    if (!list_columns(schema, table, &cols, err)) return false;
    std::ostringstream o;
    o << "CREATE TABLE " << quote_ident(schema) << "." << quote_ident(table) << " (\n";
    for (size_t i = 0; i < cols.size(); ++i) {
      if (i) o << ",\n";
      o << "  " << quote_ident(cols[i].name) << " " << cols[i].column_type;
      if (cols[i].is_nullable == "NO") o << " NOT NULL";
      if (!cols[i].column_default.empty()) o << " DEFAULT " << cols[i].column_default;
    }
    // 主键
    std::vector<std::string> pk;
    for (const auto& c : cols) if (c.column_key == "PRI") pk.push_back(c.name);
    if (!pk.empty()) {
      o << ",\n  PRIMARY KEY (";
      for (size_t i = 0; i < pk.size(); ++i) { if (i) o << ", "; o << quote_ident(pk[i]); }
      o << ")";
    }
    o << "\n)";
    *ddl = o.str();
    return true;
  }

 private:
  DbSession& sess_;
  std::string db_;
};

}  // namespace

std::unique_ptr<MetadataProvider> make_mssql_metadata_provider(DbSession& s) {
  return uvcat::make_unique<MssqlMetadata>(s);
}

}  // namespace uvcat
