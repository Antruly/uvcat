#include "uvcat/db/mask_runtime.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>

#include "uvcat/db/pseudonymize.h"

namespace uvcat {
namespace {
using json = nlohmann::json;

std::string lower_ascii(std::string s) {
  for (size_t i = 0; i < s.size(); ++i)
    if (s[i] >= 'A' && s[i] <= 'Z') s[i] = static_cast<char>(s[i] - 'A' + 'a');
  return s;
}
std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}
bool contains_ci(const std::string& hay, const std::string& needle) {
  if (needle.empty()) return false;
  return lower_ascii(hay).find(lower_ascii(needle)) != std::string::npos;
}
std::string guess_keyword_category(const std::string& kw) {
  const std::string k = lower_ascii(kw);
  auto has = [&](const char* s) { return k.find(s) != std::string::npos; };
  if (has("身份证") || has("身份证明") || has("证件号") || has("idcard") ||
      has("sfz") || has("id_no"))
    return "idcard";
  if (has("手机") || has("电话") || has("联系方式") || has("phone") ||
      has("mobile") || has("tel"))
    return "phone";
  if (has("邮箱") || has("email") || has("mail")) return "email";
  if (has("地址") || has("住址") || has("address") || has("addr")) return "address";
  if (has("号牌") || has("车牌") || has("plate")) return "plate";
  if (has("车架") || has("vin")) return "vin";
  if (has("发动机") || has("engine")) return "engine";
  if (has("密码") || has("口令") || has("password") || has("passwd") || has("pwd"))
    return "secret";
  if (has("mac")) return "mac";
  if (has("ip")) return "ip";
  if (has("流水号") || has("工号") || has("编号") || has("代码") || has("序号") ||
      has("serial") || has("code"))
    return "code";
  if (has("金额") || has("工资") || has("薪资") || has("收入") || has("余额") ||
      has("年龄") || has("amount") || has("salary") || has("income") ||
      has("balance") || has("age"))
    return "number";
  if (has("出生") || has("生日") || has("有效期") || has("到期") || has("过期") ||
      has("birth") || has("expire"))
    return "date";
  if (has("姓名") || has("名字") || has("车主") || has("所有人") || has("联系人") ||
      has("操作人") || has("人员") || has("name"))
    return "name";
  return "text";
}
bool matches_any(const std::string& text, const std::vector<std::string>& kws) {
  for (size_t i = 0; i < kws.size(); ++i)
    if (contains_ci(text, kws[i])) return true;
  return false;
}
bool is_pk_col(const ColumnInfo& c) {
  const std::string k = lower_ascii(c.column_key);
  return k == "pri" || k == "primary" || k == "pk";
}
std::string category_for_data_class(const std::string& cls) {
  if (cls == "number") return "number";
  if (cls == "date") return "date";
  return "text";
}
}  // namespace

std::string mask_data_class(const ColumnInfo& col) {
  std::string t = lower_ascii(col.data_type.empty() ? col.column_type : col.data_type);
  const size_t lp = t.find('(');
  if (lp != std::string::npos) t = t.substr(0, lp);
  // trim
  t = trim(t);
  if (t.find("date") != std::string::npos || t.find("time") != std::string::npos)
    return "date";
  if (t == "year") return "number";
  if (t == "bit" || t == "bool" || t == "boolean") return "other";
  if (t == "tinyint" || t == "smallint" || t == "mediumint" || t == "int" ||
      t == "integer" || t == "bigint" || t == "decimal" || t == "numeric" ||
      t == "float" || t == "double" || t == "real" || t == "number" ||
      t == "money" || t == "smallmoney")
    return "number";
  if (t.find("int") != std::string::npos || t.find("dec") != std::string::npos ||
      t.find("num") != std::string::npos || t.find("float") != std::string::npos ||
      t.find("double") != std::string::npos || t.find("real") != std::string::npos)
    return "number";
  if (t.find("blob") != std::string::npos || t.find("binary") != std::string::npos ||
      t.find("bytea") != std::string::npos || t.find("image") != std::string::npos)
    return "binary";
  if (t.find("char") != std::string::npos || t.find("text") != std::string::npos ||
      t.find("clob") != std::string::npos || t.find("json") != std::string::npos ||
      t.find("enum") != std::string::npos || t.find("set") != std::string::npos ||
      t == "uuid" || t == "xml")
    return "string";
  return "other";
}

