#pragma once
/**
 * MongoDB 文档 CRUD / 集合与索引管理（对标 MongoDB Data Editor）。
 *
 * 通过 Mongo 会话的 `raw <command JSON>` 内部动词执行数据库命令，返回
 * 解析后的 JSON（不经过 `command` 的数组拆分，避免 `writeErrors`/`upserted`
 * 这类数组字段干扰）：
 *   find / insert / update / delete
 *   listCollections / create / drop
 *   listIndexes / createIndexes / dropIndexes
 */
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "uvcat/db/session.h"

namespace uvcat {

struct MongoOpResult {
  bool ok = false;
  std::string code;  ///< bad_request / failed
  std::string error;
  nlohmann::json data;
};

/// 查询文档（带 filter/projection/sort/skip/limit，超 limit 标记 truncated）。
MongoOpResult mongo_find(DbSession& sess, const std::string& collection,
                         const nlohmann::json& filter,
                         const nlohmann::json& projection,
                         const nlohmann::json& sort, long long skip,
                         long long limit);

MongoOpResult mongo_insert(DbSession& sess, const std::string& collection,
                           const nlohmann::json& documents);

MongoOpResult mongo_update(DbSession& sess, const std::string& collection,
                           const nlohmann::json& filter,
                           const nlohmann::json& update, bool upsert,
                           bool multi);

MongoOpResult mongo_delete(DbSession& sess, const std::string& collection,
                           const nlohmann::json& filter, bool multi);

MongoOpResult mongo_count(DbSession& sess, const std::string& collection,
                          const nlohmann::json& filter);

MongoOpResult mongo_distinct(DbSession& sess, const std::string& collection,
                             const std::string& field,
                             const nlohmann::json& filter);

MongoOpResult mongo_list_collections(DbSession& sess);

MongoOpResult mongo_create_collection(DbSession& sess,
                                      const std::string& collection);
MongoOpResult mongo_drop_collection(DbSession& sess,
                                    const std::string& collection);

MongoOpResult mongo_list_indexes(DbSession& sess,
                                 const std::string& collection);
MongoOpResult mongo_create_index(DbSession& sess,
                                 const std::string& collection,
                                 const nlohmann::json& key,
                                 const std::string& name, bool unique);
MongoOpResult mongo_drop_index(DbSession& sess,
                               const std::string& collection,
                               const std::string& name);

}  // namespace uvcat
