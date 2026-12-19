/**
 * MySQL 元数据实现（information_schema）。
 *
 * 对齐 参考实现的行为：它同样使用 information_schema 系列查询。
 * 具体 SQL 见 docs/API-ALIGNMENT.md 的 B 类。
 */
#include "uvcat/db/metadata.h"
#include "uvcat/compat.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace uvcat {

namespace {

/// LIKE 匹配：`%` 任意串、`_` 单字符、`\` 转义下一个字符。
///
/// 用于没有覆写 `search_objects` 的后端（SQLite / SQL Server / Oracle），
/// 在内存里对 list_tables / list_columns 的结果做匹配。大小写规则按 ASCII
/// 折叠（SQLite 默认 LIKE 即如此）；后端排序规则里的重音/宽度等规则不参与。
/// 需要后端自身排序规则的 MySQL / PostgreSQL 已各自覆写该方法。
bool like_match_ascii(const std::string& text, const std::string& pat,
                      bool case_sensitive) {
  auto fold = [case_sensitive](unsigned char c) -> unsigned char {
    return case_sensitive ? c : static_cast<unsigned char>(std::tolower(c));
  };
  /// `_` 匹配一个字符（不是字节），与 MySQL / PG 的语义一致。
  auto advance_char = [](const std::string& s, size_t i) -> size_t {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    return std::min(i + len, s.size());
  };
  size_t i = 0, j = 0;
  size_t star = std::string::npos;  // 最近一个 % 在模式里的位置
  size_t mark = 0;                  // 该 % 已经吞掉的文本位置
  while (i < text.size()) {
    if (j < pat.size() && pat[j] == '\\' && j + 1 < pat.size()) {
      if (fold(static_cast<unsigned char>(text[i])) ==
          fold(static_cast<unsigned char>(pat[j + 1]))) {
        ++i; j += 2;
        continue;
      }
    } else if (j < pat.size() && pat[j] == '%') {
      star = j++;
      mark = i;
      continue;
    } else if (j < pat.size() && pat[j] == '_') {
      i = advance_char(text, i); ++j;
      continue;
    } else if (j < pat.size() &&
               fold(static_cast<unsigned char>(text[i])) ==
                   fold(static_cast<unsigned char>(pat[j]))) {
      ++i; ++j;
      continue;
    }
    if (star != std::string::npos) {
      j = star + 1;
      mark = advance_char(text, mark);
      i = mark;
      continue;
    }
    return false;
  }
  while (j < pat.size() && pat[j] == '%') ++j;
  return j == pat.size();
}

bool is_view_type(const std::string& type) {
  return type.find("VIEW") != std::string::npos;
}

bool search_hit_less(const SearchHit& a, const SearchHit& b) {
  if (a.schema != b.schema) return a.schema < b.schema;
  if (a.table != b.table) return a.table < b.table;
  return a.column < b.column;
}

}  // namespace

bool MetadataProvider::search_objects(const std::vector<std::string>& schemas,
                                      const SearchOptions& opts,
                                      std::vector<SearchHit>* out,
                                      bool* truncated, std::string* err) {
  out->clear();
  if (truncated) *truncated = false;
  const bool want_tables = opts.scope != SearchScope::Columns;
  const bool want_columns = opts.scope != SearchScope::Tables;

  for (const std::string& schema : schemas) {
    std::vector<TableInfo> tables;
    if (!list_tables(schema, &tables, err)) return false;
    for (const TableInfo& t : tables) {
      if (want_tables &&
          like_match_ascii(t.name, opts.pattern, opts.case_sensitive)) {
        SearchHit h;
        h.schema = schema;
        h.table = t.name;
        h.kind = is_view_type(t.type) ? "view" : "table";
        h.match = t.name;
        out->push_back(std::move(h));
      }
      // 列只搜基表：视图列与基表列是同一份定义，纳入会重复命中
      if (!want_columns || is_view_type(t.type)) continue;
      std::vector<ColumnInfo> columns;
      if (!list_columns(schema, t.name, &columns, err)) return false;
      for (const ColumnInfo& c : columns) {
        if (!like_match_ascii(c.name, opts.pattern, opts.case_sensitive)) {
          continue;
        }
        SearchHit h;
        h.schema = schema;
        h.table = t.name;
        h.column = c.name;
        h.kind = "column";
        h.match = c.name;
        out->push_back(std::move(h));
      }
    }
  }

  std::sort(out->begin(), out->end(), search_hit_less);
  if (out->size() > opts.limit) {
    out->resize(opts.limit);
    if (truncated) *truncated = true;
  }
  return true;
}

