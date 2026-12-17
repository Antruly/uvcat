#include "uvcat/db/row_editor.h"

#include <cctype>
#include <sstream>

namespace uvcat {

bool RowEditor::resolve_locator(const std::string& schema,
                                const std::string& table,
                                std::vector<std::string>* key_columns,
                                std::string* err) {
  key_columns->clear();

  // 1. 优先主键：用列信息里的 key 标记（MySQL 的 PRI / PG 的 pg_constraint）
  //    不同后端的主键索引名不同（MySQL: PRIMARY，PG: <table>_pkey），
  //    所以不能靠名字判。
  std::vector<ColumnInfo> cols;
  if (!meta_.list_columns(schema, table, &cols, err)) return false;
  for (const auto& c : cols) {
    if (c.column_key == "PRI") key_columns->push_back(c.name);
  }
  if (!key_columns->empty()) return true;

  std::vector<IndexInfo> indexes;
  if (!meta_.list_indexes(schema, table, &indexes, err)) return false;

  // 2. 其次唯一索引（跳过包含 NULL 的候选由调用方决定；这里取第一个唯一索引）
  std::string picked;
  for (const auto& ix : indexes) {
    if (ix.unique && ix.name != "PRIMARY") {
      if (picked.empty()) picked = ix.name;
      if (ix.name == picked) key_columns->push_back(ix.column);
    }
  }
  return true;
}

std::string RowEditor::build_where(const RowLocator& where,
                                   std::vector<std::string>* params,
                                   size_t ordinal_start) const {
  if (where.key_columns.size() != where.key_values.size() ||
      where.key_columns.empty()) {
    return {};
  }
  std::ostringstream o;
  for (size_t i = 0; i < where.key_columns.size(); ++i) {
    if (i) o << " AND ";
    o << meta_.quote_ident(where.key_columns[i]) << " = "
      << meta_.placeholder(ordinal_start + params->size());
    params->push_back(where.key_values[i]);
  }
  return o.str();
}

EditResult RowEditor::update_cell(const std::string& schema,
                                  const std::string& table,
                                  const RowLocator& where,
                                  const std::string& column,
                                  const std::string& value,
                                  bool value_is_null, bool force, bool preview) {
  EditResult r;
  if (where.key_columns.empty() && !force) {
    r.error = "该表没有主键或唯一索引；直接更新可能影响多行。"
              "确认要执行请传 force=true。";
    return r;
  }
  if (where.key_columns.size() != where.key_values.size()) {
    r.error = "无主键时仍需提供定位条件（key_columns/key_values）。";
    return r;
  }

  const bool no_where = where.key_columns.empty();
  const size_t set_ordinal = 1;
  std::vector<std::string> params;
  std::string where_sql;
  if (!no_where) {
    where_sql = build_where(where, &params, set_ordinal + 1);
    if (where_sql.empty()) {
      r.error = "定位条件不完整";
      return r;
    }
  }

  std::ostringstream sql;
  // 注意：PG / SQL Server / Oracle 都不支持 UPDATE ... LIMIT；where 已按主键/
  // 唯一索引唯一确定一行，由下面的 affected>1 检查兜底。
  const std::string be = sess_.backend();
  const bool limit_ok = (be == "mysql" || be == "mariadb" || be == "sqlite");
  sql << "UPDATE " << meta_.quote_ident(schema) << "." << meta_.quote_ident(table)
      << " SET " << meta_.quote_ident(column) << " = "
      << (value_is_null ? "NULL" : meta_.placeholder(set_ordinal));
  if (!no_where) sql << " WHERE " << where_sql;
  if (limit_ok && !no_where) sql << " LIMIT 1";

  std::vector<std::string> all;
  if (!value_is_null) all.push_back(value);
  for (const auto& p : params) all.push_back(p);

  r.sql = sql.str();
  r.params = all;
  if (preview) { r.ok = true; return r; }
  ResultSet rs = sess_.query(r.sql, all);
  if (!rs.ok) { r.error = rs.error; return r; }
  r.ok = true;
  r.affected = rs.affected_rows;

  // 双重保险：即使 LIMIT 1 生效，也检查影响行数（force 全表更新时跳过）
  if (!no_where && r.affected > 1) {
    r.ok = false;
    r.error = "更新影响了多行（应为 1），已停止但无法回滚单条语句";
  }
  return r;
}

EditResult RowEditor::delete_row(const std::string& schema,
                                 const std::string& table,
                                 const RowLocator& where, bool force,
                                 bool preview) {
  EditResult r;
  if (where.key_columns.empty() && !force) {
    r.error = "该表没有主键或唯一索引；删除可能影响多行。"
              "确认要执行请传 force=true。";
    return r;
  }
  if (where.key_columns.size() != where.key_values.size()) {
    r.error = "无主键时仍需提供定位条件。";
    return r;
  }

  const bool no_where = where.key_columns.empty();
  std::vector<std::string> params;
  std::string where_sql;
  if (!no_where) {
    where_sql = build_where(where, &params, 1);
    if (where_sql.empty()) { r.error = "定位条件不完整"; return r; }
  }

  const std::string be = sess_.backend();
  const bool limit_ok = (be == "mysql" || be == "mariadb" || be == "sqlite");
  std::ostringstream sql;
  sql << "DELETE FROM " << meta_.quote_ident(schema) << "."
      << meta_.quote_ident(table);
  if (!no_where) sql << " WHERE " << where_sql;
  if (limit_ok && !no_where) sql << " LIMIT 1";
  r.sql = sql.str();
  r.params = params;
  if (preview) { r.ok = true; return r; }

  ResultSet rs = sess_.query(r.sql, params);
  if (!rs.ok) { r.error = rs.error; return r; }
  r.ok = true;
  r.affected = rs.affected_rows;
  return r;
}

EditResult RowEditor::insert_row(const std::string& schema,
                                 const std::string& table,
                                 const std::vector<std::string>& columns,
                                 const std::vector<std::string>& values,
                                 const std::vector<bool>& value_is_null,
                                 bool preview) {
  EditResult r;
  if (columns.empty() || columns.size() != values.size() ||
      columns.size() != value_is_null.size()) {
    r.error = "columns / values / null 标记数量不一致";
    return r;
  }

  // 列名先对着表结构核一遍：不存在的列直接指出列名，不把驱动原文丢给用户。
  // 各后端字典里的列名大小写不同（Oracle 是大写），这里按大小写不敏感
  // 匹配，并统一换成表里的真实列名 —— 否则 Oracle 上把小写列名加引号会
  // 变成另一个不存在的标识符。
  auto lower = [](std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  std::string real_schema = schema;
  std::string real_table = table;
  std::vector<ColumnInfo> table_cols;
  std::string meta_err;
  if (!meta_.list_columns(real_schema, real_table, &table_cols, &meta_err)) {
    r.error = "读取表结构失败：" + meta_err;
    return r;
  }
  // Oracle 的字典按存储形态比较名字（表/列/owner 默认大写），调用方给
  // 小写名时 list_columns 是空结果。空结果在关系库里只可能意味着「没找到
  // 这张表」，所以这里按大小写不敏感重新定位一次 schema 和表名。
  if (table_cols.empty()) {
    std::vector<SchemaInfo> schemas;
    if (meta_.list_schemas(&schemas, &meta_err)) {
      for (const auto& s : schemas) {
        if (lower(s.name) == lower(schema)) { real_schema = s.name; break; }
      }
    }
    std::vector<TableInfo> tables;
    if (meta_.list_tables(real_schema, &tables, &meta_err)) {
      for (const auto& t : tables) {
        if (lower(t.name) == lower(table)) { real_table = t.name; break; }
      }
    }
    if (!meta_.list_columns(real_schema, real_table, &table_cols, &meta_err)) {
      r.error = "读取表结构失败：" + meta_err;
      return r;
    }
    if (table_cols.empty()) {
      r.error = "表不存在：" + table;
      return r;
    }
  }
  std::vector<std::string> actual_cols;
  actual_cols.reserve(columns.size());
  for (const auto& name : columns) {
    const ColumnInfo* hit = nullptr;
    for (const auto& c : table_cols) {
      if (c.name == name) { hit = &c; break; }
    }
    if (!hit) {
      for (const auto& c : table_cols) {
        if (lower(c.name) == lower(name)) { hit = &c; break; }
      }
    }
    if (!hit) {
      r.error = "列不存在：" + name;
      return r;
    }
    actual_cols.push_back(hit->name);
  }

  std::ostringstream sql;
  sql << "INSERT INTO " << meta_.quote_ident(real_schema) << "."
      << meta_.quote_ident(real_table) << " (";
  for (size_t i = 0; i < actual_cols.size(); ++i) {
    if (i) sql << ", ";
    sql << meta_.quote_ident(actual_cols[i]);
  }
  sql << ") VALUES (";
  std::vector<std::string> params;
  for (size_t i = 0; i < actual_cols.size(); ++i) {
    if (i) sql << ", ";
    if (value_is_null[i]) {
      sql << "NULL";
    } else {
      sql << meta_.placeholder(params.size() + 1);
      params.push_back(values[i]);
    }
  }
  sql << ")";
  r.sql = sql.str();
  r.params = params;

  if (preview) { r.ok = true; return r; }

  // 只有调用方没显式给出自增列时，驱动报回的 id 才可信。显式给值时
  // PostgreSQL 的 lastval() 会留在上一次序列取值上（陈旧值），所以直接
  // 不取，返回 null —— 不猜。
  //
  // SQLite 的 metadata 不认识 AUTOINCREMENT / ROWID 别名，PRAGMA 里拿到的
  // default 是 "NULL"（见 verify_sqlite S9），所以 SQLite 单独按「INTEGER
  // 主键且未显式赋值」判定。
  bool auto_generated = false;
  for (const auto& c : table_cols) {
    if (c.column_key != "PRI") continue;
    const std::string extra = lower(c.extra);
    const std::string def = lower(c.column_default);
    const bool is_auto = extra.find("auto_increment") != std::string::npos ||
                         extra == "identity" ||
                         def.find("nextval(") != std::string::npos ||
                         (sess_.backend() == "sqlite" && lower(c.column_type) == "integer");
    if (!is_auto) continue;
    bool provided = false;
    for (const auto& name : actual_cols) if (name == c.name) provided = true;
    auto_generated = !provided;
    break;
  }

  std::string id;
  std::string err;
  if (auto_generated) {
    if (!sess_.insert_and_get_id(r.sql, params, &id, &err)) {
      r.error = err;
      return r;
    }
    if (!id.empty()) { r.has_insert_id = true; r.insert_id = id; }
  } else {
    ResultSet rs = sess_.query(r.sql, params);
    if (!rs.ok) { r.error = rs.error; return r; }
  }
  r.ok = true;
  r.affected = 1;
  return r;
}

}  // namespace uvcat
