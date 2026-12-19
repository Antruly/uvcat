/**
 * PostgreSQL 元数据（pg_catalog + information_schema）。
 * 与 MySQL 版返回完全相同的结构，上层无需区分。
 */
#include "uvcat/db/metadata.h"
#include "uvcat/compat.h"
#include <algorithm>
#include <sstream>

namespace uvcat {
namespace {

std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  const std::string& v = rs.rows[r][c];
  return v == "\\N" ? std::string() : v;
}
uint64_t u64(const ResultSet& rs, size_t r, size_t c) {
  try { return std::stoull(cell(rs,r,c)); } catch (...) { return 0; }
}
uint32_t u32(const ResultSet& rs, size_t r, size_t c) {
  try { return (uint32_t)std::stoul(cell(rs,r,c)); } catch (...) { return 0; }
}

class PgMetadata final : public MetadataProvider {
 public:
  explicit PgMetadata(DbSession& s) : sess_(s) {}

  std::string placeholder(size_t ordinal) override {
    return "$" + std::to_string(ordinal);
  }
  std::string quote_ident(const std::string& id) override {
    std::string o = "\"";
    for (char c : id) { if (c == '"') o += "\"\""; o.push_back(c); }
    o.push_back('"');
    return o;
  }
  std::string quote_literal(const std::string& v) override {
    // PostgreSQL 标准转义：单引号 → 两个单引号；反斜杠在 standard_conforming_strings=on
    //（PG 9.1+ 默认）时不做特殊处理。
    std::string o = "'";
    for (char c : v) {
      if (c == '\'') o += "''";
      else o.push_back(c);
    }
    o.push_back('\'');
    return o;
  }

  // PG 的「schema」是 search_path 里的命名空间，不是 database
  bool list_schemas(std::vector<SchemaInfo>* out, std::string* err) override {
    ResultSet rs = sess_.query(
      "SELECT nspname, '', '' FROM pg_namespace "
      "WHERE nspname NOT LIKE 'pg\\_%' AND nspname <> 'information_schema' "
      "ORDER BY nspname");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i)
      out->push_back({cell(rs,i,0), "", ""});
    return true;
  }

