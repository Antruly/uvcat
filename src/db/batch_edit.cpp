/**
 * 批量行编辑实现 —— 见 include/uvcat/db/batch_edit.h。
 */
#include "uvcat/db/batch_edit.h"

#include "uvcat/db/row_editor.h"

namespace uvcat {

namespace {

std::string scalar_str(const nlohmann::json& v) {
  if (v.is_string()) return v.get<std::string>();
  if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
  if (v.is_number()) return v.dump();
  return std::string();
}

bool str_field(const nlohmann::json& o, const char* key, std::string* out) {
  auto it = o.find(key);
  if (it == o.end()) return false;
  if (!it->is_string()) return false;
  *out = it->get<std::string>();
  return true;
}

bool str_array_field(const nlohmann::json& o, const char* key,
                     std::vector<std::string>* out) {
  auto it = o.find(key);
  if (it == o.end()) return false;
  if (!it->is_array()) return false;
  out->clear();
  for (const auto& x : *it) {
    if (x.is_null()) out->push_back(std::string());
    else if (x.is_string()) out->push_back(x.get<std::string>());
    else if (x.is_number() || x.is_boolean()) out->push_back(scalar_str(x));
    else return false;
  }
  return true;
}

}  // namespace

nlohmann::json run_batch_edit(DbSession& sess, MetadataProvider& meta,
                              const nlohmann::json& actions, bool preview,
                              bool use_transaction) {
  nlohmann::json out;
  out["preview"] = preview;
  out["applied"] = false;
  out["rolled_back"] = false;
  out["steps"] = nlohmann::json::array();
  if (!actions.is_array() || actions.empty()) {
    out["ok"] = false;
    out["code"] = "bad_request";
    out["error"] = "actions 必须是非空数组";
    return out;
  }
  if (actions.size() > 1000) {
    out["ok"] = false;
    out["code"] = "bad_request";
    out["error"] = "actions 最多 1000 条";
    return out;
  }
  RowEditor ed(sess, meta);
  bool in_tx = false;
  if (!preview && use_transaction) {
    std::string terr;
    TxStatus st = sess.begin(&terr);
    if (st != TxStatus::Ok) {
      out["ok"] = false;
      out["code"] = "tx_failed";
      out["error"] = "开启事务失败: " + terr;
      return out;
    }
    in_tx = true;
  }
  bool all_ok = true;
  std::string first_err;
  for (const auto& a : actions) {
    nlohmann::json step;
    step["params"] = nlohmann::json::array();
    if (!a.is_object()) {
      step["op"] = "";
      step["ok"] = false;
      step["error"] = "action 必须是 JSON 对象";
      out["steps"].push_back(step);
      all_ok = false;
      if (first_err.empty()) first_err = "action 必须是 JSON 对象";
      break;
    }
    std::string op, schema, table, action_db;
    str_field(a, "op", &op);
    str_field(a, "schema", &schema);
    str_field(a, "table", &table);
    if (str_field(a, "database", &action_db) && !action_db.empty())
      meta.set_database(action_db);
    step["op"] = op;
    if (op.empty() || schema.empty() || table.empty()) {
      step["ok"] = false;
      step["error"] = "action 需要 op / schema / table";
      out["steps"].push_back(step);
      all_ok = false;
      if (first_err.empty()) first_err = "action 需要 op / schema / table";
      break;
    }
    EditResult er;
    if (op == "update_cell") {
      std::string column = "";
      if (!str_field(a, "column", &column) || column.empty()) {
        er.error = "update_cell 需要 column";
      } else {
        std::string value;
        auto vit = a.find("value");
        if (vit != a.end()) {
          if (vit->is_string()) value = vit->get<std::string>();
          else if (vit->is_number() || vit->is_boolean()) value = scalar_str(*vit);
          else if (!vit->is_null()) {
            er.error = "value 必须是字符串/数字/布尔/null";
          }
        }
        bool is_null = false;
        auto nit = a.find("is_null");
        if (nit != a.end()) {
          if (!nit->is_boolean()) er.error = "is_null 必须是布尔值";
          else is_null = nit->get<bool>();
        }
        RowLocator loc;
        std::vector<std::string> kc, kv;
        bool kc_ok = str_array_field(a, "key_columns", &kc);
        bool kv_ok = str_array_field(a, "key_values", &kv);
        if (!kc_ok && a.find("key_columns") != a.end())
          er.error = "key_columns 必须是字符串数组";
        if (!kv_ok && a.find("key_values") != a.end())
          er.error = "key_values 必须是字符串数组";
        loc.key_columns = kc;
        loc.key_values = kv;
        bool force = false;
        auto fit = a.find("force");
        if (fit != a.end()) {
          if (!fit->is_boolean()) er.error = "force 必须是布尔值";
          else force = fit->get<bool>();
        }
        if (er.error.empty())
          er = ed.update_cell(schema, table, loc, column, value, is_null,
                              force, preview);
      }
    } else if (op == "delete_row") {
      RowLocator loc;
      std::vector<std::string> kc, kv;
      bool kc_ok = str_array_field(a, "key_columns", &kc);
      bool kv_ok = str_array_field(a, "key_values", &kv);
      if (!kc_ok && a.find("key_columns") != a.end())
        er.error = "key_columns 必须是字符串数组";
      if (!kv_ok && a.find("key_values") != a.end())
        er.error = "key_values 必须是字符串数组";
      loc.key_columns = kc;
      loc.key_values = kv;
      bool force = false;
      auto fit = a.find("force");
      if (fit != a.end()) {
        if (!fit->is_boolean()) er.error = "force 必须是布尔值";
        else force = fit->get<bool>();
      }
      if (er.error.empty())
        er = ed.delete_row(schema, table, loc, force, preview);
    } else if (op == "insert_row") {
      std::vector<std::string> cols, vals;
      std::vector<bool> nulls;
      auto vit = a.find("values");
      auto cit = a.find("columns");
      if (vit != a.end() && vit->is_object()) {
        for (auto it = vit->begin(); it != vit->end(); ++it) {
          cols.push_back(it.key());
          if (it->is_null()) {
            vals.push_back("");
            nulls.push_back(true);
          } else if (it->is_string()) {
            vals.push_back(it->get<std::string>());
            nulls.push_back(false);
          } else if (it->is_number() || it->is_boolean()) {
            vals.push_back(scalar_str(*it));
            nulls.push_back(false);
          } else {
            er.error = "insert_row values 只能是标量";
            break;
          }
        }
      } else if (vit != a.end() && vit->is_array()) {
        if (cit == a.end() || !cit->is_array()) {
          er.error = "insert_row 用 values 数组时必须同时给 columns 数组";
        } else {
          if (!str_array_field(a, "columns", &cols)) {
            er.error = "columns 必须是字符串数组";
          } else {
            for (const auto& x : *vit) {
              if (x.is_null()) { vals.push_back(""); nulls.push_back(true); }
              else if (x.is_string()) {
                vals.push_back(x.get<std::string>());
                nulls.push_back(false);
              } else if (x.is_number() || x.is_boolean()) {
                vals.push_back(scalar_str(x));
                nulls.push_back(false);
              } else {
                er.error = "insert_row values 只能是标量";
                break;
              }
            }
            if (er.error.empty() && cols.size() != vals.size())
              er.error = "columns 与 values 数量不一致";
          }
        }
      } else {
        er.error = "insert_row 需要 values 对象或 columns+values 数组";
      }
      if (er.error.empty())
        er = ed.insert_row(schema, table, cols, vals, nulls, preview);
    } else {
      er.error = "未知批量操作: " + op;
    }
    step["ok"] = er.ok;
    step["sql"] = er.sql;
    if (!er.params.empty()) step["params"] = er.params;
    if (er.ok) {
      step["affected"] = er.affected;
      if (er.has_insert_id) step["insert_id"] = er.insert_id;
    } else {
      step["error"] = er.error;
      if (first_err.empty()) first_err = er.error;
      all_ok = false;
    }
    out["steps"].push_back(step);
    if (!er.ok) break;
  }
  if (preview) {
    out["ok"] = all_ok;
    if (!all_ok) {
      out["code"] = "edit_failed";
      out["error"] = first_err;
    }
    return out;
  }
  if (in_tx) {
    if (!all_ok) {
      std::string rerr;
      sess.rollback(&rerr);
      out["rolled_back"] = true;
      out["ok"] = false;
      out["code"] = "edit_failed";
      out["error"] = first_err;
      return out;
    }
    std::string cerr;
    if (sess.commit(&cerr) != TxStatus::Ok) {
      out["rolled_back"] = true;
      out["ok"] = false;
      out["code"] = "commit_failed";
      out["error"] = cerr;
      return out;
    }
  }
  out["ok"] = all_ok;
  out["applied"] = all_ok;
  if (!all_ok) {
    out["code"] = "edit_failed";
    out["error"] = first_err;
  }
  return out;
}

}  // namespace uvcat
