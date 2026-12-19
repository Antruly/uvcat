/**
 * Oracle 元数据（ALL_* / USER_* 数据字典视图）。
 *
 * Oracle 的「schema」就是用户（owner）。所以 list_schemas 返回所有可见
 * owner，表/列等按 owner = schema 过滤。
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
    // column_type 带长度/精度（VARCHAR2(64) / NUMBER(10) / NUMBER(12,2)），
    // 跨库传输时才能生成正确的目标列类型；data_type 保留原始类型名。
    std::string sql =
      "SELECT c.column_name, c.data_type, "
      "  CASE "
      "    WHEN c.data_type IN ('VARCHAR2','NVARCHAR2','CHAR','NCHAR','RAW') "
      "         AND c.char_length IS NOT NULL "
      "      THEN c.data_type || '(' || c.char_length || ')' "
      "    WHEN c.data_type = 'NUMBER' AND c.data_precision IS NOT NULL THEN "
      "      'NUMBER(' || c.data_precision || "
      "      CASE WHEN c.data_scale IS NOT NULL AND c.data_scale > 0 "
      "           THEN ',' || c.data_scale ELSE '' END || ')' "
      "    ELSE c.data_type END, "
      "  c.nullable, '', NVL(c.data_default,''), '', NVL(cc.comments,''), c.column_id "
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

  /// 外键关系图：基表 + 真实行数 + `all_constraints` 的 R（引用）约束。
  ///
  /// 只收 `all_tables`（排除回收站与视图）；`delete_rule` 即 ON DELETE，
  /// Oracle 没有 ON UPDATE 子句，`on_update` 留空。复合外键按 `cc.position`
  /// 逐列展开，只连同 schema（owner）内的两端。
  bool relations(const std::string& schema, RelationGraph* out,
                 std::string* err) override {
    out->schema = schema;
    out->nodes.clear();
    out->edges.clear();

    std::string sql =
      "SELECT table_name FROM all_tables WHERE owner = " + quote_literal(schema) +
      " AND table_name NOT LIKE 'BIN$%' ORDER BY table_name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }

    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RelationNode n;
      n.table = cell(rs,i,0);

      ResultSet cols = sess_.query(
        "SELECT column_name FROM all_tab_columns "
        "WHERE owner = " + quote_literal(schema) +
        " AND table_name = " + quote_literal(n.table) +
        " ORDER BY column_id");
      if (!cols.ok) { if (err) *err = cols.error; return false; }
      for (size_t k = 0; k < cols.rows.size(); ++k)
        n.columns.push_back(cell(cols,k,0));

      // 真实行数：all_tables.num_rows 是统计值，节点上直接展示会和 COUNT(*) 对不上
      ResultSet cnt = sess_.query(
        "SELECT COUNT(*) FROM " + quote_ident(schema) + "." +
        quote_ident(n.table));
      if (!cnt.ok) { if (err) *err = cnt.error; return false; }
      n.rows = u64(cnt, 0, 0);

      out->nodes.push_back(std::move(n));
    }

    sql =
      "SELECT c.table_name, r.table_name, c.constraint_name, "
      "  cc.column_name, rc.column_name, c.delete_rule "
      "FROM all_constraints c "
      "JOIN all_constraints r ON r.owner = c.r_owner "
      "  AND r.constraint_name = c.r_constraint_name "
      "JOIN all_cons_columns cc ON cc.owner = c.owner "
      "  AND cc.constraint_name = c.constraint_name "
      "JOIN all_cons_columns rc ON rc.owner = r.owner "
      "  AND rc.constraint_name = r.constraint_name "
      " AND rc.position = cc.position "
      "WHERE c.owner = " + quote_literal(schema) +
      " AND r.owner = " + quote_literal(schema) +
      " AND c.constraint_type = 'R' "
      "ORDER BY c.table_name, c.constraint_name, cc.position";
    ResultSet fks = sess_.query(sql);
    if (!fks.ok) { if (err) *err = fks.error; return false; }
    for (size_t i = 0; i < fks.rows.size(); ++i) {
      RelationEdge e;
      e.from = cell(fks,i,0);
      e.to = cell(fks,i,1);
      e.name = cell(fks,i,2);
      e.column = cell(fks,i,3);
      e.ref_column = cell(fks,i,4);
      e.on_delete = cell(fks,i,5);
      out->edges.push_back(std::move(e));
    }
    return true;
  }

  bool list_triggers(const std::string& schema,
                     std::vector<TriggerInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT trigger_name, triggering_event, table_name, "
      "  NVL(trigger_type,''), NVL(trigger_body,'') "
      "FROM all_triggers WHERE owner = " + quote_literal(schema) +
      " ORDER BY trigger_name";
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
      // Oracle 数据字典里没有现成的 CREATE TRIGGER 文本，由子句合成（真实字段值）。
      if (!t.statement.empty()) {
        t.ddl = "CREATE OR REPLACE TRIGGER " + quote_ident(schema) + "." +
                quote_ident(t.name) + "\n  " + t.timing + " " + t.event + " ON " +
                quote_ident(schema) + "." + quote_ident(t.table) + "\n" +
                t.statement;
      }
      out->push_back(std::move(t));
    }
    return true;
  }

  bool list_views(const std::string& schema,
                  std::vector<ViewInfo>* out, std::string* err) override {
    std::string sql =
      "SELECT v.view_name, '', 'SELECT ', NVL(c.comments,'') "
      "FROM all_views v LEFT JOIN all_tab_comments c "
      "  ON c.owner = v.owner AND c.table_name = v.view_name "
      "WHERE v.owner = " + quote_literal(schema) + " ORDER BY v.view_name";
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
    // ACCOUNT_STATUS 只在 DBA_USERS / USER_USERS 上，ALL_USERS 没有这一列；
    // 先用 DBA_USERS（system 等 DBA 账号可用），普通账号无权访问时降级到 ALL_USERS。
    ResultSet rs = sess_.query(
      "SELECT username, '', '', "
      "  CASE WHEN account_status LIKE 'OPEN%' THEN 'OPEN' ELSE account_status END "
      "FROM dba_users ORDER BY username");
    if (!rs.ok) {
      rs = sess_.query(
        "SELECT username, '', '', '' FROM all_users ORDER BY username");
    }
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserInfo u;
      u.name = cell(rs,i,0); u.privileges = cell(rs,i,3);
      out->push_back(std::move(u));
    }
    return true;
  }

  /// 表空间。优先 DBA_TABLESPACES + DBA_TABLESPACE_USAGE_METRICS（需要
  /// DBA 权限）；普通用户看不到 DBA_*，降级到 USER_TABLESPACES（只有当前
  /// 用户能用的表空间，字段也少），并在 `source` 标 "user_view"。
  /// 两边都失败才返回 false。
  ///
  /// 大小单位：DBA 视图里是数据块数，乘以 block_size 换算成字节。
  /// USER_TABLESPACES 没有占用信息，size/used 留 0。
  bool list_tablespaces(std::vector<TablespaceInfo>* out, std::string* err,
                        std::string* source) override {
    out->clear();
    {
      ResultSet rs = sess_.query(
        "SELECT t.tablespace_name, t.contents, t.block_size, "
        "  COALESCE(u.tablespace_size, 0), COALESCE(u.used_space, 0), "
        "  CASE WHEN EXISTS (SELECT 1 FROM dba_data_files f "
        "         WHERE f.tablespace_name = t.tablespace_name AND f.autoextensible = 'YES') "
        "       OR EXISTS (SELECT 1 FROM dba_temp_files f "
        "         WHERE f.tablespace_name = t.tablespace_name AND f.autoextensible = 'YES') "
        "       THEN 1 ELSE 0 END "
        "FROM dba_tablespaces t "
        "LEFT JOIN dba_tablespace_usage_metrics u "
        "  ON u.tablespace_name = t.tablespace_name "
        "ORDER BY t.tablespace_name");
      if (rs.ok) {
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          TablespaceInfo t;
          t.name = cell(rs, i, 0);
          t.type = cell(rs, i, 1);
          const uint64_t block = u64(rs, i, 2);
          t.size_bytes = u64(rs, i, 3) * block;
          t.used_bytes = u64(rs, i, 4) * block;
          t.used_known = !cell(rs, i, 4).empty();
          t.autoextend = cell(rs, i, 5) == "1";
          out->push_back(std::move(t));
        }
        if (source) *source = "catalog";
        return true;
      }
      if (err) *err = rs.error;
    }
    // 降级：USER_TABLESPACES（14 列，含 contents/status/block_size）
    ResultSet r2 = sess_.query(
      "SELECT tablespace_name, contents, 0, 0, block_size "
      "FROM user_tablespaces ORDER BY tablespace_name");
    if (!r2.ok) {
      if (err)
        *err = "无法读取表空间列表：需要 DBA_TABLESPACES（DBA 权限）或可用的 "
               "USER_TABLESPACES 视图；后者报错：" + r2.error;
      return false;
    }
    for (size_t i = 0; i < r2.rows.size(); ++i) {
      TablespaceInfo t;
      t.name = cell(r2, i, 0);
      t.type = cell(r2, i, 1);
      out->push_back(std::move(t));
    }
    if (source) *source = "user_view";
    if (err) err->clear();
    return true;
  }

  /// 分区。优先 DBA_TAB_PARTITIONS / DBA_TAB_SUBPARTITIONS；权限不足时
  /// 降级到 ALL_TAB_PARTITIONS / ALL_TAB_SUBPARTITIONS（当前用户可见的
  /// 表）。非分区表两处都查不到行，返回空列表。
  ///
  /// 输出顺序：按分区位置，每个一级分区后跟它的子分区（如有）。
  bool list_partitions(const std::string& schema, const std::string& table,
                       std::vector<PartitionInfo>* out, std::string* err,
                       std::string* source) override {
    out->clear();
    const std::string sch = quote_literal(schema);
    const std::string tab = quote_literal(table);
    // 块大小：普通用户读不到 v$parameter，退回 8192（多数实例的默认值，
    // 与 DBA_TABLESPACES 的 block_size 一致；查询本身不依赖它成功）。
    uint64_t block_size = 8192;
    {
      ResultSet bs = sess_.query(
          "SELECT TO_NUMBER(value) FROM v$parameter WHERE name='db_block_size'");
      if (bs.ok && !bs.rows.empty()) {
        const uint64_t v = u64(bs, 0, 0);
        if (v > 0) block_size = v;
      }
    }
    const std::string block_expr = std::to_string(block_size);
    struct Row { std::string partition, subpartition, high_value, tablespace;
                 uint64_t rows, size; };
    auto fetch = [&](const char* part_view, const char* sub_view,
                     std::vector<Row>* rows, std::string* view_err) -> bool {
      // 一级分区
      ResultSet rs = sess_.query(
        std::string("SELECT partition_name, '', ")
        + "NVL(num_rows,0), NVL(blocks,0) * " + block_expr + ", "
        + "high_value, NVL(tablespace_name,''), NVL(partition_position,0) "
        + "FROM " + std::string(part_view)
        + " WHERE table_owner = " + sch + " AND table_name = " + tab
        + " ORDER BY partition_position");
      if (!rs.ok) { if (view_err) *view_err = rs.error; return false; }
      // 子分区
      ResultSet subs = sess_.query(
        std::string("SELECT partition_name, subpartition_name, ")
        + "NVL(num_rows,0), NVL(blocks,0) * " + block_expr + ", "
        + "high_value, NVL(tablespace_name,''), NVL(subpartition_position,0) "
        + "FROM " + std::string(sub_view)
        + " WHERE table_owner = " + sch + " AND table_name = " + tab
        + " ORDER BY partition_position, subpartition_position");
      if (!subs.ok) { if (view_err) *view_err = subs.error; return false; }
      std::vector<Row> subrows;
      for (size_t i = 0; i < subs.rows.size(); ++i) {
        Row r;
        r.partition = cell(subs, i, 0);
        r.subpartition = cell(subs, i, 1);
        r.rows = u64(subs, i, 2);
        r.size = u64(subs, i, 3);
        r.high_value = cell(subs, i, 4);
        r.tablespace = cell(subs, i, 5);
        subrows.push_back(std::move(r));
      }
      for (size_t i = 0; i < rs.rows.size(); ++i) {
        Row r;
        r.partition = cell(rs, i, 0);
        r.rows = u64(rs, i, 2);
        r.size = u64(rs, i, 3);
        r.high_value = cell(rs, i, 4);
        r.tablespace = cell(rs, i, 5);
        bool has_subs = false;
        for (const Row& s : subrows) {
          if (s.partition == r.partition) { has_subs = true; break; }
        }
        if (!has_subs) rows->push_back(std::move(r));
        for (const Row& s : subrows) {
          if (s.partition != r.partition) continue;
          Row c = s;
          c.high_value = r.high_value;  // 子分区行沿用一级分区的边界
          rows->push_back(std::move(c));
        }
      }
      return true;
    };

    std::vector<Row> rows;
    std::string dba_err, all_err;
    if (fetch("dba_tab_partitions", "dba_tab_subpartitions", &rows, &dba_err)) {
      if (source) *source = "catalog";
    } else {
      rows.clear();
      if (!fetch("all_tab_partitions", "all_tab_subpartitions", &rows, &all_err)) {
        if (err) {
          *err = "无法读取分区：DBA_TAB_PARTITIONS（" + dba_err +
                 "）与 ALL_TAB_PARTITIONS（" + all_err +
                 "）都失败";
        }
        return false;
      }
      if (source) *source = "user_view";
    }
    for (Row& r : rows) {
      PartitionInfo p;
      p.partition = std::move(r.partition);
      p.subpartition = std::move(r.subpartition);
      p.rows = r.rows;
      p.size_bytes = r.size;
      p.high_value = std::move(r.high_value);
      p.tablespace = std::move(r.tablespace);
      out->push_back(std::move(p));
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
  return uvcat::make_unique<OracleMetadata>(s);
}

}  // namespace uvcat