// ---------------- 模板规范化 ----------------
bool normalize_mask_template(const nlohmann::json& in, nlohmann::json* out,
                             std::string* err) {
  if (!in.is_object()) { if (err) *err = "模板必须是 JSON 对象"; return false; }
  json o = json::object();
  std::string tname, desc, conn_id, conn_name, schema, salt;
  auto str_of = [&](const char* key, std::string* dst) -> bool {
    auto it = in.find(key);
    if (it == in.end()) return true;
    if (!it->is_string()) {
      if (err) *err = std::string(key) + " 必须是字符串";
      return false;
    }
    *dst = it->get<std::string>();
    return true;
  };
  if (!str_of("name", &tname) || !str_of("description", &desc) ||
      !str_of("connection_id", &conn_id) || !str_of("connection_name", &conn_name) ||
      !str_of("schema", &schema) || !str_of("salt", &salt))
    return false;
  o["description"] = desc;
  o["connection_id"] = conn_id;
  o["connection_name"] = conn_name;
  o["schema"] = schema;
  o["salt"] = salt;
  if (!tname.empty()) o["name"] = tname;

  // global_keywords: 字符串或 {keyword, category}
  json kws = json::array();
  auto kit = in.find("global_keywords");
  if (kit != in.end()) {
    if (!kit->is_array()) {
      if (err) *err = "global_keywords 必须是数组";
      return false;
    }
    for (size_t i = 0; i < kit->size(); ++i) {
      const json& item = (*kit)[i];
      std::string kw, cat;
      if (item.is_string()) {
        kw = trim(item.get<std::string>());
        if (kw.empty()) { if (err) *err = "global_keywords 含空关键词"; return false; }
        cat = guess_keyword_category(kw);
      } else if (item.is_object()) {
        auto ki = item.find("keyword");
        if (ki == item.end() || !ki->is_string())
          { if (err) *err = "global_keywords 元素缺少 keyword"; return false; }
        kw = trim(ki->get<std::string>());
        if (kw.empty()) { if (err) *err = "global_keywords 含空关键词"; return false; }
        auto ci = item.find("category");
        if (ci != item.end()) {
          if (!ci->is_string()) { if (err) *err = "keyword.category 必须是字符串"; return false; }
          cat = ci->get<std::string>();
        }
        if (cat.empty()) cat = guess_keyword_category(kw);
      } else {
        if (err) *err = "global_keywords 元素必须是字符串或对象";
        return false;
      }
      if (!pseudonymize_category_valid(cat)) {
        if (err) *err = "未知 keyword category: " + cat;
        return false;
      }
      json k = json::object();
      k["keyword"] = kw;
      k["category"] = cat;
      kws.push_back(std::move(k));
    }
  }
  o["global_keywords"] = std::move(kws);

  // 解析 rules（或从 tables[].columns 派生）
  std::map<std::string, json> rule_map;
  auto add_rule = [&](const json& item, const std::string& def_table,
                      const std::string& def_schema) -> bool {
    if (!item.is_object()) { if (err) *err = "rule 必须是对象"; return false; }
    std::string col, table = def_table, sch = schema.empty() ? def_schema : schema;
    auto ci = item.find("column");
    if (ci == item.end()) ci = item.find("name");
    if (ci == item.end() || !ci->is_string() || trim(ci->get<std::string>()).empty()) {
      if (err) *err = "rule 缺少 column";
      return false;
    }
    col = trim(ci->get<std::string>());
    auto ti = item.find("table");
    if (ti != item.end() && ti->is_string()) table = trim(ti->get<std::string>());
    auto si = item.find("schema");
    if (si != item.end() && si->is_string() && !si->get<std::string>().empty())
      sch = trim(si->get<std::string>());
    std::string cat, tech = "pseudonymize", dclass, dtype, source, comment;
    auto cati = item.find("category");
    if (cati != item.end() && cati->is_string()) cat = cati->get<std::string>();
    auto tchi = item.find("technique");
    if (tchi != item.end() && tchi->is_string() && !tchi->get<std::string>().empty())
      tech = tchi->get<std::string>();
    auto dci = item.find("data_class");
    if (dci != item.end() && dci->is_string()) dclass = dci->get<std::string>();
    auto dti = item.find("data_type");
    if (dti != item.end() && dti->is_string()) dtype = dti->get<std::string>();
    auto sci = item.find("source");
    if (sci != item.end() && sci->is_string()) source = sci->get<std::string>();
    auto cmi = item.find("comment");
    if (cmi != item.end() && cmi->is_string()) comment = cmi->get<std::string>();
    if (cat.empty()) cat = category_for_data_class(dclass);
    if (!pseudonymize_category_valid(cat)) {
      if (err) *err = "rule category 非法: " + cat;
      return false;
    }
    if (tech != "pseudonymize" && tech != "nulling") {
      if (err) *err = "rule technique 只支持 pseudonymize / nulling";
      return false;
    }
    bool enabled = true;
    auto ei = item.find("enabled");
    if (ei != item.end()) {
      if (!ei->is_boolean()) { if (err) *err = "rule.enabled 必须是布尔值"; return false; }
      enabled = ei->get<bool>();
    }
    json r = json::object();
    r["schema"] = sch;
    r["table"] = table;
    r["column"] = col;
    r["category"] = cat;
    r["technique"] = tech;
    r["enabled"] = enabled;
    r["data_class"] = dclass;
    r["data_type"] = dtype;
    r["source"] = source;
    r["comment"] = comment;
    std::string key = lower_ascii(sch) + "\x1f" + lower_ascii(table) + "\x1f" + lower_ascii(col);
    rule_map[key] = r;
    return true;
  };

  auto rit = in.find("rules");
  if (rit != in.end()) {
    if (!rit->is_array()) { if (err) *err = "rules 必须是数组"; return false; }
    for (size_t i = 0; i < rit->size(); ++i)
      if (!add_rule((*rit)[i], "", schema)) return false;
  } else {
    auto tit = in.find("tables");
    if (tit != in.end() && tit->is_array()) {
      for (size_t i = 0; i < tit->size(); ++i) {
        const json& t = (*tit)[i];
        if (!t.is_object()) continue;
        auto tn = t.find("table");
        if (tn == t.end() || !tn->is_string()) continue;
        const std::string tname_ = tn->get<std::string>();
        auto cit = t.find("columns");
        if (cit == t.end() || !cit->is_array()) continue;
        for (size_t k = 0; k < cit->size(); ++k) {
          const json& c = (*cit)[k];
          if (c.is_string()) {
            json r = json::object();
            r["column"] = c.get<std::string>();
            if (!add_rule(r, tname_, schema)) return false;
          } else if (c.is_object()) {
            // 只有 sensitive=true 或带 category 的列才生成规则
            bool has_cat = c.contains("category") && c["category"].is_string() &&
                           !c["category"].get<std::string>().empty();
            bool sens = !c.contains("sensitive") ||
                        (c["sensitive"].is_boolean() && c["sensitive"].get<bool>());
            if (!has_cat && !sens) continue;
            if (!add_rule(c, tname_, schema)) return false;
          }
        }
      }
    }
  }
  json rules = json::array();
  for (std::map<std::string, json>::iterator it = rule_map.begin();
       it != rule_map.end(); ++it)
    rules.push_back(it->second);
  o["rules"] = std::move(rules);

  // 保留/规范化 tables（每个表对应的模板条目）
  json tables_out = json::array();
  std::set<std::string> seen_tables;
  auto add_table = [&](const json& t) -> bool {
    if (!t.is_object()) return true;
    auto tn = t.find("table");
    if (tn == t.end() || !tn->is_string() || trim(tn->get<std::string>()).empty())
      return true;
    json to = json::object();
    to["table"] = trim(tn->get<std::string>());
    auto tsch = t.find("schema");
    to["schema"] = (tsch != t.end() && tsch->is_string()) ? tsch->get<std::string>() : schema;
    auto rks = t.find("record_columns");
    json rc = json::array();
    if (rks != t.end() && rks->is_array()) {
      for (size_t i = 0; i < rks->size(); ++i)
        if ((*rks)[i].is_string()) rc.push_back((*rks)[i].get<std::string>());
    }
    to["record_columns"] = std::move(rc);
    auto rei = t.find("rows_estimate");
    if (rei != t.end() && rei->is_number()) to["rows_estimate"] = *rei;
    auto sensi = t.find("sensitive");
    if (sensi != t.end() && sensi->is_boolean()) to["sensitive"] = *sensi;
    json cols = json::array();
    auto cit = t.find("columns");
    if (cit != t.end() && cit->is_array()) {
      for (size_t i = 0; i < cit->size(); ++i) {
        const json& c = (*cit)[i];
        if (!c.is_object()) continue;
        json co = json::object();
        auto cni = c.find("name");
        if (cni == c.end() || !cni->is_string()) continue;
        co["name"] = cni->get<std::string>();
        for (const char* k : {"type", "comment", "data_class", "category",
                              "technique", "source"}) {
          auto it = c.find(k);
          if (it != c.end() && it->is_string()) co[k] = *it;
        }
        auto sc = c.find("sensitive");
        if (sc != c.end() && sc->is_boolean()) co["sensitive"] = *sc;
        auto ec = c.find("enabled");
        if (ec != c.end() && ec->is_boolean()) co["enabled"] = *ec;
        cols.push_back(std::move(co));
      }
    }
    to["columns"] = std::move(cols);
    seen_tables.insert(lower_ascii(to["table"].get<std::string>()));
    tables_out.push_back(std::move(to));
    return true;
  };
  auto tit2 = in.find("tables");
  if (tit2 != in.end() && tit2->is_array()) {
    for (size_t i = 0; i < tit2->size(); ++i) add_table((*tit2)[i]);
  }
  // 若 tables 为空，从 rules 派生最小表条目（record_columns 留空）
  if (tables_out.empty()) {
    std::set<std::string> seen;
    for (size_t i = 0; i < rules.size(); ++i) {
      const json& r = rules[i];
      const std::string tb = r.value("table", "");
      if (tb.empty()) continue;
      if (!seen.insert(tb).second) continue;
      json to = json::object();
      to["table"] = tb;
      to["schema"] = r.value("schema", "");
      to["record_columns"] = json::array();
      to["columns"] = json::array();
      tables_out.push_back(std::move(to));
    }
  }
  o["tables"] = std::move(tables_out);
  if (out) *out = std::move(o);
  return true;
}

