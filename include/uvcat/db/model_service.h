#pragma once
/**
 * Model 逆向 / 正向工程 —— 见 model_store.h 的 /api/models/reverse 与
 * /api/models/forward。
 *
 *   - model_from_database(): 从 MetadataProvider 读取 schema 下所有基表
 *     （列/主键/索引/外键）生成模型 JSON；
 *   - model_to_ddl(): 按目标后端方言由模型生成 CREATE TABLE / CREATE INDEX /
 *     ALTER TABLE ADD CONSTRAINT FOREIGN KEY；`apply=true` 时逐条执行。
 */
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

bool model_from_database(MetadataProvider& meta, const std::string& schema,
                         nlohmann::json* model, std::string* err);

struct ModelForwardResult {
  bool ok = false;
  bool unsupported = false;
  std::string code;   ///< unsupported / invalid_model / failed
  std::string error;
  std::vector<std::string> sql;
};

ModelForwardResult model_to_ddl(DbSession& sess, MetadataProvider& meta,
                                const nlohmann::json& model,
                                const std::string& schema, bool apply);

}  // namespace uvcat
