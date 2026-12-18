/**
 * SQLite 元数据（PRAGMA）。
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
uint32_t u32(const ResultSet& rs, size_t r, size_t c) {
  try { return (uint32_t)std::stoul(cell(rs,r,c)); } catch (...) { return 0; }
}

class SqliteMetadata final : public MetadataProvider {
 public:
  explicit SqliteMetadata(DbSession& s) : sess_(s) {}

  std::string placeholder(size_t) override { return "?"; }
  std::string quote_ident(const std::string& id) override {
    std::string o = "\"";
    for (char c : id) { if (c == '"') o += "\"\""; o.push_back(c); }
    return o + "\"";
  }
  std::string quote_literal(const std::string& v) override {
    // SQLite 标准转义：单引号 → 两个单引号
    std::string o = "'";
    for (char c : v) {
      if (c == '\'') o += "''";
      else o.push_back(c);
    }
    return o + "'";
  }

  // SQLite 只有 main / temp 等附加库
  bool list_schemas(std::vector<SchemaInfo>* out, std::string* err) override {
    ResultSet rs = sess_.query("PRAGMA database_list");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i)
      out->push_back({cell(rs,i,1), "", ""});
    return true;
  }

  bool list_tables(const std::string& schema,
                   std::vector<TableInfo>* out, std::string* err) override {
    std::string s = schema.empty() ? "main" : schema;
    std::string sql =
      "SELECT name, type FROM " + quote_ident(s) + ".sqlite_master "
      // 排除 SQLite 内部表：sqlite_sequence 不能显式 CREATE/DROP
      // （"object name reserved for internal use"），它的自增计数通过
      // 每张 AUTOINCREMENT 表 DDL 尾部的 UPDATE 语句恢复。
      "WHERE type IN ('table','view') "
      "AND name NOT IN ('sqlite_sequence','sqlite_stat1','sqlite_stat4') "
      "ORDER BY name";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      TableInfo t;
      t.name = cell(rs,i,0);
      t.type = cell(rs,i,1) == "view" ? "VIEW" : "BASE TABLE";
      // 行数估算
      ResultSet c = sess_.query("SELECT COUNT(*) FROM " +
                                quote_ident(s) + "." + quote_ident(t.name));
      if (c.ok && !c.rows.empty()) {
        try { t.rows_estimate = std::stoull(cell(c,0,0)); } catch (...) {}
      }
      out->push_back(std::move(t));
    }
    return true;
  }

  bool list_columns(const std::string& schema, const std::string& table,
                    std::vector<ColumnInfo>* out, std::string* err) override {
    std::string s = schema.empty() ? "main" : schema;
    ResultSet rs = sess_.query("PRAGMA " + quote_ident(s) + ".table_info(" +
                               quote_literal(table) + ")");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ColumnInfo c;
      c.ordinal = u32(rs,i,0);
      c.name = cell(rs,i,1);
      c.column_type = cell(rs,i,2);
      c.data_type = c.column_type;
      // PRAGMA table_info 第 4 列 notnull：1 = NOT NULL，0 = 可空
      c.is_nullable = cell(rs,i,3) == "1" ? "NO" : "YES";
      c.column_default = cell(rs,i,4);
      c.column_key = cell(rs,i,5) == "1" ? "PRI" : "";
      out->push_back(std::move(c));
    }
    return true;
  }

  bool list_indexes(const std::string& schema, const std::string& table,
                    std::vector<IndexInfo>* out, std::string* err) override {
    std::string s = schema.empty() ? "main" : schema;
    ResultSet rs = sess_.query("PRAGMA " + quote_ident(s) + ".index_list(" +
                               quote_literal(table) + ")");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      IndexInfo ix;
      ix.name = cell(rs,i,1);
      ix.unique = cell(rs,i,2) == "1";
      // 取列
      ResultSet ic = sess_.query("PRAGMA " + quote_ident(s) + ".index_info(" +
                                 quote_literal(ix.name) + ")");
      if (ic.ok) {
        for (size_t k = 0; k < ic.rows.size(); ++k) {
          IndexInfo sub = ix;
          sub.column = cell(ic,k,2);
          sub.seq = u32(ic,k,0);
          out->push_back(std::move(sub));
        }
      } else {
        out->push_back(std::move(ix));
      }
    }
    return true;
  }

  bool list_foreign_keys(const std::string& schema, const std::string& table,
                         std::vector<ForeignKeyInfo>* out, std::string* err) override {
    std::string s = schema.empty() ? "main" : schema;
    ResultSet rs = sess_.query("PRAGMA " + quote_ident(s) + ".foreign_key_list(" +
                               quote_literal(table) + ")");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ForeignKeyInfo f;
      f.name = "fk_" + cell(rs,i,0);
      f.ref_table = cell(rs,i,2);
      f.column = cell(rs,i,3);
      f.ref_column = cell(rs,i,4);
      f.on_update = cell(rs,i,5);
      f.on_delete = cell(rs,i,6);
      out->push_back(std::move(f));
    }
    return true;
  }

  /// 外键关系图：基表 + `COUNT(*)` + `PRAGMA foreign_key_list`。
  ///
  /// SQLite 的 `PRAGMA foreign_key_list` 每行是一列对（复合外键占多行），
  /// 第 3 列是引用表、第 4 列是引用列 —— 若建表时没写引用列（`REFERENCES t`），
  /// 第 4 列是 NULL，这里按「指向该表主键」的语义回填空串而不是编造列名。
  /// 视图不参与：只取 `sqlite_master` 里 `type='table'` 的对象。
  bool relations(const std::string& schema, RelationGraph* out,
                 std::string* err) override {
    const std::string s = schema.empty() ? "main" : schema;
    out->schema = s;
    out->nodes.clear();
    out->edges.clear();

    ResultSet rs = sess_.query(
      "SELECT name FROM " + quote_ident(s) + ".sqlite_master "
      "WHERE type = 'table' "
      "AND name NOT IN ('sqlite_sequence','sqlite_stat1','sqlite_stat4') "
      "ORDER BY name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }

    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RelationNode n;
      n.table = cell(rs,i,0);

      ResultSet cols = sess_.query("PRAGMA " + quote_ident(s) +
                                   ".table_info(" + quote_literal(n.table) + ")");
      if (!cols.ok) { if (err) *err = cols.error; return false; }
      for (size_t k = 0; k < cols.rows.size(); ++k)
        n.columns.push_back(cell(cols,k,1));

      ResultSet cnt = sess_.query("SELECT COUNT(*) FROM " + quote_ident(s) +
                                  "." + quote_ident(n.table));
      if (!cnt.ok) { if (err) *err = cnt.error; return false; }
      try { n.rows = std::stoull(cell(cnt, 0, 0)); } catch (...) { n.rows = 0; }

      out->nodes.push_back(std::move(n));
    }

    // foreign_key_list 的列序：0 id / 1 seq / 2 table / 3 from / 4 to /
    // 5 on_update / 6 on_delete / 7 match。复合外键的多个列共享同一个 id。
    for (const RelationNode& n : out->nodes) {
      ResultSet fks = sess_.query("PRAGMA " + quote_ident(s) +
                                  ".foreign_key_list(" + quote_literal(n.table) + ")");
      if (!fks.ok) { if (err) *err = fks.error; return false; }
      for (size_t k = 0; k < fks.rows.size(); ++k) {
        RelationEdge e;
        e.from = n.table;
        e.to = cell(fks,k,2);
        e.column = cell(fks,k,3);
        e.ref_column = cell(fks,k,4);
        e.on_update = cell(fks,k,5);
        e.on_delete = cell(fks,k,6);
        e.name = "fk_" + cell(fks,k,0);
        out->edges.push_back(std::move(e));
      }
    }
    return true;
  }

  bool list_triggers(const std::string& schema,
                     std::vector<TriggerInfo>* out, std::string* err) override {
    std::string s = schema.empty() ? "main" : schema;
    ResultSet rs = sess_.query(
      "SELECT name, tbl_name, sql FROM " + quote_ident(s) +
      ".sqlite_master WHERE type='trigger' ORDER BY name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      TriggerInfo t;
      t.name = cell(rs,i,0);
      t.table = cell(rs,i,1);
      t.statement = cell(rs,i,2);
      t.ddl = t.statement;  // sqlite_master.sql 即完整 CREATE TRIGGER
      out->push_back(std::move(t));
    }
    return true;
  }

  bool list_views(const std::string& schema,
                  std::vector<ViewInfo>* out, std::string* err) override {
    std::string s = schema.empty() ? "main" : schema;
    ResultSet rs = sess_.query(
      "SELECT name, sql FROM " + quote_ident(s) +
      ".sqlite_master WHERE type='view' ORDER BY name");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i)
      out->push_back({cell(rs,i,0), "", cell(rs,i,1)});
    return true;
  }

  bool show_create_table(const std::string& schema, const std::string& table,
                         std::string* ddl, std::string* err) override {
    std::string s = schema.empty() ? "main" : schema;
    // 视图也要能取（type 不只 'table'）
    ResultSet rs = sess_.query(
      "SELECT sql FROM " + quote_ident(s) + ".sqlite_master "
      "WHERE type IN ('table','view') AND name = " + quote_literal(table));
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    if (rs.rows.empty()) { if (err) *err = "table not found"; return false; }
    *ddl = cell(rs, 0, 0);

    // 参考实现的 SQLite `.nb3`（兼容格式）在表 DDL 末尾追加
    //   UPDATE "main"."sqlite_sequence" SET seq = N WHERE name = '<table>'
    // 这样还原后 AUTOINCREMENT 的上限与备份时一致。
    if (sess_.backend() == "sqlite") {
      ResultSet seq = sess_.query(
          "SELECT seq FROM " + quote_ident(s) + ".sqlite_sequence WHERE name = " +
          quote_literal(table));
      if (seq.ok && !seq.rows.empty() && !cell(seq,0,0).empty()) {
        *ddl += ";UPDATE \"" + s + "\".\"sqlite_sequence\" SET seq = " +
                cell(seq,0,0) + " WHERE name = '" + table + "'";
      } else if (table != "sqlite_sequence") {
        // 不是 AUTOINCREMENT 表，没有 sqlite_sequence 条目
      }
    }
    return true;
  }

 private:
  DbSession& sess_;
};

}  // namespace

std::unique_ptr<MetadataProvider> make_sqlite_metadata_provider(DbSession& s) {
  return uvcat::make_unique<SqliteMetadata>(s);
}

}  // namespace uvcat