// ---------------- 扫描生成模板 ----------------
nlohmann::json scan_mask_template(DbKind kind, DbSession& sess,
                                  MetadataProvider& meta,
                                  const std::string& schema,
                                  const nlohmann::json& global_keywords_in,
                                  const std::vector<std::string>& tables_filter,
                                  const std::string& connection_id,
                                  const std::string& connection_name,
                                  std::string* err) {
  (void)kind;
  (void)sess;
  // 规范化关键词
  json kwin = json::object();
  kwin["global_keywords"] = global_keywords_in.is_array() ? global_keywords_in : json::array();
  json norm;
  if (!normalize_mask_template(kwin, &norm, err)) return json::object();
  const json kws = norm["global_keywords"];
  std::vector<std::pair<std::string, std::string>> keyword_list;
  for (size_t i = 0; i < kws.size(); ++i)
    keyword_list.push_back(std::make_pair(kws[i]["keyword"].get<std::string>(),
                                          kws[i]["category"].get<std::string>()));

  static const std::vector<std::string> kNumberSensitive = {
      "salary", "income", "wage", "bonus", "balance", "amount", "payment",
      "credit", "age", "weight", "金额", "工资", "薪资", "薪酬", "收入", "奖金",
      "余额", "年龄", "体重", "费用"};
  static const std::vector<std::string> kDateSensitive = {
      "birth", "birthday", "dob", "expire", "expiry", "valid_until", "有效期",
      "到期", "过期", "出生", "生日", "发证日期", "证件日期"};
  static const std::vector<std::string> kStringSensitive = {
      "身份证", "身份证明", "证件号", "手机", "电话", "联系方式", "邮箱", "地址",
      "住址", "号牌", "车牌", "车架", "发动机", "密码", "口令", "流水号", "姓名",
      "名字", "车主", "所有人", "联系人"};
  static const std::vector<std::string> kStringSemantic = {
      "idcard", "phone", "mobile", "email", "address", "plate", "vin", "engine",
      "password", "secret", "name", "owner"};

  std::vector<TableInfo> tables;
  if (!meta.list_tables(schema, &tables, err)) return json::object();
  std::map<std::string, TableInfo> byname;
  for (size_t i = 0; i < tables.size(); ++i) byname[tables[i].name] = tables[i];
  std::vector<std::string> selected;
  if (!tables_filter.empty()) {
    for (size_t i = 0; i < tables_filter.size(); ++i) {
      if (!byname.count(tables_filter[i])) {
        if (err) *err = "表不存在: " + tables_filter[i];
        return json::object();
      }
      selected.push_back(tables_filter[i]);
    }
  } else {
    for (size_t i = 0; i < tables.size(); ++i) {
      const std::string typ = lower_ascii(tables[i].type);
      if (typ.find("view") != std::string::npos) continue;
      selected.push_back(tables[i].name);
    }
  }
  std::sort(selected.begin(), selected.end());

  json out_tables = json::array();
  json out_rules = json::array();
  size_t tables_matched = 0, columns_matched = 0;
  for (size_t ti = 0; ti < selected.size(); ++ti) {
    const std::string& tname = selected[ti];
    std::vector<ColumnInfo> cols;
    std::string cerr;
    if (!meta.list_columns(schema, tname, &cols, &cerr)) {
      if (err) *err = "读取列失败(" + tname + "): " + cerr;
      return json::object();
    }
    // 默认自动规则（只会命中字符串/常规敏感列）
    std::map<std::string, std::string> auto_cat;
    std::vector<MaskColumnOptions> auto_rules = infer_mask_columns(tname, cols, "");
    for (size_t i = 0; i < auto_rules.size(); ++i)
      auto_cat[lower_ascii(auto_rules[i].name)] = auto_rules[i].category;

    json table_cols = json::array();
    json table_rules = json::array();
    json record_cols = json::array();
    bool table_sens = false;
    for (size_t ci = 0; ci < cols.size(); ++ci) {
      const ColumnInfo& c = cols[ci];
      const std::string cls = mask_data_class(c);
      if (is_pk_col(c)) record_cols.push_back(c.name);
      const std::string lname = lower_ascii(c.name);
      const std::string text = c.name + " " + c.comment + " " + tname;
      std::string category, source;
      if (cls != "binary") {
        // 1) 用户全局关键词优先
        for (size_t k = 0; k < keyword_list.size(); ++k) {
          if (contains_ci(text, keyword_list[k].first)) {
            if (cls == "number") category = "number";
            else if (cls == "date") category = "date";
            else category = keyword_list[k].second;
            source = "keyword:" + keyword_list[k].first;
            break;
          }
        }
        // 2) 自动推断（字符串类）
        if (category.empty()) {
          auto it = auto_cat.find(lname);
          if (it != auto_cat.end()) {
            category = it->second;
            source = "auto";
          }
        }
        // 3) 按数据类型的内置敏感关键词
        if (category.empty() && cls == "number" &&
            (matches_any(lname, kNumberSensitive) || matches_any(c.comment, kNumberSensitive))) {
          category = "number";
          source = "type:number";
        }
        if (category.empty() && cls == "date" &&
            (matches_any(lname, kDateSensitive) || matches_any(c.comment, kDateSensitive))) {
          category = "date";
          source = "type:date";
        }
        if (category.empty() && cls == "string" &&
            (matches_any(lname, kStringSensitive) || matches_any(c.comment, kStringSensitive) ||
             matches_any(lname, kStringSemantic))) {
          category = guess_keyword_category(text);
          source = "type:string";
        }
        if (category.empty() && cls == "string" &&
            (contains_ci(c.comment, "身份证") || contains_ci(c.comment, "姓名") ||
             contains_ci(c.comment, "手机") || contains_ci(c.comment, "地址"))) {
          category = guess_keyword_category(c.comment);
          source = "comment";
        }
      }
      const bool sensitive = !category.empty();
      if (sensitive) {
        table_sens = true;
        ++columns_matched;
      }
      json co = json::object();
      co["name"] = c.name;
      co["type"] = c.data_type.empty() ? c.column_type : c.data_type;
      co["data_type"] = c.column_type.empty() ? c.data_type : c.column_type;
      co["comment"] = c.comment;
      co["data_class"] = cls;
      co["sensitive"] = sensitive;
      if (sensitive) {
        co["category"] = category;
        co["technique"] = "pseudonymize";
        co["source"] = source;
        co["enabled"] = true;
        json r = json::object();
        r["schema"] = schema;
        r["table"] = tname;
        r["column"] = c.name;
        r["category"] = category;
        r["technique"] = "pseudonymize";
        r["enabled"] = true;
        r["data_class"] = cls;
        r["data_type"] = co["type"];
        r["source"] = source;
        r["comment"] = c.comment;
        table_rules.push_back(r);
        out_rules.push_back(std::move(r));
      } else {
        co["enabled"] = false;
      }
      table_cols.push_back(std::move(co));
    }
    if (table_sens) ++tables_matched;
    json to = json::object();
    to["table"] = tname;
    to["schema"] = schema;
    to["rows_estimate"] = byname[tname].rows_estimate;
    to["record_columns"] = record_cols;
    to["sensitive"] = table_sens;
    to["columns"] = table_cols;
    out_tables.push_back(std::move(to));
  }

  json out = json::object();
  out["name"] = "";
  out["description"] = "";
  out["connection_id"] = connection_id;
  out["connection_name"] = connection_name;
  out["schema"] = schema;
  out["global_keywords"] = kws;
  out["rules"] = std::move(out_rules);
  out["tables"] = std::move(out_tables);
  out["salt"] = "";
  out["tables_scanned"] = selected.size();
  out["tables_matched"] = tables_matched;
  out["columns_matched"] = columns_matched;
  return out;
}

