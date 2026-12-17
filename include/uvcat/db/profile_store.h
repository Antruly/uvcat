#pragma once
/**
 * 脱敏 / 数据生成 Profile 存储（对标 Navicat Save Profile / Load Profile）。
 *
 * 文件：<data-dir>/profiles.json（0600，写盘走 fsync + rename）。
 * 每条记录：{kind:"mask"|"generate", name, spec:<JSON 对象>, updated_at_ms}。
 * 路由：
 *   GET  /api/profiles?kind=&name=
 *   POST /api/profiles            {kind, name, spec}
 *   POST /api/profiles/delete     {kind, name}
 * /api/mask/table 与 /api/generate/table 可传 `"profile":"name"` 复用已保存
 * 的 spec（请求体其它字段覆盖 profile 里的同名字段）。
 */
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

struct StoredProfile {
  std::string kind;
  std::string name;
  nlohmann::json spec;
  long long updated_at_ms = 0;
};

class ProfileStore {
 public:
  explicit ProfileStore(const std::string& data_dir);
  ~ProfileStore();

  ProfileStore(const ProfileStore&) = delete;
  ProfileStore& operator=(const ProfileStore&) = delete;

  /// 读取 profiles.json（不存在视为空）。
  bool load(std::string* err);
  /// 新建或覆盖同名 profile（同 kind+name）。
  bool upsert(const std::string& kind, const std::string& name,
              const nlohmann::json& spec, std::string* err);
  bool get(const std::string& kind, const std::string& name,
           nlohmann::json* spec, long long* updated_at_ms = nullptr) const;
  /// kind 为空 = 全部。
  std::vector<StoredProfile> list(const std::string& kind = "") const;
  bool remove(const std::string& kind, const std::string& name,
              bool* removed, std::string* err);

  std::string path() const { return path_; }

 private:
  bool save_locked(std::string* err) const;
  mutable std::mutex mu_;
  std::string path_;
  std::vector<StoredProfile> items_;
};

}  // namespace uvcat
