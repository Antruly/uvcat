/**
 * Model 逆向 / 正向工程实现 —— 见 include/uvcat/db/model_service.h。
 */
#include "uvcat/db/model_service.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

#include "uvcat/db/alter.h"
#include "uvcat/db/create.h"

namespace uvcat {

namespace {

std::string upper_s(std::string s) {
  for (char& c : s)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

bool ieq(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  return true;
}

std::string normalize_default(const std::string& col_type,
                              const std::string& raw) {
  if (raw.empty()) return raw;
  const std::string up = upper_s(raw);
  const std::string t = upper_s(col_type);
  if (raw[0] == '\'' || raw[0] == '(' ||
      up == "NULL" || up == "TRUE" || up == "FALSE" ||
      up.find("CURRENT_TIMESTAMP") == 0 || up.find("CURRENT_DATE") == 0 ||
      up.find("CURRENT_TIME") == 0 || up == "NOW()" ||
      up.find("NEXTVAL") != std::string::npos ||
      t.find("INT") != std::string::npos ||
      t.find("DECIMAL") != std::string::npos ||
      t.find("NUMERIC") != std::string::npos ||
      t.find("FLOAT") != std::string::npos ||
      t.find("DOUBLE") != std::string::npos ||
      t.find("REAL") != std::string::npos ||
      t.find("BIT") != std::string::npos ||
      t.find("BOOL") != std::string::npos ||
      t.find("NUMBER") != std::string::npos)
    return raw;
  std::string out = "'";
  for (char c : raw) {
    if (c == '\'') out += "''";
    else out.push_back(c);
  }
  out += "'";
  return out;
}

std::string qname(MetadataProvider& meta, const std::string& schema,
                  const std::string& name) {
  if (schema.empty()) return meta.quote_ident(name);
  return meta.quote_ident(schema) + "." + meta.quote_ident(name);
}

}  // namespace

bool model_from_database(MetadataProvider& meta, const std::string& schema,
                         nlohmann::json* model, std::string* err) {
  if (schema.empty()) {
    if (err) *err = "schema 不能为空";
    return false;
  }
  std::vector<TableInfo> tables;
  if (!meta.list_tables(schema, &tables, err)) return false;
  nlohmann::json out;
  out["schema"] = schema;
  out["tables"] = nlohmann::json::array();
  for (const auto& t : tables) {
    if (upper_s(t.type).find("VIEW") != std::string::npos) continue;
    std::vector<ColumnInfo> cols;
    if (!meta.list_columns(schema, t.name, &cols, err)) return false;
    std::vector<IndexInfo> idx_rows;
    if (!meta.list_indexes(schema, t.name, &idx_rows, err)) idx_rows.clear();
    std::vector<ForeignKeyInfo> fk_rows;
    if (!meta.list_foreign_keys(schema, t.name, &fk_rows, err)) fk_rows.clear();

    nlohmann::json tj;
    tj["name"] = t.name;
    tj["schema"] = schema;
    tj["comment"] = t.comment;
    std::vector<std::string> pk;
    nlohmann::json cj = nlohmann::json::array();
    for (const auto& c : cols) {
      nlohmann::json o;
      o["name"] = c.name;
      o["type"] = c.column_type.empty() ? c.data_type : c.column_type;
      o["nullable"] = upper_s(c.is_nullable) == "YES" ||
                      upper_s(c.is_nullable) == "Y";
      if (!c.column_default.empty())
        o["default"] = normalize_default(
            c.column_type.empty() ? c.data_type : c.column_type,
            c.column_default);
      if (!c.comment.empty()) o["comment"] = c.comment;
      if (upper_s(c.extra).find("AUTO_INCREMENT") != std::string::npos ||
          upper_s(c.extra).find("IDENTITY") != std::string::npos)
        o["auto_increment"] = true;
      if (upper_s(c.column_key) == "PRI") {
        o["primary_key"] = true;
        pk.push_back(c.name);
      }
      cj.push_back(std::move(o));
    }
    tj["columns"] = std::move(cj);
    tj["primary_key"] = pk;

    // 索引：按名字聚合，跳过主键/等价于主键的唯一索引
    std::vector<std::string> idx_order;
    std::map<std::string, std::pair<std::vector<std::string>, bool>> idx_map;
    std::set<std::string> fk_name_set;
    for (const auto& fk : fk_rows)
      if (!fk.name.empty()) fk_name_set.insert(upper_s(fk.name));
    for (const auto& ix : idx_rows) {
      if (ix.name.empty()) continue;
      if (ieq(ix.name, "PRIMARY")) continue;
      if (fk_name_set.count(upper_s(ix.name))) continue;
      if (!idx_map.count(ix.name)) idx_order.push_back(ix.name);
      auto& e = idx_map[ix.name];
      if (ix.column.size()) e.first.push_back(ix.column);
      e.second = ix.unique;
    }
    nlohmann::json ij = nlohmann::json::array();
    for (const auto& name : idx_order) {
      const auto& e = idx_map[name];
      bool same_as_pk = e.second && e.first.size() == pk.size();
      if (same_as_pk) {
        for (size_t k = 0; k < pk.size(); ++k)
          if (!ieq(pk[k], e.first[k])) { same_as_pk = false; break; }
      }
      if (same_as_pk) continue;
      nlohmann::json o;
      o["name"] = name;
      o["columns"] = e.first;
      o["unique"] = e.second;
      ij.push_back(std::move(o));
    }
    tj["indexes"] = std::move(ij);

    // 外键：按约束名聚合
    std::vector<std::string> fk_order;
    std::map<std::string, nlohmann::json> fk_map;
    for (const auto& fk : fk_rows) {
      if (fk.name.empty()) continue;
      if (!fk_map.count(fk.name)) {
        fk_order.push_back(fk.name);
        nlohmann::json o;
        o["name"] = fk.name;
        o["columns"] = nlohmann::json::array();
        o["ref_schema"] = fk.ref_schema;
        o["ref_table"] = fk.ref_table;
        o["ref_columns"] = nlohmann::json::array();
        if (!fk.on_update.empty()) o["on_update"] = fk.on_update;
        if (!fk.on_delete.empty()) o["on_delete"] = fk.on_delete;
        fk_map[fk.name] = o;
      }
      auto& o = fk_map[fk.name];
      o["columns"].push_back(fk.column);
      o["ref_columns"].push_back(fk.ref_column);
    }
    nlohmann::json fj = nlohmann::json::array();
    for (const auto& name : fk_order) fj.push_back(fk_map[name]);
    tj["foreign_keys"] = std::move(fj);
    out["tables"].push_back(std::move(tj));
  }
  *model = std::move(out);
  return true;
}

ModelForwardResult model_to_ddl(DbSession& sess, MetadataProvider& meta,
                                const nlohmann::json& model,
                                const std::string& schema, bool apply) {
  ModelForwardResult res;
  auto fail = [&res](const std::string& code, const std::string& msg) {
    res.ok = false;
    res.code = code;
    res.error = msg;
    return res;
  };
  ObjectCreator::Dialect dialect;
  const std::string be = sess.backend();
  if (be == "mysql" || be == "mariadb")
    dialect = ObjectCreator::Dialect::MySQL;
  else if (be == "postgres")
    dialect = ObjectCreator::Dialect::PostgreSQL;
  else if (be == "sqlserver")
    dialect = ObjectCreator::Dialect::SQLServer;
  else if (be == "oracle")
    dialect = ObjectCreator::Dialect::Oracle;
  else {
    res.unsupported = true;
    return fail("unsupported", "正向 DDL 不支持该后端: " + be);
  }
  if (!model.is_object() || !model.contains("tables") ||
      !model["tables"].is_array())
    return fail("invalid_model", "model 缺少 tables 数组");
  ObjectCreator oc(sess, dialect);
  for (const auto& tj : model["tables"]) {
    if (!tj.is_object()) return fail("invalid_model", "tables 的项必须是对象");
    auto nt = tj.find("name");
    if (nt == tj.end() || !nt->is_string() || nt->get<std::string>().empty())
      return fail("invalid_model", "model 表缺少 name");
    CreateTableRequest req;
    req.schema = schema.empty() ? nt->get<std::string>() : schema;
    auto sit = tj.find("schema");
    if (sit != tj.end() && sit->is_string() && !sit->get<std::string>().empty())
      req.schema = sit->get<std::string>();
    req.name = nt->get<std::string>();
    std::set<std::string> pk_set;
    auto pkit = tj.find("primary_key");
    if (pkit != tj.end() && pkit->is_array()) {
      for (const auto& x : *pkit)
        if (x.is_string()) {
          req.primary_key.push_back(x.get<std::string>());
          pk_set.insert(upper_s(x.get<std::string>()));
        }
    }
    auto cit = tj.find("columns");
    if (cit == tj.end() || !cit->is_array() || cit->empty())
      return fail("invalid_model", "表 " + req.name + " 缺少 columns");
    for (const auto& cj : *cit) {
      if (!cj.is_object()) return fail("invalid_model", "columns 的项必须是对象");
      CreateTableColumn c;
      auto cn = cj.find("name");
      auto ct = cj.find("type");
      if (cn == cj.end() || !cn->is_string() || ct == cj.end() || !ct->is_string())
        return fail("invalid_model", "表 " + req.name + " 的列缺少 name/type");
      c.name = cn->get<std::string>();
      c.type = ct->get<std::string>();
      auto nullit = cj.find("nullable");
      if (nullit != cj.end() && nullit->is_boolean())
        c.not_null = !nullit->get<bool>();
      auto autoit = cj.find("auto_increment");
      if (autoit != cj.end() && autoit->is_boolean())
        c.auto_increment = autoit->get<bool>();
      auto defit = cj.find("default");
      if (defit != cj.end()) {
        if (defit->is_string()) c.default_value = defit->get<std::string>();
        else if (defit->is_number() || defit->is_boolean())
          c.default_value = defit->dump();
      }
      auto comit = cj.find("comment");
      if (comit != cj.end() && comit->is_string())
        c.comment = comit->get<std::string>();
      c.primary_key = pk_set.count(upper_s(c.name)) != 0;
      req.columns.push_back(std::move(c));
    }
    auto tcit = tj.find("comment");
    if (tcit != tj.end() && tcit->is_string())
      req.comment = tcit->get<std::string>();
    const std::string table_sql = ObjectCreator::build_create_table(req, dialect);
    res.sql.push_back(table_sql);
    if (apply) {
      CreateResult cr = oc.create_table(req);
      if (!cr.ok) return fail("failed", "创建表 " + req.name + " 失败: " + cr.error);
    }
    // 索引
    auto iit = tj.find("indexes");
    if (iit != tj.end() && iit->is_array()) {
      for (const auto& ij : *iit) {
        if (!ij.is_object()) continue;
        std::string name;
        auto in = ij.find("name");
        if (in != ij.end() && in->is_string()) name = in->get<std::string>();
        if (name.empty()) return fail("invalid_model", "索引缺少 name");
        std::vector<std::string> cols;
        auto ic = ij.find("columns");
        if (ic != ij.end() && ic->is_array())
          for (const auto& x : *ic)
            if (x.is_string()) cols.push_back(x.get<std::string>());
        if (cols.empty()) return fail("invalid_model", "索引 " + name + " 缺少 columns");
        bool unique = false;
        auto iu = ij.find("unique");
        if (iu != ij.end() && iu->is_boolean()) unique = iu->get<bool>();
        std::string sql = "CREATE ";
        if (unique) sql += "UNIQUE ";
        sql += "INDEX " + meta.quote_ident(name) + " ON " +
               qname(meta, req.schema, req.name) + " (";
        for (size_t i = 0; i < cols.size(); ++i) {
          if (i) sql += ", ";
          sql += meta.quote_ident(cols[i]);
        }
        sql += ")";
        res.sql.push_back(sql);
        if (apply) {
          ResultSet rs = sess.query(sql);
          if (!rs.ok)
            return fail("failed", "创建索引 " + name + " 失败: " + rs.error);
        }
      }
    }
    // 外键
    auto fit = tj.find("foreign_keys");
    if (fit != tj.end() && fit->is_array()) {
      for (const auto& fj : *fit) {
        if (!fj.is_object()) continue;
        std::string name;
        auto fn = fj.find("name");
        if (fn != fj.end() && fn->is_string()) name = fn->get<std::string>();
        if (name.empty()) return fail("invalid_model", "外键缺少 name");
        std::vector<std::string> cols, ref_cols;
        auto fc = fj.find("columns");
        if (fc != fj.end() && fc->is_array())
          for (const auto& x : *fc)
            if (x.is_string()) cols.push_back(x.get<std::string>());
        auto frc = fj.find("ref_columns");
        if (frc != fj.end() && frc->is_array())
          for (const auto& x : *frc)
            if (x.is_string()) ref_cols.push_back(x.get<std::string>());
        std::string ref_schema = req.schema;
        auto frs = fj.find("ref_schema");
        if (frs != fj.end() && frs->is_string() && !frs->get<std::string>().empty())
          ref_schema = frs->get<std::string>();
        std::string ref_table;
        auto frt = fj.find("ref_table");
        if (frt != fj.end() && frt->is_string()) ref_table = frt->get<std::string>();
        if (cols.empty() || ref_cols.empty() || ref_table.empty())
          return fail("invalid_model", "外键 " + name + " 定义不完整");
        std::string sql = "ALTER TABLE " + qname(meta, req.schema, req.name) +
                          " ADD CONSTRAINT " + meta.quote_ident(name) +
                          " FOREIGN KEY (";
        for (size_t i = 0; i < cols.size(); ++i) {
          if (i) sql += ", ";
          sql += meta.quote_ident(cols[i]);
        }
        sql += ") REFERENCES " + qname(meta, ref_schema, ref_table) + " (";
        for (size_t i = 0; i < ref_cols.size(); ++i) {
          if (i) sql += ", ";
          sql += meta.quote_ident(ref_cols[i]);
        }
        sql += ")";
        auto fou = fj.find("on_update");
        if (fou != fj.end() && fou->is_string() && !fou->get<std::string>().empty())
          sql += " ON UPDATE " + upper_s(fou->get<std::string>());
        auto fod = fj.find("on_delete");
        if (fod != fj.end() && fod->is_string() && !fod->get<std::string>().empty())
          sql += " ON DELETE " + upper_s(fod->get<std::string>());
        res.sql.push_back(sql);
        if (apply) {
          ResultSet rs = sess.query(sql);
          if (!rs.ok)
            return fail("failed", "创建外键 " + name + " 失败: " + rs.error);
        }
      }
    }
  }
  res.ok = true;
  return res;
}

}  // namespace uvcat