// ---------------- MaskRuntime ----------------
MaskRuntime::MaskRuntime() {}
MaskRuntime::~MaskRuntime() {}

std::vector<std::string> MaskRuntime::extract_tables(const std::string& sql) {
  std::vector<std::string> out;
  std::set<std::string> seen;
  // 简单词法：按标识符/引号切词，遇到 FROM/JOIN/UPDATE/INTO 后的标识符取表名
  std::vector<std::string> toks;
  size_t i = 0;
  while (i < sql.size()) {
    const unsigned char c = static_cast<unsigned char>(sql[i]);
    if (std::isspace(c)) { ++i; continue; }
    if (c == '\'' || c == '"' || c == '`' || c == '[') {
      const char close = (c == '[') ? ']' : static_cast<char>(c);
      size_t j = i + 1;
      std::string val;
      while (j < sql.size()) {
        if (sql[j] == close) {
          if (j + 1 < sql.size() && sql[j + 1] == close && close != ']') {
            val.push_back(close); j += 2; continue;
          }
          break;
        }
        val.push_back(sql[j]);
        ++j;
      }
      toks.push_back(val);
      i = j + 1;
      continue;
    }
    if (std::isalnum(c) || c == '_' || c == '$' || c >= 0x80) {
      size_t j = i;
      std::string val;
      while (j < sql.size()) {
        const unsigned char d = static_cast<unsigned char>(sql[j]);
        if (!(std::isalnum(d) || d == '_' || d == '$' || d >= 0x80)) break;
        val.push_back(sql[j]);
        ++j;
      }
      toks.push_back(val);
      i = j;
      continue;
    }
    if (c == ';' || c == ',' || c == '.') toks.push_back(std::string(1, static_cast<char>(c)));
    ++i;
  }
  static const std::set<std::string> triggers = {"from", "join", "update", "into"};
  for (size_t k = 0; k + 1 < toks.size(); ++k) {
    const std::string low = lower_ascii(toks[k]);
    if (!triggers.count(low)) continue;
    // 跳过紧跟的 SELECT / ONLY 等词
    size_t j = k + 1;
    while (j < toks.size() &&
           (toks[j] == "," || toks[j] == ";"))
      ++j;
    if (j >= toks.size()) continue;
    std::string t = toks[j];
    // schema.table（分词后是 schema . table 三个 token）
    if (j + 2 < toks.size() && toks[j + 1] == ".") {
      t = toks[j + 2];
    } else {
      const size_t dot = t.rfind('.');
      if (dot != std::string::npos) t = t.substr(dot + 1);
    }
    t = lower_ascii(trim(t));
    if (t.empty() || t == "select" || t == "only" || t == "dual") continue;
    if (seen.insert(t).second) out.push_back(t);
  }
  return out;
}

