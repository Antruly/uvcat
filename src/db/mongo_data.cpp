/**
 * MongoDB CRUD / 集合 / 索引实现 —— 见 include/uvcat/db/mongo_data.h。
 */
#include "uvcat/db/mongo_data.h"

namespace uvcat {

namespace {

using OJson = nlohmann::ordered_json;

/// canonical Extended JSON（{"$numberInt":"1"} / {"$oid":".."} ...）→ 普通 JSON。
nlohmann::json relax_extended(const nlohmann::json& j) {
  if (j.is_array()) {
    nlohmann::json out = nlohmann::json::array();
    for (const auto& x : j) out.push_back(relax_extended(x));
    return out;
  }
  if (!j.is_object()) return j;
  if (j.size() == 1) {
    const auto& k = j.begin().key();
    const auto& v = j.begin().value();
    if (k == "$numberInt" || k == "$numberLong") {
      if (v.is_string()) {
        try { return std::stoll(v.get<std::string>()); } catch (...) { return v; }
      }
      return v;
    }
    if (k == "$numberDouble") {
      if (v.is_string()) {
        try { return std::stod(v.get<std::string>()); } catch (...) { return v; }
      }
      return v;
    }
    if (k == "$oid" && v.is_string()) return v.get<std::string>();
    if (k == "$boolean" && v.is_boolean()) return v.get<bool>();
    if (k == "$undefined") return nullptr;
  }
  nlohmann::json out = nlohmann::json::object();
  for (auto it = j.begin(); it != j.end(); ++it)
    out[it.key()] = relax_extended(it.value());
  return out;
}

MongoOpResult fail(const std::string& msg, const std::string& code = "failed") {
  MongoOpResult r;
  r.ok = false;
  r.code = code;
  r.error = msg;
  return r;
}

long long int_field(const nlohmann::json& doc, const char* key,
                    long long fallback = 0) {
  auto it = doc.find(key);
  if (it == doc.end()) return fallback;
  if (it->is_number_integer()) return it->get<long long>();
  if (it->is_number_unsigned()) return static_cast<long long>(it->get<unsigned long long>());
  if (it->is_number_float()) return static_cast<long long>(it->get<double>());
  return fallback;
}

/// 执行 raw 命令并解析 JSON；同时识别 ok:0 / writeErrors。
MongoOpResult run_command(DbSession& sess, const OJson& cmd) {
  ResultSet rs = sess.query("raw " + cmd.dump());
  if (!rs.ok) return fail(rs.error);
  if (rs.rows.empty() || rs.rows[0].empty())
    return fail("MongoDB 命令返回空响应");
  nlohmann::json doc;
  try {
    doc = relax_extended(nlohmann::json::parse(rs.rows[0][0]));
  } catch (const std::exception& e) {
    return fail(std::string("MongoDB 响应不是合法 JSON: ") + e.what());
  }
  if (!doc.is_object()) return fail("MongoDB 响应不是 JSON 对象");
  auto okit = doc.find("ok");
  if (okit != doc.end()) {
    const bool good = okit->is_boolean() ? okit->get<bool>()
                      : okit->is_number() ? (okit->get<double>() == 1.0)
                                          : false;
    if (!good) {
      std::string msg = "MongoDB 命令失败";
      auto eit = doc.find("errmsg");
      if (eit != doc.end() && eit->is_string()) msg = eit->get<std::string>();
      else if (doc.contains("code")) msg += " (code " + doc["code"].dump() + ")";
      return fail(msg);
    }
  }
  auto weit = doc.find("writeErrors");
  if (weit != doc.end() && weit->is_array() && !weit->empty()) {
    std::string msg = "MongoDB 写入失败";
    const auto& e0 = (*weit)[0];
    if (e0.is_object()) {
      auto em = e0.find("errmsg");
      if (em != e0.end() && em->is_string()) msg = em->get<std::string>();
      if (e0.contains("code")) msg += " (code " + e0["code"].dump() + ")";
    }
    return fail(msg);
  }
  MongoOpResult r;
  r.ok = true;
  r.data = std::move(doc);
  return r;
}

nlohmann::json first_batch(const nlohmann::json& doc) {
  auto cit = doc.find("cursor");
  if (cit == doc.end() || !cit->is_object()) return nlohmann::json::array();
  auto bit = cit->find("firstBatch");
  if (bit == cit->end() || !bit->is_array()) return nlohmann::json::array();
  return *bit;
}

}  // namespace

MongoOpResult mongo_find(DbSession& sess, const std::string& collection,
                         const nlohmann::json& filter,
                         const nlohmann::json& projection,
                         const nlohmann::json& sort, long long skip,
                         long long limit) {
  if (limit <= 0 || limit > 1000)
    return fail("limit 必须在 1..1000 之间", "bad_request");
  if (skip < 0) return fail("skip 不能为负数", "bad_request");
  OJson cmd;
  cmd["find"] = collection;
  cmd["filter"] = filter.is_object() ? filter : nlohmann::json::object();
  if (projection.is_object() && !projection.empty()) cmd["projection"] = projection;
  if (sort.is_object() && !sort.empty()) cmd["sort"] = sort;
  if (skip > 0) cmd["skip"] = skip;
  cmd["limit"] = limit + 1;
  cmd["singleBatch"] = true;
  cmd["batchSize"] = limit + 1;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  nlohmann::json batch = first_batch(r.data);
  bool truncated = false;
  if (static_cast<long long>(batch.size()) > limit) {
    truncated = true;
    batch.erase(batch.begin() + static_cast<long>(limit), batch.end());
  }
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["count"] = batch.size();
  out.data["truncated"] = truncated;
  out.data["docs"] = std::move(batch);
  return out;
}

MongoOpResult mongo_insert(DbSession& sess, const std::string& collection,
                           const nlohmann::json& documents) {
  if (!documents.is_array() || documents.empty())
    return fail("documents 必须是非空对象数组", "bad_request");
  if (documents.size() > 1000)
    return fail("单次最多插入 1000 个文档", "bad_request");
  for (const auto& d : documents)
    if (!d.is_object())
      return fail("documents 的每一项必须是 JSON 对象", "bad_request");
  OJson cmd;
  cmd["insert"] = collection;
  cmd["documents"] = documents;
  cmd["ordered"] = true;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["inserted"] = int_field(r.data, "n", static_cast<long long>(documents.size()));
  return out;
}

MongoOpResult mongo_update(DbSession& sess, const std::string& collection,
                           const nlohmann::json& filter,
                           const nlohmann::json& update, bool upsert,
                           bool multi) {
  if (!filter.is_object()) return fail("filter 必须是 JSON 对象", "bad_request");
  if (!update.is_object() || update.empty())
    return fail("update 必须是非空 JSON 对象", "bad_request");
  nlohmann::json one;
  one["q"] = filter;
  one["u"] = update;
  one["upsert"] = upsert;
  one["multi"] = multi;
  OJson cmd;
  cmd["update"] = collection;
  cmd["updates"] = nlohmann::json::array({one});
  cmd["ordered"] = true;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  const long long n = int_field(r.data, "n", 0);
  const long long modified = int_field(r.data, "nModified", 0);
  long long upserted = 0;
  auto uit = r.data.find("upserted");
  if (uit != r.data.end() && uit->is_array()) upserted = uit->size();
  else if (r.data.contains("upsertedId")) upserted = 1;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["matched"] = n;
  out.data["modified"] = modified;
  out.data["upserted"] = upserted;
  return out;
}

MongoOpResult mongo_delete(DbSession& sess, const std::string& collection,
                           const nlohmann::json& filter, bool multi) {
  if (!filter.is_object()) return fail("filter 必须是 JSON 对象", "bad_request");
  nlohmann::json one;
  one["q"] = filter;
  one["limit"] = multi ? 0 : 1;
  OJson cmd;
  cmd["delete"] = collection;
  cmd["deletes"] = nlohmann::json::array({one});
  cmd["ordered"] = true;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["deleted"] = int_field(r.data, "n", 0);
  return out;
}

MongoOpResult mongo_count(DbSession& sess, const std::string& collection,
                          const nlohmann::json& filter) {
  if (!filter.is_object()) return fail("filter 必须是 JSON 对象", "bad_request");
  OJson cmd;
  cmd["count"] = collection;
  if (!filter.empty()) cmd["query"] = filter;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["count"] = int_field(r.data, "n", 0);
  return out;
}

MongoOpResult mongo_distinct(DbSession& sess, const std::string& collection,
                             const std::string& field,
                             const nlohmann::json& filter) {
  if (field.empty()) return fail("field 不能为空", "bad_request");
  if (!filter.is_object()) return fail("filter 必须是 JSON 对象", "bad_request");
  OJson cmd;
  cmd["distinct"] = collection;
  cmd["key"] = field;
  if (!filter.empty()) cmd["query"] = filter;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["field"] = field;
  out.data["values"] = r.data.contains("values") ? r.data["values"]
                                                   : nlohmann::json::array();
  out.data["count"] = out.data["values"].is_array()
                          ? static_cast<long long>(out.data["values"].size())
                          : 0;
  return out;
}

MongoOpResult mongo_list_collections(DbSession& sess) {
  OJson cmd;
  cmd["listCollections"] = 1;
  cmd["cursor"] = nlohmann::json::object();
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collections"] = first_batch(r.data);
  return out;
}

MongoOpResult mongo_create_collection(DbSession& sess,
                                      const std::string& collection) {
  // 用 listCollections 显式判定存在性（drop/create 的服务端应答在部分版本
  // 只返回 ok:1，不能据此声称对象已创建/已删除）。
  MongoOpResult listed = mongo_list_collections(sess);
  if (!listed.ok) return listed;
  for (const auto& c : listed.data["collections"]) {
    if (c.is_object() && c.contains("name") && c["name"].is_string() &&
        c["name"].get<std::string>() == collection)
      return fail("集合已存在: " + collection);
  }
  OJson cmd;
  cmd["create"] = collection;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["action"] = "create";
  return out;
}

MongoOpResult mongo_drop_collection(DbSession& sess,
                                    const std::string& collection) {
  MongoOpResult listed = mongo_list_collections(sess);
  if (!listed.ok) return listed;
  bool found = false;
  for (const auto& c : listed.data["collections"]) {
    if (c.is_object() && c.contains("name") && c["name"].is_string() &&
        c["name"].get<std::string>() == collection) { found = true; break; }
  }
  if (!found) return fail("集合不存在: " + collection);
  OJson cmd;
  cmd["drop"] = collection;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["action"] = "drop";
  return out;
}

MongoOpResult mongo_list_indexes(DbSession& sess,
                                 const std::string& collection) {
  OJson cmd;
  cmd["listIndexes"] = collection;
  cmd["cursor"] = nlohmann::json::object();
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["indexes"] = first_batch(r.data);
  return out;
}

MongoOpResult mongo_create_index(DbSession& sess,
                                 const std::string& collection,
                                 const nlohmann::json& key,
                                 const std::string& name, bool unique) {
  if (!key.is_object() || key.empty())
    return fail("key 必须是非空 JSON 对象", "bad_request");
  if (name.empty()) return fail("name 不能为空", "bad_request");
  nlohmann::json spec;
  spec["key"] = key;
  spec["name"] = name;
  if (unique) spec["unique"] = true;
  OJson cmd;
  cmd["createIndexes"] = collection;
  cmd["indexes"] = nlohmann::json::array({spec});
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["name"] = name;
  out.data["key"] = key;
  out.data["unique"] = unique;
  return out;
}

MongoOpResult mongo_drop_index(DbSession& sess,
                               const std::string& collection,
                               const std::string& name) {
  if (name.empty()) return fail("name 不能为空", "bad_request");
  OJson cmd;
  cmd["dropIndexes"] = collection;
  cmd["index"] = name;
  MongoOpResult r = run_command(sess, cmd);
  if (!r.ok) return r;
  MongoOpResult out;
  out.ok = true;
  out.data["collection"] = collection;
  out.data["dropped"] = name;
  return out;
}

}  // namespace uvcat
