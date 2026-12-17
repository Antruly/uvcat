#pragma once
#include <mutex>
#include <string>
#include <vector>

namespace uvcat {

struct SkillDef {
  std::string name;
  std::string title;
  std::string description;
  std::string version;
  std::string content;   ///< SKILL.md 内容
  std::string source;    ///< official / custom
  bool installed = false;
  bool enabled = true;
  std::string path;
  long long updated_at_ms = 0;
};

class SkillStore {
 public:
  explicit SkillStore(const std::string& data_dir);
  ~SkillStore();

  bool load(std::string* err);
  std::vector<SkillDef> list() const;
  bool get(const std::string& name, SkillDef* out) const;
  /// 下载/安装官方技能到本地 <data-dir>/skills/<name>/SKILL.md
  bool install_official(const std::string& name, std::string* err);
  /// 上传/更新自定义技能
  bool upsert_custom(const SkillDef& skill, std::string* err);
  bool set_enabled(const std::string& name, bool enabled, bool* found,
                   std::string* err);
  bool remove(const std::string& name, bool* removed, std::string* err);
  std::string path() const { return path_; }
  std::string skills_dir() const { return dir_; }

 private:
  bool save_locked(std::string* err) const;
  mutable std::mutex mu_;
  std::string path_;
  std::string dir_;
  std::vector<SkillDef> skills_;
};

}  // namespace uvcat