bool MaskRuntime::load(const nlohmann::json& spec, std::string* err) {
  rules_.clear();
  salt_.clear();
  nlohmann::json norm;
  if (!normalize_mask_template(spec, &norm, err)) return false;
  salt_ = norm.value("salt", "");
  const json& rules = norm["rules"];
  if (!rules.is_array()) return true;
  for (size_t i = 0; i < rules.size(); ++i) {
    const json& r = rules[i];
    Rule rr;
    rr.schema = lower_ascii(r.value("schema", ""));
    rr.table = lower_ascii(r.value("table", ""));
    rr.column = lower_ascii(r.value("column", ""));
    rr.category = r.value("category", "");
    rr.technique = r.value("technique", "pseudonymize");
    rr.data_class = r.value("data_class", "");
    rr.enabled = r.value("enabled", true);
    if (!rr.enabled || rr.column.empty()) continue;
    if (!pseudonymize_category_valid(rr.category)) continue;
    rules_.push_back(std::move(rr));
  }
  return true;
}

std::string MaskRuntime::find_category(const std::string& schema,
                                       const std::vector<std::string>& tables,
                                       const std::string& column) const {
  const std::string lcol = lower_ascii(column);
  const std::string lsch = lower_ascii(schema);
  std::set<std::string> tset;
  for (size_t i = 0; i < tables.size(); ++i) tset.insert(lower_ascii(tables[i]));
  const Rule* best = nullptr;
  int best_score = -1;
  for (size_t i = 0; i < rules_.size(); ++i) {
    const Rule& r = rules_[i];
    if (!r.enabled) continue;
    if (!(r.column == lcol || r.column == "*")) continue;
    int score = 0;
    if (!r.schema.empty()) {
      if (!lsch.empty() && r.schema != lsch) continue;
      if (!lsch.empty()) score += 4;
    }
    if (!r.table.empty() && r.table != "*") {
      if (!tset.empty()) {
        if (!tset.count(r.table)) continue;
        score += 2;
      } else {
        score += 1;
      }
    }
    if (score > best_score) { best = &r; best_score = score; }
  }
  return best ? best->category : std::string();
}

