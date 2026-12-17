#pragma once
/**
 * 数据模型（Model）存储 —— 对标 Navicat Model 工作区。
 *
 * 文件：<data-dir>/models.json（0600，fsync + rename）。
 * 每个模型是一份 JSON：{tables:[{name, columns:[...], primary_key:[...],
 * indexes:[...], foreign_keys:[...]}]}，或调用方自定义字段（原样保存）。
 * 路由：
 *   GET  /api/models?name=
 *   POST /api/models            {name, model}
 *   POST /api/models/delete     {name}
 *   POST /api/models/reverse    {connection_id, schema, name?}   DB → 模型
 *   POST /api/models/forward    {connection_id, schema?, name? | model,
 *                                preview?:true}                   模型 → DDL
 */
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

struct StoredModel {
  std::string name;
  nlohmann::json model;
  long long updated_at_ms = 0;
};

class ModelStore {
 public:
  explicit ModelStore(const std::string& data_dir);
  ~ModelStore();

  ModelStore(const ModelStore&) = delete;
  ModelStore& operator=(const ModelStore&) = delete;

  bool load(std::string* err);
  bool upsert(const std::string& name, const nlohmann::json& model,
              std::string* err);
  bool get(const std::string& name, nlohmann::json* model,
           long long* updated_at_ms = nullptr) const;
  std::vector<StoredModel> list() const;
  bool remove(const std::string& name, bool* removed, std::string* err);
  std::string path() const { return path_; }

 private:
  bool save_locked(std::string* err) const;
  mutable std::mutex mu_;
  std::string path_;
  std::vector<StoredModel> items_;
};

}  // namespace uvcat
