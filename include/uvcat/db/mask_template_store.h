#pragma once
/**
 * 脱敏模板存储：<data-dir>/mask_templates.json（0600，fsync + rename）。
 *
 * 每个模板记录某个数据库连接/库的隐私敏感标识（表名、列名、分类、记录标识），
 * 可附全局关键词。模板 JSON 由 mask_runtime 的 normalize_mask_template 规范化。
 */
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

struct MaskTemplateRecord {
  std::string name;
  nlohmann::json spec;
  long long updated_at_ms = 0;
};

class MaskTemplateStore {
 public:
  explicit MaskTemplateStore(const std::string& data_dir);
  ~MaskTemplateStore();
  MaskTemplateStore(const MaskTemplateStore&) = delete;
  MaskTemplateStore& operator=(const MaskTemplateStore&) = delete;

  bool load(std::string* err);
  bool upsert(const std::string& name, const nlohmann::json& spec,
              std::string* err);
  bool get(const std::string& name, nlohmann::json* spec,
           long long* updated_at_ms = nullptr) const;
  std::vector<MaskTemplateRecord> list() const;
  bool remove(const std::string& name, bool* removed, std::string* err);
  std::string path() const { return path_; }

 private:
  bool save_locked(std::string* err) const;
  mutable std::mutex mu_;
  std::string path_;
  std::vector<MaskTemplateRecord> items_;
};

}  // namespace uvcat