std::string MaskRuntime::apply_rule(const Rule& r, const std::string& value) const {
  if (value == "\\N" || value.empty()) return value;
  if (r.technique == "nulling") return "";
  return pseudonymize_value(r.category, salt_, value);
}

std::vector<std::string> MaskRuntime::categories_for_columns(
    const std::vector<ColumnMeta>& cols, const std::string& sql,
    const std::string& schema) const {
  std::vector<std::string> out(cols.size());
  const std::vector<std::string> tabs = extract_tables(sql);
  for (size_t i = 0; i < cols.size(); ++i) {
    std::string cn = cols[i].name;
    const size_t dot = cn.rfind('.');
    if (dot != std::string::npos) cn = cn.substr(dot + 1);
    out[i] = find_category(schema, tabs, cn);
  }
  return out;
}

void MaskRuntime::mask_result(ResultSet* rs, const std::string& sql,
                              const std::string& schema) const {
  if (!rs || rules_.empty()) return;
  const std::vector<std::string> cats =
      categories_for_columns(rs->columns, sql, schema);
  for (size_t c = 0; c < cats.size(); ++c) {
    if (cats[c].empty()) continue;
    Rule rr;
    rr.category = cats[c];
    rr.technique = "pseudonymize";
    for (size_t r = 0; r < rs->rows.size(); ++r) {
      if (c < rs->rows[r].size()) {
        rs->rows[r][c] = apply_rule(rr, rs->rows[r][c]);
      }
    }
  }
}