namespace {

std::string cell(const ResultSet& rs, size_t row, size_t col) {
  if (row >= rs.rows.size()) return {};
  if (col >= rs.rows[row].size()) return {};
  const std::string& v = rs.rows[row][col];
  return v == "\\N" ? std::string() : v;
}

uint64_t cell_u64(const ResultSet& rs, size_t row, size_t col) {
  std::string v = cell(rs, row, col);
  if (v.empty()) return 0;
  try { return std::stoull(v); } catch (...) { return 0; }
}

uint32_t cell_u32(const ResultSet& rs, size_t row, size_t col) {
  std::string v = cell(rs, row, col);
  if (v.empty()) return 0;
  try { return static_cast<uint32_t>(std::stoul(v)); } catch (...) { return 0; }
}

class MysqlMetadata final : public MetadataProvider {
 public:
  explicit MysqlMetadata(DbSession& s) : sess_(s) {}

  std::string quote_ident(const std::string& ident) override {
    std::string out = "`";
    for (char c : ident) {
      if (c == '`') out.push_back('`');
      out.push_back(c);
    }
    out.push_back('`');
    return out;
  }

  std::string quote_literal(const std::string& v) override {
    std::string out = "'";
    for (char c : v) {
      switch (c) {
        case '\'': out += "\\'"; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\0': out += "\\0"; break;
        default:   out.push_back(c);
      }
    }
    out.push_back('\'');
    return out;
  }

  bool list_schemas(std::vector<SchemaInfo>* out, std::string* err) override {
    static const char* kSql =
        "SELECT SCHEMA_NAME, DEFAULT_CHARACTER_SET_NAME, DEFAULT_COLLATION_NAME "
        "FROM information_schema.SCHEMATA ORDER BY SCHEMA_NAME";
    ResultSet rs = sess_.query(kSql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      out->push_back({cell(rs,i,0), cell(rs,i,1), cell(rs,i,2)});
    }
    return true;
  }

  bool list_tables(const std::string& schema,
                   std::vector<TableInfo>* out, std::string* err) override {
    std::string sql =
        "SELECT TABLE_NAME, TABLE_TYPE, IFNULL(ENGINE,''), IFNULL(TABLE_COLLATION,''), "
        "       IFNULL(TABLE_ROWS,0), IFNULL(DATA_LENGTH,0), IFNULL(INDEX_LENGTH,0), "
        "       IFNULL(TABLE_COMMENT,'') "
        "  FROM information_schema.TABLES "
        " WHERE TABLE_SCHEMA = " + quote_literal(schema) +
        " ORDER BY TABLE_NAME";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      TableInfo t;
      t.name = cell(rs,i,0); t.type = cell(rs,i,1); t.engine = cell(rs,i,2);
      t.collation = cell(rs,i,3); t.rows_estimate = cell_u64(rs,i,4);
      t.data_length = cell_u64(rs,i,5); t.index_length = cell_u64(rs,i,6);
      t.comment = cell(rs,i,7);
      out->push_back(std::move(t));
    }
    return true;
  }

