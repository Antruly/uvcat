#pragma once
/**
 * BI 图表 / 仪表板持久化（对标 Navicat BI）。
 *
 * 文件：<data-dir>/bi.json（0600，fsync + rename）。
 *   kind: "charts" | "dashboards"
 *   记录：{kind, name, spec:<JSON 对象>, updated_at_ms}
 *
 * 路由：
 *   GET  /api/bi/:kind?name=
 *   POST /api/bi/:kind           {name, spec}
 *   POST /api/bi/:kind/delete    {name}
 *   POST /api/bi/query           {connection_id, chart:{...}|chart_name, limit?}
 */
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

struct StoredBiItem {
  std::string kind;
  std::string name;
  nlohmann::json spec;
  long long updated_at_ms = 0;
};

class BiStore {
 public:
  explicit BiStore(const std::string& data_dir);
  ~BiStore();

  BiStore(const BiStore&) = delete;
  BiStore& operator=(const BiStore&) = delete;

  bool load(std::string* err);
  bool upsert(const std::string& kind, const std::string& name,
              const nlohmann::json& spec, std::string* err);
  bool get(const std::string& kind, const std::string& name,
           nlohmann::json* spec, long long* updated_at_ms = nullptr) const;
  std::vector<StoredBiItem> list(const std::string& kind = "") const;
  bool remove(const std::string& kind, const std::string& name,
              bool* removed, std::string* err);

  static bool valid_kind(const std::string& kind) {
    return kind == "charts" || kind == "dashboards";
  }
  std::string path() const { return path_; }

 private:
  bool save_locked(std::string* err) const;
  mutable std::mutex mu_;
  std::string path_;
  std::vector<StoredBiItem> items_;
};

}  // namespace uvcat