std::string MaskRuntime::mask_cell(const std::string& schema,
                                   const std::string& table,
                                   const std::string& column,
                                   const std::string& value) const {
  if (rules_.empty() || value == "\\N" || value.empty()) return value;
  const std::string lsch = lower_ascii(schema);
  const std::string ltab = lower_ascii(table);
  const std::string lcol = lower_ascii(column);
  const Rule* best = nullptr;
  int best_score = -1;
  for (size_t i = 0; i < rules_.size(); ++i) {
    const Rule& r = rules_[i];
    if (!r.enabled) continue;
    if (!(r.column == lcol || r.column == "*")) continue;
    int score = 0;
    if (!r.schema.empty()) {
      if (r.schema != lsch) continue;
      score += 4;
    }
    if (!r.table.empty() && r.table != "*") {
      if (r.table != ltab) continue;
      score += 2;
    }
    if (score > best_score) { best = &r; best_score = score; }
  }
  if (!best) return value;
  return apply_rule(*best, value);
}

std::string MaskRuntime::mask_value_for(const std::string& schema,
                                        const std::vector<std::string>& tables_hint,
                                        const std::string& column,
                                        const std::string& value) const {
  if (rules_.empty() || value == "\\N" || value.empty()) return value;
  std::string cn = column;
  const size_t dot = cn.rfind('.');
  if (dot != std::string::npos) cn = cn.substr(dot + 1);
  const std::string cat = find_category(schema, tables_hint, cn);
  if (cat.empty()) return value;
  Rule rr;
  rr.category = cat;
  rr.technique = "pseudonymize";
  return apply_rule(rr, value);
}

}  // namespace uvcat