  bool list_columns(const std::string& schema, const std::string& table,
                    std::vector<ColumnInfo>* out, std::string* err) override {
    std::string sql =
        "SELECT COLUMN_NAME, DATA_TYPE, COLUMN_TYPE, IS_NULLABLE, "
        "       IFNULL(COLUMN_KEY,''), IFNULL(COLUMN_DEFAULT,''), "
        "       IFNULL(EXTRA,''), IFNULL(COLUMN_COMMENT,''), ORDINAL_POSITION "
        "  FROM information_schema.COLUMNS "
        " WHERE TABLE_SCHEMA = " + quote_literal(schema) +
        "   AND TABLE_NAME = " + quote_literal(table) +
        " ORDER BY ORDINAL_POSITION";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ColumnInfo c;
      c.name = cell(rs,i,0); c.data_type = cell(rs,i,1); c.column_type = cell(rs,i,2);
      c.is_nullable = cell(rs,i,3); c.column_key = cell(rs,i,4);
      c.column_default = cell(rs,i,5); c.extra = cell(rs,i,6);
      c.comment = cell(rs,i,7); c.ordinal = cell_u32(rs,i,8);
      out->push_back(std::move(c));
    }
    return true;
  }

  bool list_indexes(const std::string& schema, const std::string& table,
                    std::vector<IndexInfo>* out, std::string* err) override {
    std::string sql =
        "SELECT INDEX_NAME, NON_UNIQUE, COLUMN_NAME, SEQ_IN_INDEX, "
        "       IFNULL(INDEX_TYPE,'') "
        "  FROM information_schema.STATISTICS "
        " WHERE TABLE_SCHEMA = " + quote_literal(schema) +
        "   AND TABLE_NAME = " + quote_literal(table) +
        " ORDER BY INDEX_NAME, SEQ_IN_INDEX";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      IndexInfo ix;
      ix.name = cell(rs,i,0); ix.unique = cell(rs,i,1) == "0";
      ix.column = cell(rs,i,2); ix.seq = cell_u32(rs,i,3);
      ix.index_type = cell(rs,i,4);
      out->push_back(std::move(ix));
    }
    return true;
  }

  bool list_foreign_keys(const std::string& schema, const std::string& table,
                         std::vector<ForeignKeyInfo>* out,
                         std::string* err) override {
    std::string sql =
        "SELECT k.CONSTRAINT_NAME, k.COLUMN_NAME, k.REFERENCED_TABLE_SCHEMA, "
        "       k.REFERENCED_TABLE_NAME, k.REFERENCED_COLUMN_NAME, "
        "       IFNULL(r.UPDATE_RULE,''), IFNULL(r.DELETE_RULE,'') "
        "  FROM information_schema.KEY_COLUMN_USAGE k "
        "  LEFT JOIN information_schema.REFERENTIAL_CONSTRAINTS r "
        "    ON r.CONSTRAINT_SCHEMA = k.CONSTRAINT_SCHEMA "
        "   AND r.CONSTRAINT_NAME = k.CONSTRAINT_NAME "
        " WHERE k.TABLE_SCHEMA = " + quote_literal(schema) +
        "   AND k.TABLE_NAME = " + quote_literal(table) +
        "   AND k.REFERENCED_TABLE_NAME IS NOT NULL "
        " ORDER BY k.CONSTRAINT_NAME, k.ORDINAL_POSITION";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      ForeignKeyInfo fk;
      fk.name = cell(rs,i,0); fk.column = cell(rs,i,1);
      fk.ref_schema = cell(rs,i,2); fk.ref_table = cell(rs,i,3);
      fk.ref_column = cell(rs,i,4); fk.on_update = cell(rs,i,5);
      fk.on_delete = cell(rs,i,6);
      out->push_back(std::move(fk));
    }
    return true;
  }

  bool list_triggers(const std::string& schema,
                     std::vector<TriggerInfo>* out, std::string* err) override {
    std::string sql =
        "SELECT TRIGGER_NAME, EVENT_MANIPULATION, EVENT_OBJECT_TABLE, "
        "       ACTION_TIMING, ACTION_STATEMENT "
        "  FROM information_schema.TRIGGERS "
        " WHERE TRIGGER_SCHEMA = " + quote_literal(schema) +
        " ORDER BY TRIGGER_NAME";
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
      const std::string qn = quote_ident(schema) + "." + quote_ident(t.name);
      ResultSet d = sess_.query("SHOW CREATE TRIGGER " + qn);
      if (d.ok && !d.rows.empty()) {
        for (const auto& c : d.rows[0]) {
          if (c.find("CREATE ") != std::string::npos) { t.ddl = c; break; }
        }
        if (t.ddl.empty() && d.rows[0].size() >= 3) t.ddl = d.rows[0][2];
      }
      if (t.ddl.empty()) {
        t.ddl = "CREATE TRIGGER " + qn + " " + t.timing + " " + t.event +
                " ON " + quote_ident(schema) + "." + quote_ident(t.table) +
                " FOR EACH ROW " + t.statement;
      }
      out->push_back(std::move(t));
    }
    return true;
  }

  /// 外键关系图：基表 + 真实行数 + KEY_COLUMN_USAGE / REFERENTIAL_CONSTRAINTS。
  ///
  /// 只收基表（`BASE TABLE`）：视图没有外键，画进图里只是噪声。边只连 schema
  /// 内的两端 —— 跨 schema 外键的 `to` 指向节点集合之外，前端画不出线，
  /// 这里不产出（节点集合是本 schema 的基表）。
  bool relations(const std::string& schema, RelationGraph* out,
                 std::string* err) override {
    out->schema = schema;
    out->nodes.clear();
    out->edges.clear();

    std::string sql =
        "SELECT TABLE_NAME FROM information_schema.TABLES "
        " WHERE TABLE_SCHEMA = " + quote_literal(schema) +
        "   AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }

    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RelationNode n;
      n.table = cell(rs,i,0);

      ResultSet cols = sess_.query(
          "SELECT COLUMN_NAME FROM information_schema.COLUMNS "
          " WHERE TABLE_SCHEMA = " + quote_literal(schema) +
          "   AND TABLE_NAME = " + quote_literal(n.table) +
          " ORDER BY ORDINAL_POSITION");
      if (!cols.ok) { if (err) *err = cols.error; return false; }
      for (size_t k = 0; k < cols.rows.size(); ++k)
        n.columns.push_back(cell(cols,k,0));

      // 真实行数，不用 TABLE_ROWS（InnoDB 的估算值误差可达数量级）
      ResultSet cnt = sess_.query(
          "SELECT COUNT(*) FROM " + quote_ident(schema) + "." +
          quote_ident(n.table));
      if (!cnt.ok) { if (err) *err = cnt.error; return false; }
      n.rows = cell_u64(cnt, 0, 0);

      out->nodes.push_back(std::move(n));
    }

    sql =
        "SELECT k.TABLE_NAME, k.REFERENCED_TABLE_NAME, k.COLUMN_NAME, "
        "       k.REFERENCED_COLUMN_NAME, k.CONSTRAINT_NAME, "
        "       IFNULL(r.UPDATE_RULE,''), IFNULL(r.DELETE_RULE,'') "
        "  FROM information_schema.KEY_COLUMN_USAGE k "
        "  LEFT JOIN information_schema.REFERENTIAL_CONSTRAINTS r "
        "    ON r.CONSTRAINT_SCHEMA = k.CONSTRAINT_SCHEMA "
        "   AND r.CONSTRAINT_NAME = k.CONSTRAINT_NAME "
        " WHERE k.TABLE_SCHEMA = " + quote_literal(schema) +
        "   AND k.REFERENCED_TABLE_SCHEMA = " + quote_literal(schema) +
        "   AND k.REFERENCED_TABLE_NAME IS NOT NULL "
        " ORDER BY k.TABLE_NAME, k.CONSTRAINT_NAME, k.ORDINAL_POSITION";
    ResultSet fks = sess_.query(sql);
    if (!fks.ok) { if (err) *err = fks.error; return false; }
    for (size_t i = 0; i < fks.rows.size(); ++i) {
      RelationEdge e;
      e.from = cell(fks,i,0);
      e.to = cell(fks,i,1);
      e.column = cell(fks,i,2);
      e.ref_column = cell(fks,i,3);
      e.name = cell(fks,i,4);
      e.on_update = cell(fks,i,5);
      e.on_delete = cell(fks,i,6);
      out->edges.push_back(std::move(e));
    }
    return true;
  }

  bool list_views(const std::string& schema,
                  std::vector<ViewInfo>* out, std::string* err) override {
    std::string sql =
        "SELECT v.TABLE_NAME, v.IS_UPDATABLE, v.VIEW_DEFINITION, "
        "       IFNULL(t.TABLE_COMMENT,'') "
        "  FROM information_schema.VIEWS v "
        "  LEFT JOIN information_schema.TABLES t "
        "    ON t.TABLE_SCHEMA = v.TABLE_SCHEMA AND t.TABLE_NAME = v.TABLE_NAME "
        " WHERE v.TABLE_SCHEMA = " + quote_literal(schema) +
        " ORDER BY v.TABLE_NAME";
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
    std::string sql =
        "SELECT ROUTINE_NAME, ROUTINE_TYPE, IFNULL(ROUTINE_COMMENT,'') "
        "  FROM information_schema.ROUTINES "
        " WHERE ROUTINE_SCHEMA = " + quote_literal(schema) +
        " ORDER BY ROUTINE_TYPE, ROUTINE_NAME";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      RoutineInfo ri;
      ri.name = cell(rs, i, 0);
      ri.type = cell(rs, i, 1);
      ri.comment = cell(rs, i, 2);
      // 兼容格式 `.nb3` 里 MySQL 例程名不带参数签名
      // 取完整定义
      std::string ddl_sql = "SHOW CREATE " + ri.type + " " +
                            quote_ident(schema) + "." + quote_ident(ri.name);
      ResultSet d = sess_.query(ddl_sql);
      if (d.ok && !d.rows.empty()) {
        // SHOW CREATE PROCEDURE 返回多列，最后几列是定义
        // SHOW CREATE PROCEDURE/FUNCTION 返回：
        //   (Procedure, sql_mode, Create Procedure, character_set_client,
        //    collation_connection, Database Collation)
        // 取"以 CREATE 开头"的那一列。
        for (const auto& c : d.rows[0]) {
          size_t p = c.find_first_not_of(" \t\n");
          if (p != std::string::npos && c.compare(p, 6, "CREATE") == 0) {
            ri.ddl = c;
            break;
          }
        }
        if (ri.ddl.empty() && d.rows[0].size() >= 3) ri.ddl = d.rows[0][2];
      }
      out->push_back(std::move(ri));
    }
    return true;
  }

  bool list_events(const std::string& schema,
                   std::vector<EventInfo>* out, std::string* err) override {
    std::string sql =
        "SELECT EVENT_NAME, STATUS, LAST_EXECUTED, STARTS, ENDS, "
        "       INTERVAL_VALUE, INTERVAL_FIELD, EXECUTE_AT, "
        "       EVENT_DEFINITION, EVENT_COMMENT "
        "  FROM information_schema.EVENTS "
        " WHERE EVENT_SCHEMA = " + quote_literal(schema) +
        " ORDER BY EVENT_NAME";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      EventInfo ev;
      ev.name = cell(rs, i, 0);
      ev.status = cell(rs, i, 1);
      ev.last_executed = cell(rs, i, 2);
      ev.starts = cell(rs, i, 3);
      ev.ends = cell(rs, i, 4);
      ev.interval_value = cell(rs, i, 5);
      ev.interval_field = cell(rs, i, 6);
      ev.execute_at = cell(rs, i, 7);
      ev.body = cell(rs, i, 8);
      ev.comment = cell(rs, i, 9);
      std::string ddl_sql = "SHOW CREATE EVENT " + quote_ident(schema) + "." +
                            quote_ident(ev.name);
      ResultSet d = sess_.query(ddl_sql);
      if (d.ok && !d.rows.empty()) {
        for (const auto& c : d.rows[0]) {
          if (c.find("CREATE") != std::string::npos) { ev.ddl = c; break; }
        }
        if (ev.ddl.empty() && d.rows[0].size() >= 3) ev.ddl = d.rows[0][2];
      }
      out->push_back(std::move(ev));
    }
    return true;
  }

  bool list_users(std::vector<UserInfo>* out, std::string* err) override {
    // MySQL 8 的数据在 mysql.user；低权限用户可能看不到 → 明确报错而不是空
    ResultSet rs = sess_.query(
      "SELECT User, Host, IFNULL(plugin,''), IFNULL(account_locked,'N') "
      "FROM mysql.user ORDER BY User, Host");
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      UserInfo u;
      u.name = cell(rs, i, 0);
      u.host = cell(rs, i, 1);
      u.plugin = cell(rs, i, 2);
      u.privileges = cell(rs, i, 3) == "Y" ? "locked" : "";
      out->push_back(std::move(u));
    }
    return true;
  }

  /// 表空间。MySQL 8.0 起 information_schema.TABLESPACES 已被移除，只剩
  /// INNODB_TABLESPACES（需要 PROCESS 权限）与对所有用户开放的
  /// TABLESPACES_EXTENSIONS（只有名字）。MariaDB 则保留了 TABLESPACES，
  /// 其 InnoDB 明细在 INNODB_SYS_TABLESPACES（同样要 PROCESS）。
  /// 这里逐级降级（前一条失败才走下一级），并在 `source` 标出来源：
  ///   1. INNODB_TABLESPACES（MySQL 8）→ 名称 / 类型 / 大小 / 自动扩展，catalog；
  ///   2. INNODB_SYS_TABLESPACES（MariaDB）→ 名称 / 大小，catalog；
  ///   3. TABLESPACES_EXTENSIONS（MySQL 8.0.21+）→ 只有名字，user_view；
  ///   4. TABLESPACES（MariaDB 用户自建表空间）→ 名称 / 类型 / 自动扩展。
  /// 第 4 步拿到空表且前几步都是权限错误时，说明该用户看不到 InnoDB 表空间，
  /// 返回 false 并说明需要 PROCESS —— 不拿空数组冒充「一个都没有」。
  bool list_tablespaces(std::vector<TablespaceInfo>* out, std::string* err,
                        std::string* source) override {
    out->clear();
    std::string first_err;
    bool saw_permission_error = false;
    auto note_err = [&](const std::string& e) {
      if (first_err.empty()) first_err = e;
      if (e.find("denied") != std::string::npos ||
          e.find("PROCESS") != std::string::npos)
        saw_permission_error = true;
    };
    {
      ResultSet rs = sess_.query(
          "SELECT NAME, IFNULL(SPACE_TYPE,''), "
          "       IFNULL(FILE_SIZE,0), IFNULL(ALLOCATED_SIZE,0), "
          "       IFNULL(AUTOEXTEND_SIZE,0) "
          "  FROM information_schema.INNODB_TABLESPACES ORDER BY NAME");
      if (rs.ok) {
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          TablespaceInfo t;
          t.name = cell(rs, i, 0);
          t.type = cell(rs, i, 1);
          const uint64_t file_size = cell_u64(rs, i, 2);
          const uint64_t allocated = cell_u64(rs, i, 3);
          // FILE_SIZE 是给数据文件留的空间，ALLOCATED_SIZE 是磁盘实际占用；
          // 取较大者作为「总大小」，已用取 ALLOCATED_SIZE。
          t.size_bytes = file_size > allocated ? file_size : allocated;
          t.used_bytes = allocated;
          t.used_known = file_size > 0 || allocated > 0;
          t.autoextend = cell_u64(rs, i, 4) > 0;
          out->push_back(std::move(t));
        }
        if (source) *source = "catalog";
        return true;
      }
      note_err(rs.error);
    }
    {
      // MariaDB 的 InnoDB 明细（MySQL 8 没有这张表，会直接报 1109）
      ResultSet rs = sess_.query(
          "SELECT NAME, IFNULL(FILE_SIZE,0), IFNULL(ALLOCATED_SIZE,0) "
          "  FROM information_schema.INNODB_SYS_TABLESPACES ORDER BY NAME");
      if (rs.ok) {
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          TablespaceInfo t;
          t.name = cell(rs, i, 0);
          const uint64_t file_size = cell_u64(rs, i, 1);
          const uint64_t allocated = cell_u64(rs, i, 2);
          t.size_bytes = file_size > allocated ? file_size : allocated;
          t.used_bytes = allocated;
          t.used_known = file_size > 0 || allocated > 0;
          out->push_back(std::move(t));
        }
        if (source) *source = "catalog";
        return true;
      }
      note_err(rs.error);
    }
    {
      // MySQL 8.0.21+：不要求 PROCESS，但只有名字
      ResultSet rs = sess_.query(
          "SELECT TABLESPACE_NAME FROM information_schema.TABLESPACES_EXTENSIONS "
          " ORDER BY TABLESPACE_NAME");
      if (rs.ok) {
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          TablespaceInfo t;
          t.name = cell(rs, i, 0);
          out->push_back(std::move(t));
        }
        if (source) *source = "user_view";
        return true;
      }
      note_err(rs.error);
    }
    {
      // MariaDB 的用户自建表空间（列名与 MySQL 5.7 的 TABLESPACES 一致）
      ResultSet rs = sess_.query(
          "SELECT TABLESPACE_NAME, IFNULL(TABLESPACE_TYPE,''), "
          "       IFNULL(AUTOEXTEND_SIZE,0) "
          "  FROM information_schema.TABLESPACES ORDER BY TABLESPACE_NAME");
      if (rs.ok && !rs.rows.empty()) {
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          TablespaceInfo t;
          t.name = cell(rs, i, 0);
          t.type = cell(rs, i, 1);
          t.autoextend = cell_u64(rs, i, 2) > 0;
          out->push_back(std::move(t));
        }
        if (source) *source = "catalog";
        return true;
      }
      if (!rs.ok) note_err(rs.error);
    }
    out->clear();
    if (err) {
      *err = saw_permission_error
          ? "当前账号看不到 InnoDB 表空间（INNODB_TABLESPACES / "
            "INNODB_SYS_TABLESPACES 需要 PROCESS 权限），且没有可用的降级视图：" +
                first_err
          : "无法读取表空间列表：" + first_err;
    }
    return false;
  }

  /// 分区。information_schema.PARTITIONS 对非分区表也会回一行（各字段为
  /// NULL），所以按 PARTITION_NAME 是否为空过滤：没有分区就回空列表。
  /// 二级分区按 SUBPARTITION_NAME 展开，每行一条子分区。
  bool list_partitions(const std::string& schema, const std::string& table,
                       std::vector<PartitionInfo>* out, std::string* err,
                       std::string* source) override {
    std::string sql =
        "SELECT PARTITION_NAME, SUBPARTITION_NAME, "
        "       IFNULL(TABLE_ROWS,0), IFNULL(DATA_LENGTH,0) + IFNULL(INDEX_LENGTH,0), "
        "       IFNULL(PARTITION_DESCRIPTION,''), IFNULL(PARTITION_METHOD,''), "
        "       IFNULL(TABLESPACE_NAME,'') "
        "  FROM information_schema.PARTITIONS "
        " WHERE TABLE_SCHEMA = " + quote_literal(schema) +
        "   AND TABLE_NAME = " + quote_literal(table) +
        " ORDER BY PARTITION_ORDINAL_POSITION, SUBPARTITION_ORDINAL_POSITION";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    out->clear();
    const std::string method = rs.rows.empty() ? std::string() : cell(rs, 0, 5);
    for (size_t i = 0; i < rs.rows.size(); ++i) {
      const std::string pname = cell(rs, i, 0);
      const std::string sname = cell(rs, i, 1);
      if (pname.empty() && sname.empty()) continue;  // 非分区表
      PartitionInfo p;
      p.partition = pname.empty() ? sname : pname;
      p.subpartition = pname.empty() ? std::string() : sname;
      p.rows = cell_u64(rs, i, 2);
      p.size_bytes = cell_u64(rs, i, 3);
      p.high_value = cell(rs, i, 4);
      p.method = method;
      p.tablespace = cell(rs, i, 6);
      out->push_back(std::move(p));
    }
    if (source) *source = "catalog";
    return true;
  }

  bool show_create_table(const std::string& schema, const std::string& table,
                         std::string* ddl, std::string* err) override {
    // 先试 TABLE，失败再试 VIEW（MySQL 对视图的 SHOW CREATE TABLE 会报
    // "is not BASE TABLE"）
    {
      std::string sql = "SHOW CREATE TABLE " +
                        quote_ident(schema) + "." + quote_ident(table);
      ResultSet rs = sess_.query(sql);
      if (rs.ok && !rs.rows.empty() && rs.rows[0].size() >= 2) {
        *ddl = cell(rs, 0, 1);
        return true;
      }
    }
    // 视图：SHOW CREATE VIEW
    {
      std::string sql = "SHOW CREATE VIEW " +
                        quote_ident(schema) + "." + quote_ident(table);
      ResultSet rs = sess_.query(sql);
      if (rs.ok && !rs.rows.empty() && rs.rows[0].size() >= 2) {
        *ddl = cell(rs, 0, 1);
        return true;
      }
    }
    if (err) *err = "既不是表也不是视图: " + schema + "." + table;
    return false;
  }

  bool unused_old_show_create(const std::string& schema, const std::string& table,
                         std::string* ddl, std::string* err) {
    std::string sql = "SHOW CREATE TABLE " +
                      quote_ident(schema) + "." + quote_ident(table);
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    if (rs.rows.empty() || rs.rows[0].size() < 2) {
      if (err) *err = "SHOW CREATE TABLE 返回空";
      return false;
    }
    *ddl = cell(rs, 0, 1);
    return true;
  }

  /// MySQL 的大小写规则由列的排序规则决定：information_schema 的
  /// TABLE_NAME / COLUMN_NAME 默认是 *_ci（不区分大小写），所以
  /// case_sensitive=false 直接用 LIKE；true 时在比较式左侧加 BINARY，
  /// 按字节精确比较（与大小写敏感排序规则下的 LIKE 等价，且不受
  /// information_schema 自身 utf8mb3 排序规则的限制）。
  bool search_objects(const std::vector<std::string>& schemas,
                      const SearchOptions& opts,
                      std::vector<SearchHit>* out, bool* truncated,
                      std::string* err) override {
    out->clear();
    if (truncated) *truncated = false;
    const bool want_tables = opts.scope != SearchScope::Columns;
    const bool want_columns = opts.scope != SearchScope::Tables;
    const std::string binary = opts.case_sensitive ? "BINARY " : "";
    const std::string pat = quote_literal(opts.pattern);
    const std::string limit = std::to_string(opts.limit + 1);

    for (const std::string& schema : schemas) {
      const std::string sch = quote_literal(schema);
      if (want_tables) {
        std::string sql =
            "SELECT TABLE_NAME, TABLE_TYPE FROM information_schema.TABLES"
            " WHERE TABLE_SCHEMA = " + sch +
            "   AND " + binary + "TABLE_NAME LIKE " + pat +
            " ORDER BY TABLE_NAME LIMIT " + limit;
        ResultSet rs = sess_.query(sql);
        if (!rs.ok) { if (err) *err = rs.error; return false; }
        for (size_t i = 0; i < rs.rows.size(); ++i) {
          SearchHit h;
          h.schema = schema;
          h.table = cell(rs, i, 0);
          h.kind = cell(rs, i, 1) == "VIEW" ? "view" : "table";
          h.match = h.table;
          out->push_back(std::move(h));
        }
      }
      if (want_columns) {
        // 只搜基表的列：视图列与基表列是同一份定义，纳入会重复命中
        std::string sql =
            "SELECT c.TABLE_NAME, c.COLUMN_NAME"
            "  FROM information_schema.COLUMNS c"
            "  JOIN information_schema.TABLES t"
            "    ON t.TABLE_SCHEMA = c.TABLE_SCHEMA"
            "   AND t.TABLE_NAME = c.TABLE_NAME"
            " WHERE c.TABLE_SCHEMA = " + sch +
            "   AND t.TABLE_TYPE = 'BASE TABLE'"
            "   AND " + binary + "c.COLUMN_NAME LIKE " + pat +
            " ORDER BY c.TABLE_NAME, c.COLUMN_NAME LIMIT " + limit;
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

    std::sort(out->begin(), out->end(), search_hit_less);
    if (out->size() > opts.limit) {
      out->resize(opts.limit);
      if (truncated) *truncated = true;
    }
    return true;
  }

 private:
  DbSession& sess_;
};

}  // namespace

std::unique_ptr<MetadataProvider> make_metadata_provider(DbKind kind,
                                                        DbSession& session) {
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:          // 协议与 information_schema 与 MySQL 一致
      return uvcat::make_unique<MysqlMetadata>(session);
    case DbKind::PostgreSQL:
      return make_pg_metadata_provider(session);
    case DbKind::SQLite:
      return make_sqlite_metadata_provider(session);
    case DbKind::SQLServer:
      return make_mssql_metadata_provider(session);
    case DbKind::Oracle:
      return make_oracle_metadata_provider(session);
    default:
      // PostgreSQL / SQLite / Redis / MongoDB 待实现。
      // 返回 nullptr 时上层应报告「该后端暂不支持元数据浏览」。
      return nullptr;
  }
}

}  // namespace uvcat