  bool list_tables(const std::string& schema,
                   std::vector<TableInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT c.relname, "
      "  CASE c.relkind WHEN 'r' THEN 'BASE TABLE' WHEN 'v' THEN 'VIEW' "
      "                 WHEN 'm' THEN 'MATERIALIZED VIEW' WHEN 'p' THEN 'PARTITIONED TABLE' "
      "                 ELSE c.relkind::text END, "
      "  COALESCE(am.amname,''), '', "
      "  GREATEST(c.reltuples::bigint, 0), pg_total_relation_size(c.oid), "
      "  pg_indexes_size(c.oid), COALESCE(obj_description(c.oid),'') "
      "FROM pg_class c "
      "JOIN pg_namespace n ON n.oid = c.relnamespace "
      "LEFT JOIN pg_am am ON am.oid = c.relam "
      "WHERE n.nspname = " + quote_literal(schema) +
      " AND c.relkind IN ('r','v','m','p') "
      "ORDER BY c.relname";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      TableInfo t;
      t.name = cell(rs,i,0); t.type = cell(rs,i,1); t.engine = cell(rs,i,2);
      t.rows_estimate = u64(rs,i,4); t.data_length = u64(rs,i,5);
      t.index_length = u64(rs,i,6); t.comment = cell(rs,i,7);
      out->push_back(std::move(t));
    }
    return true;
  }

  bool list_columns(const std::string& schema, const std::string& table,
                    std::vector<ColumnInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT a.attname, "
      "  format_type(a.atttypid, a.atttypmod), "
      "  format_type(a.atttypid, a.atttypmod), "
      "  CASE WHEN a.attnotnull THEN 'NO' ELSE 'YES' END, "
      "  CASE WHEN EXISTS (SELECT 1 FROM pg_constraint pc "
      "        WHERE pc.conrelid = c.oid AND pc.contype='p' AND a.attnum = ANY(pc.conkey)) "
      "       THEN 'PRI' "
      "       WHEN EXISTS (SELECT 1 FROM pg_constraint pc "
      "        WHERE pc.conrelid = c.oid AND pc.contype='u' AND a.attnum = ANY(pc.conkey)) "
      "       THEN 'UNI' ELSE '' END, "
      "  COALESCE(pg_get_expr(d.adbin, d.adrelid),''), "
      "  CASE WHEN a.attidentity <> '' THEN 'identity' "
      "       WHEN a.attgenerated <> '' THEN 'generated' ELSE '' END, "
      "  COALESCE(col_description(c.oid, a.attnum),''), a.attnum::int "
      "FROM pg_attribute a "
      "JOIN pg_class c ON c.oid = a.attrelid "
      "JOIN pg_namespace n ON n.oid = c.relnamespace "
      "LEFT JOIN pg_attrdef d ON d.adrelid = c.oid AND d.adnum = a.attnum "
      "WHERE n.nspname = " + quote_literal(schema) +
      " AND c.relname = " + quote_literal(table) +
      " AND a.attnum > 0 AND NOT a.attisdropped "
      "ORDER BY a.attnum";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ColumnInfo c;
      c.name = cell(rs,i,0); c.data_type = cell(rs,i,1);
      c.column_type = cell(rs,i,2); c.is_nullable = cell(rs,i,3);
      c.column_key = cell(rs,i,4); c.column_default = cell(rs,i,5);
      c.extra = cell(rs,i,6); c.comment = cell(rs,i,7); c.ordinal = u32(rs,i,8);
      out->push_back(std::move(c));
    }
    return true;
  }

  bool list_indexes(const std::string& schema, const std::string& table,
                    std::vector<IndexInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT i.relname, ix.indisunique, a.attname, "
      "  (k.ord::int), COALESCE(am.amname,'') "
      "FROM pg_index ix "
      "JOIN pg_class i ON i.oid = ix.indexrelid "
      "JOIN pg_class c ON c.oid = ix.indrelid "
      "JOIN pg_namespace n ON n.oid = c.relnamespace "
      "LEFT JOIN pg_am am ON am.oid = i.relam "
      "CROSS JOIN LATERAL unnest(ix.indkey) WITH ORDINALITY AS k(attnum, ord) "
      "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = k.attnum "
      "WHERE n.nspname = " + quote_literal(schema) +
      " AND c.relname = " + quote_literal(table) +
      " ORDER BY i.relname, k.ord";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      IndexInfo x;
      x.name = cell(rs,i,0);
      x.unique = cell(rs,i,1) == "t" || cell(rs,i,1) == "true";
      x.column = cell(rs,i,2); x.seq = u32(rs,i,3); x.index_type = cell(rs,i,4);
      out->push_back(std::move(x));
    }
    return true;
  }

  bool list_foreign_keys(const std::string& schema, const std::string& table,
                         std::vector<ForeignKeyInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT con.conname, a.attname, fn.nspname, fc.relname, fa.attname, "
      "  CASE con.confupdtype WHEN 'a' THEN 'NO ACTION' WHEN 'r' THEN 'RESTRICT' "
      "       WHEN 'c' THEN 'CASCADE' WHEN 'n' THEN 'SET NULL' WHEN 'd' THEN 'SET DEFAULT' "
      "       ELSE '' END, "
      "  CASE con.confdeltype WHEN 'a' THEN 'NO ACTION' WHEN 'r' THEN 'RESTRICT' "
      "       WHEN 'c' THEN 'CASCADE' WHEN 'n' THEN 'SET NULL' WHEN 'd' THEN 'SET DEFAULT' "
      "       ELSE '' END "
      "FROM pg_constraint con "
      "JOIN pg_class c ON c.oid = con.conrelid "
      "JOIN pg_namespace n ON n.oid = c.relnamespace "
      "JOIN pg_class fc ON fc.oid = con.confrelid "
      "JOIN pg_namespace fn ON fn.oid = fc.relnamespace "
      "CROSS JOIN LATERAL unnest(con.conkey) WITH ORDINALITY AS k(attnum, ord) "
      "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = k.attnum "
      "JOIN pg_attribute fa ON fa.attrelid = fc.oid "
      "  AND fa.attnum = con.confkey[k.ord] "
      "WHERE con.contype = 'f' AND n.nspname = " + quote_literal(schema) +
      " AND c.relname = " + quote_literal(table) +
      " ORDER BY con.conname, k.ord";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ForeignKeyInfo f;
      f.name = cell(rs,i,0); f.column = cell(rs,i,1);
      f.ref_schema = cell(rs,i,2); f.ref_table = cell(rs,i,3);
      f.ref_column = cell(rs,i,4); f.on_update = cell(rs,i,5); f.on_delete = cell(rs,i,6);
      out->push_back(std::move(f));
    }
    return true;
  }

  /// 外键关系图：基表 + 真实行数 + pg_constraint 里的外键边。
  ///
  /// 只收普通表（`relkind IN ('r','p')`），视图 / 外部表不参与；复合外键按
  /// `conkey` 的列序逐列展开成多条边（一条外键的两个列对前端是两根线）。
  /// 只连本 schema 内的两端 —— 跨 schema 的引用没有对应节点。
  bool relations(const std::string& schema, RelationGraph* out,
                 std::string* err) override {
    out->schema = schema;
    out->nodes.clear();
    out->edges.clear();

    std::string sql =
      "SELECT c.relname FROM pg_class c "
      "JOIN pg_namespace n ON n.oid = c.relnamespace "
      "WHERE n.nspname = " + quote_literal(schema) +
      "  AND c.relkind IN ('r','p') ORDER BY c.relname";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }

    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RelationNode n;
      n.table = cell(rs,i,0);

      ResultSet cols = sess_.query(
        "SELECT a.attname FROM pg_attribute a "
        "JOIN pg_class c ON c.oid = a.attrelid "
        "JOIN pg_namespace n ON n.oid = c.relnamespace "
        "WHERE n.nspname = " + quote_literal(schema) +
        "  AND c.relname = " + quote_literal(n.table) +
        "  AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum");
      if (!cols.ok) { if (err) *err = cols.error; return false; }
      for (size_t k = 0; k < cols.rows.size(); ++k)
        n.columns.push_back(cell(cols,k,0));

      // 真实行数：reltuples 是估算值，节点上直接展示会和 SELECT COUNT(*) 对不上
      ResultSet cnt = sess_.query(
        "SELECT COUNT(*) FROM " + quote_ident(schema) + "." +
        quote_ident(n.table));
      if (!cnt.ok) { if (err) *err = cnt.error; return false; }
      n.rows = u64(cnt, 0, 0);

      out->nodes.push_back(std::move(n));
    }

    sql =
      "SELECT c.relname, fc.relname, con.conname, a.attname, fa.attname, "
      "  CASE con.confupdtype WHEN 'a' THEN 'NO ACTION' WHEN 'r' THEN 'RESTRICT' "
      "       WHEN 'c' THEN 'CASCADE' WHEN 'n' THEN 'SET NULL' "
      "       WHEN 'd' THEN 'SET DEFAULT' ELSE '' END, "
      "  CASE con.confdeltype WHEN 'a' THEN 'NO ACTION' WHEN 'r' THEN 'RESTRICT' "
      "       WHEN 'c' THEN 'CASCADE' WHEN 'n' THEN 'SET NULL' "
      "       WHEN 'd' THEN 'SET DEFAULT' ELSE '' END "
      "FROM pg_constraint con "
      "JOIN pg_class c ON c.oid = con.conrelid "
      "JOIN pg_namespace n ON n.oid = c.relnamespace "
      "JOIN pg_class fc ON fc.oid = con.confrelid "
      "JOIN pg_namespace fn ON fn.oid = fc.relnamespace "
      "CROSS JOIN LATERAL unnest(con.conkey) WITH ORDINALITY AS k(attnum, ord) "
      "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = k.attnum "
      "JOIN pg_attribute fa ON fa.attrelid = fc.oid "
      "  AND fa.attnum = con.confkey[k.ord] "
      "WHERE con.contype = 'f' "
      "  AND n.nspname = " + quote_literal(schema) +
      "  AND fn.nspname = " + quote_literal(schema) +
      " ORDER BY c.relname, con.conname, k.ord";
    ResultSet fks = sess_.query(sql);
    if (!fks.ok) { if (err) *err = fks.error; return false; }
    for (size_t i = 0; i < fks.rows.size(); ++i) {
      RelationEdge e;
      e.from = cell(fks,i,0);
      e.to = cell(fks,i,1);
      e.name = cell(fks,i,2);
      e.column = cell(fks,i,3);
      e.ref_column = cell(fks,i,4);
      e.on_update = cell(fks,i,5);
      e.on_delete = cell(fks,i,6);
      out->edges.push_back(std::move(e));
    }
    return true;
  }

  bool list_triggers(const std::string& schema,
                     std::vector<TriggerInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT t.tgname, "
      "  CASE WHEN t.tgtype & 4 <> 0 THEN 'INSERT' "
      "       WHEN t.tgtype & 8 <> 0 THEN 'DELETE' "
      "       WHEN t.tgtype & 16 <> 0 THEN 'UPDATE' ELSE 'TRUNCATE' END, "
      "  c.relname, "
      "  CASE WHEN t.tgtype & 2 <> 0 THEN 'BEFORE' "
      "       WHEN t.tgtype & 64 <> 0 THEN 'INSTEAD OF' ELSE 'AFTER' END, "
      "  pg_get_triggerdef(t.oid), COALESCE(obj_description(t.oid, 'pg_trigger'), '') "
      "FROM pg_trigger t "
      "JOIN pg_class c ON c.oid = t.tgrelid "
      "JOIN pg_namespace n ON n.oid = c.relnamespace "
      "WHERE NOT t.tgisinternal AND n.nspname = " + quote_literal(schema) +
      " ORDER BY t.tgname";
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
      t.ddl = t.statement;  // pg_get_triggerdef 即完整 CREATE TRIGGER
      t.comment = cell(rs,i,5);
      out->push_back(std::move(t));
    }
    return true;
  }

  bool list_views(const std::string& schema,
                  std::vector<ViewInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT v.table_name, v.is_updatable, COALESCE(v.view_definition,''), "
      "  COALESCE(obj_description(c.oid),'') "
      "FROM information_schema.views v "
      "JOIN pg_class c ON c.relname = v.table_name "
      "JOIN pg_namespace n ON n.oid = c.relnamespace AND n.nspname = v.table_schema "
      "WHERE v.table_schema = " + quote_literal(schema) +
      " ORDER BY v.table_name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ViewInfo v;
      v.name = cell(rs,i,0); v.is_updatable = cell(rs,i,1);
      v.definition = cell(rs,i,2); v.comment = cell(rs,i,3);
      out->push_back(std::move(v));
    }
    return true;
  }

  bool list_routines(const std::string& schema,
                     std::vector<RoutineInfo>* out, std::string* err) override {
    // 兼容格式 `.nb3` 里，Function/Procedure 的对象名带参数签名
    // （如 "fn_double(x int4)"），且 DDL 里也要带。这里一并取出。
    std::string sql =
      "SELECT p.proname, "
      "  CASE p.prokind WHEN 'p' THEN 'PROCEDURE' ELSE 'FUNCTION' END, "
      "  COALESCE(pg_get_function_identity_arguments(p.oid), ''), "
      "  COALESCE(obj_description(p.oid, 'pg_proc'), '') "
      "FROM pg_proc p JOIN pg_namespace n ON n.oid = p.pronamespace "
      "WHERE n.nspname = " + quote_literal(schema) +
      " ORDER BY p.proname";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RoutineInfo r;
      r.name = cell(rs,i,0); r.type = cell(rs,i,1);
      r.comment = cell(rs,i,3);
      const std::string ident_args = cell(rs,i,2);
      r.signature = ident_args.empty() ? std::string() : "(" + ident_args + ")";
      ResultSet d = sess_.query("SELECT pg_get_functiondef(p.oid) FROM pg_proc p "
        "JOIN pg_namespace n ON n.oid=p.pronamespace WHERE n.nspname=" +
        quote_literal(schema) + " AND p.proname=" + quote_literal(r.name) + " LIMIT 1");
      if (d.ok && !d.rows.empty()) r.ddl = cell(d,0,0);
      out->push_back(std::move(r));
    }
    return true;
  }

  bool list_users(std::vector<UserInfo>* out, std::string* err) override {
    ResultSet rs = sess_.query(
      "SELECT rolname, '', "
      "  CASE WHEN rolsuper THEN 'superuser' "
      "       WHEN rolcreatedb THEN 'createdb' "
      "       WHEN rolcreaterole THEN 'createrole' ELSE '' END, "
      "  CASE WHEN rolcanlogin THEN 'login' ELSE 'nologin' END "
      "FROM pg_roles WHERE rolname NOT LIKE 'pg\\_%' ORDER BY rolname");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserInfo u;
      u.name = cell(rs,i,0); u.host = cell(rs,i,1);
      u.plugin = cell(rs,i,2); u.privileges = cell(rs,i,3);
      out->push_back(std::move(u));
    }
    return true;
  }

  /// 表空间。`pg_tablespace` 对所有用户可读；大小 `pg_tablespace_size()`
  /// 需要该表空间的 CREATE 权限（或超级用户），所以带权限判断取大小，
  /// 拿不到的留 0。若带大小的查询整体失败，降级为只列名字并标 user_view。
  bool list_tablespaces(std::vector<TablespaceInfo>* out, std::string* err,
                        std::string* source) override {
    out->clear();
    {
      ResultSet rs = sess_.query(
        "SELECT spcname, "
        "  CASE WHEN has_tablespace_privilege(oid, 'CREATE') "
        "       THEN pg_tablespace_size(oid) ELSE 0 END "
        "FROM pg_tablespace ORDER BY spcname");
      if (rs.ok) {
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          TablespaceInfo t;
          t.name = cell(rs, i, 0);
          t.size_bytes = u64(rs, i, 1);
          out->push_back(std::move(t));
        }
        if (source) *source = "catalog";
        return true;
      }
      if (err) *err = rs.error;
    }
    // 降级：只列名字（pg_tablespace 本身不受权限限制）
    ResultSet r2 = sess_.query("SELECT spcname FROM pg_tablespace ORDER BY spcname");
    if (!r2.ok) {
      if (err) *err = r2.error;
      return false;
    }
    for (size_t i = 0; i < r2.rows.size(); ++i) {
      TablespaceInfo t;
      t.name = cell(r2, i, 0);
      out->push_back(std::move(t));
    }
    if (source) *source = "user_view";
    if (err) err->clear();
    return true;
  }

  /// 分区。PG 12+ 用 `pg_partition_tree`；更早的版本（PG 10/11 有声明式
  /// 分区但没有该函数）用 pg_inherits 递归。两者都只返回根表之下的节点，
  /// 非分区表得到空列表。
  ///
  /// PG 的嵌套分区就是更深层的分区，没有「子分区」这一独立概念，所以
  /// `subpartition` 留空；每一层节点各自一行。
  bool list_partitions(const std::string& schema, const std::string& table,
                       std::vector<PartitionInfo>* out, std::string* err,
                       std::string* source) override {
    out->clear();
    int version = 0;
    {
      ResultSet v = sess_.query("SELECT current_setting('server_version_num')");
      if (v.ok) version = static_cast<int>(u64(v, 0, 0));
    }
    const std::string sch = quote_literal(schema);
    const std::string tab = quote_literal(table);
    std::string sql;
    if (version >= 120000) {
      sql =
        "SELECT c.relname, GREATEST(c.reltuples::bigint, 0), "
        "       pg_total_relation_size(c.oid), "
        "       COALESCE(pg_get_expr(c.relpartbound, c.oid), ''), "
        "       COALESCE(ts.spcname, '') "
        "FROM pg_class p "
        "JOIN pg_namespace n ON n.oid = p.relnamespace "
        "CROSS JOIN LATERAL pg_partition_tree(p.oid) t "
        "JOIN pg_class c ON c.oid = t.relid "
        "LEFT JOIN pg_tablespace ts ON ts.oid = c.reltablespace "
        "WHERE n.nspname = " + sch + " AND p.relname = " + tab +
        " AND t.level > 0 "
        "ORDER BY t.level, c.relname";
    } else {
      sql =
        "WITH RECURSIVE tree(oid, depth) AS ("
        "  SELECT p.oid, 0 FROM pg_class p "
        "  JOIN pg_namespace n ON n.oid = p.relnamespace "
        "  WHERE n.nspname = " + sch + " AND p.relname = " + tab +
        "  UNION ALL "
        "  SELECT i.inhrelid, t.depth + 1 FROM pg_inherits i "
        "  JOIN tree t ON t.oid = i.inhparent"
        ") "
        "SELECT c.relname, GREATEST(c.reltuples::bigint, 0), "
        "       pg_total_relation_size(c.oid), "
        "       COALESCE(pg_get_expr(c.relpartbound, c.oid), ''), "
        "       COALESCE(ts.spcname, '') "
        "FROM tree t JOIN pg_class c ON c.oid = t.oid "
        "LEFT JOIN pg_tablespace ts ON ts.oid = c.reltablespace "
        "WHERE t.depth > 0 ORDER BY t.depth, c.relname";
    }
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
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

  /// PostgreSQL 的大小写由 ILIKE / LIKE 区分：case_sensitive=false 用
  /// ILIKE（Locale 感知，非 ASCII 也按数据库排序规则比较），true 用 LIKE。
  /// 列只查基表 / 分区表 / 外部表（relkind r/p/f），视图列与基表列重复，
  /// 不纳入列搜索（表搜索仍然包含视图）。
  bool search_objects(const std::vector<std::string>& schemas,
                      const SearchOptions& opts,
                      std::vector<SearchHit>* out, bool* truncated,
                      std::string* err) override {
    out->clear();
    if (truncated) *truncated = false;
    const bool want_tables = opts.scope != SearchScope::Columns;
    const bool want_columns = opts.scope != SearchScope::Tables;
    const char* like = opts.case_sensitive ? "LIKE" : "ILIKE";
    const std::string pat = quote_literal(opts.pattern);
    const std::string limit = std::to_string(opts.limit + 1);

    for (const std::string& schema : schemas) {
      const std::string sch = quote_literal(schema);
      if (want_tables) {
        std::string sql =
            "SELECT c.relname, CASE c.relkind "
            "  WHEN 'v' THEN 'view' WHEN 'm' THEN 'view' ELSE 'table' END "
            "FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = " + sch +
            " AND c.relkind IN ('r','p','v','m')"
            " AND c.relname " + like + " " + pat +
            " ORDER BY c.relname LIMIT " + limit;
        ResultSet rs = sess_.query(sql);
        if (!rs.ok) { if (err) *err = rs.error; return false; }
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          SearchHit h;
          h.schema = schema;
          h.table = cell(rs, i, 0);
          h.kind = cell(rs, i, 1);
          h.match = h.table;
          out->push_back(std::move(h));
        }
      }
      if (want_columns) {
        // 只搜基表（r/p/f）的列
        std::string sql =
            "SELECT c.relname, a.attname "
            "FROM pg_attribute a "
            "JOIN pg_class c ON c.oid = a.attrelid "
            "JOIN pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = " + sch +
            " AND c.relkind IN ('r','p','f')"
            " AND a.attnum > 0 AND NOT a.attisdropped"
            " AND a.attname " + like + " " + pat +
            " ORDER BY c.relname, a.attname LIMIT " + limit;
        ResultSet rs = sess_.query(sql);
        if (!rs.ok) { if (err) *err = rs.error; return false; }
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          SearchHit h;
          h.schema = schema;
          h.table = cell(rs, i, 0);
          h.column = cell(rs, i, 1);
          h.kind = "column";
          h.match = h.column;
          out->push_back(std::move(h));
        }
      }
    }

    std::sort(out->begin(), out->end(), [](const SearchHit& a, const SearchHit& b) {
      if (a.schema != b.schema) return a.schema < b.schema;
      if (a.table != b.table) return a.table < b.table;
      return a.column < b.column;
    });
    if (out->size() > opts.limit) {
      out->resize(opts.limit);
      if (truncated) *truncated = true;
    }
    return true;
  }

  bool show_create_table(const std::string& schema, const std::string& table,
                         std::string* ddl, std::string* err) override {
    // PG 没有 SHOW CREATE TABLE，用列信息重建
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
    // 主键（结构同步/备份还原需要，缺失会让二次比对仍报缺索引）
    std::vector<std::string> pk;
    for (size_t i = 0; i < cols.size(); ++i)
      if (cols[i].column_key == "PRI") pk.push_back(cols[i].name);
    if (!pk.empty()) {
      o << ",\n  PRIMARY KEY (";
      for (size_t i = 0; i < pk.size(); ++i) {
        if (i) o << ", ";
        o << quote_ident(pk[i]);
      }
      o << ")";
    }
    o << "\n)";
    *ddl = o.str();
    return true;
  }

 private:
  DbSession& sess_;
};

}  // namespace

std::unique_ptr<MetadataProvider> make_pg_metadata_provider(DbSession& s) {
  return uvcat::make_unique<PgMetadata>(s);
}

}  // namespace uvcat
