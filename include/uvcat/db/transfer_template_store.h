#pragma once
/**
 * 传输模板本地存储：<data-dir>/transfer_templates.json（0600）。
 *
 * 模板由 /api/transfer/template 生成，可保存为命名模板供
 * /api/transfer/apply（template_name）与定时任务（schedule kind=transfer_template）复用。
 */
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace uvcat {

class TransferTemplateStore {
 public:
  explicit TransferTemplateStore(std::string data_dir);

  TransferTemplateStore(const TransferTemplateStore&) = delete;
  TransferTemplateStore& operator=(const TransferTemplateStore&) = delete;

  bool load(std::string* err);

  bool save(const std::string& name, const std::string& description,
            const std::string& template_json, std::string* err);
  bool get(const std::string& name, std::string* template_json,
           std::string* description = nullptr,
           uint64_t* updated_at_ms = nullptr) const;
  bool remove(const std::string& name, bool* removed, std::string* err);

  struct Summary {
    std::string name;
    std::string description;
    uint64_t updated_at_ms = 0;
    std::string source_schema;
    std::string target_schema;
    std::string source_backend;
    std::string target_backend;
    size_t tables_count = 0;
    bool mask_enabled = false;
  };
  std::vector<Summary> list() const;

  std::string path() const { return path_; }

 private:
  struct Entry {
    std::string name;
    std::string description;
    uint64_t updated_at_ms = 0;
    std::string template_json;
  };
  bool save_locked(std::string* err);
  static std::string file_json_locked(const std::vector<Entry>& items);
  static bool valid_name(const std::string& name);

  mutable std::mutex mu_;
  std::string data_dir_;
  std::string path_;
  std::vector<Entry> items_;
};

}  // namespace uvcat
