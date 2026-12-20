#include "uvcat/db/skill_store.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "uvcat/fs_compat.h"

namespace uvcat {
namespace {
long long now_ms() {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}
bool write_atomic_0600(const std::string& path, const std::string& content,
                       std::string* err) {
  const std::string tmp = path + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) { if (err) *err = std::string("打开临时文件失败: ") + std::strerror(errno); return false; }
  size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n <= 0) { if (err) *err = "写入失败"; ::close(fd); ::unlink(tmp.c_str()); return false; }
    off += static_cast<size_t>(n);
  }
  ::fsync(fd); ::close(fd); ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), path.c_str()) != 0) { if (err) *err = "rename 失败"; ::unlink(tmp.c_str()); return false; }
  return true;
}
std::vector<SkillDef> builtin_skills() {
  std::vector<SkillDef> out;
  {
    SkillDef s;
    s.name = "uvcat-db-query";
    s.title = "UVcat 数据库查询";
    s.description = "指导 AI 通过 uvcat MCP 工具安全地浏览元数据、执行只读查询、申请审批执行写操作。";
    s.version = "1.0.0";
    s.source = "official";
    s.content =
      "# UVcat 数据库查询技能\n\n"
      "## 可用 MCP 工具\n"
      "- `uvcat_list_connections`：列出当前已连接且 API Key 有权访问的连接。\n"
      "- `uvcat_list_schemas` / `uvcat_list_tables` / `uvcat_describe_table`：先看结构再查数据。\n"
      "- `uvcat_query`：执行 SQL（遵循 API Key 权限；只读查询直接返回，脱敏 Key 自动替换敏感列）。\n"
      "- `uvcat_request_approval`：写操作/DDL/危险 SQL 提交审批，由管理员审核后执行。\n"
      "- `uvcat_list_skills` / `uvcat_read_skill`：读取技能说明。\n\n"
      "## 工作流程\n"
      "1. 调用 `uvcat_list_connections` 确认 connection_id。\n"
      "2. 用 `uvcat_list_tables` 和 `uvcat_describe_table` 了解表结构、列注释与主键。\n"
      "3. 用 `uvcat_query` 查询；优先 SELECT 指定列并带 WHERE / LIMIT，避免无条件全表扫描。\n"
      "4. 不要尝试越权：无 data:real 权限时结果已脱敏；无 data:edit 时写 SQL 会被拒绝。\n"
      "5. 需要 INSERT/UPDATE/DELETE/DDL/危险操作时调用 `uvcat_request_approval`，等待管理员审批。\n"
      "6. 危险命令（DROP DATABASE、无 WHERE 的 DELETE/UPDATE、TRUNCATE、改系统设置）可能被拦截。\n";
    out.push_back(std::move(s));
  }
  {
    SkillDef s;
    s.name = "uvcat-schema-explore";
    s.title = "UVcat 数据字典与敏感字段识别";
    s.description = "指导 AI 先探查 schema、表、列、注释，识别隐私字段并配合脱敏模板。";
    s.version = "1.0.0";
    s.source = "official";
    s.content =
      "# UVcat 数据字典与敏感字段识别技能\n\n"
      "1. 使用 `uvcat_list_connections`、`uvcat_list_schemas`、`uvcat_list_tables` 了解库表结构。\n"
      "2. 使用 `uvcat_describe_table` 查看列名、类型、注释、主键与可空信息。\n"
      "3. 优先关注身份证号、手机号、姓名、地址、号牌、VIN、发动机号、密码、账号等字段。\n"
      "4. 只读查询使用 `uvcat_query`，并按需 LIMIT；不要编造不存在的表或列。\n"
      "5. 如需生成/应用脱敏模板与隐私模式，请由管理员在 uvcat 管理接口配置。\n";
    out.push_back(std::move(s));
  }
  return out;
}
}  // namespace

SkillStore::SkillStore(const std::string& data_dir)
    : path_(data_dir + "/skills.json"), dir_(data_dir + "/skills") {}
SkillStore::~SkillStore() = default;

bool SkillStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  skills_ = builtin_skills();
  for (auto& s : skills_) s.path = dir_ + "/" + s.name + "/SKILL.md";
  std::ifstream in(path_, std::ios::binary);
  if (!in) { if (err) err->clear(); return true; }
  std::ostringstream ss; ss << in.rdbuf();
  const std::string text = ss.str();
  if (text.find_first_not_of(" \t\r\n") == std::string::npos) return true;
  try {
    nlohmann::json root = nlohmann::json::parse(text);
    if (root.is_object() && root.contains("skills") && root["skills"].is_array()) {
      for (const auto& item : root["skills"]) {
        if (!item.is_object()) continue;
        const std::string name = item.value("name", "");
        if (name.empty()) continue;
        bool found = false;
        for (auto& s : skills_) {
          if (s.name == name) {
            s.installed = item.value("installed", s.installed);
            s.enabled = item.value("enabled", s.enabled);
            if (item.contains("content") && item["content"].is_string() &&
                !item["content"].get<std::string>().empty())
              s.content = item["content"].get<std::string>();
            if (item.contains("title") && item["title"].is_string())
              s.title = item["title"].get<std::string>();
            if (item.contains("description") && item["description"].is_string())
              s.description = item["description"].get<std::string>();
            s.updated_at_ms = item.value("updated_at_ms", 0LL);
            found = true;
            break;
          }
        }
        if (!found) {
          SkillDef s;
          s.name = name;
          s.title = item.value("title", name);
          s.description = item.value("description", "");
          s.version = item.value("version", "1.0.0");
          s.content = item.value("content", "");
          s.source = item.value("source", "custom");
          s.installed = item.value("installed", true);
          s.enabled = item.value("enabled", true);
          s.updated_at_ms = item.value("updated_at_ms", 0LL);
          s.path = dir_ + "/" + s.name + "/SKILL.md";
          skills_.push_back(std::move(s));
        }
      }
    }
  } catch (const std::exception& e) {
    if (err) *err = std::string("skills.json 不是合法 JSON: ") + e.what();
    return false;
  }
  ::chmod(path_.c_str(), 0600);
  return true;
}

bool SkillStore::save_locked(std::string* err) const {
  nlohmann::json root;
  root["version"] = 1;
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& s : skills_) {
    nlohmann::json o;
    o["name"] = s.name;
    o["title"] = s.title;
    o["description"] = s.description;
    o["version"] = s.version;
    o["content"] = s.content;
    o["source"] = s.source;
    o["installed"] = s.installed;
    o["enabled"] = s.enabled;
    o["updated_at_ms"] = s.updated_at_ms;
    arr.push_back(std::move(o));
  }
  root["skills"] = std::move(arr);
  return write_atomic_0600(path_, root.dump(2) + "\n", err);
}

std::vector<SkillDef> SkillStore::list() const {
  std::lock_guard<std::mutex> lk(mu_);
  return skills_;
}
bool SkillStore::get(const std::string& name, SkillDef* out) const {
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& s : skills_) {
    if (s.name == name) { if (out) *out = s; return true; }
  }
  return false;
}
bool SkillStore::install_official(const std::string& name, std::string* err) {
  if (name.empty()) { if (err) *err = "缺少技能 name"; return false; }
  std::lock_guard<std::mutex> lk(mu_);
  for (auto& s : skills_) {
    if (s.name != name) continue;
    uvcat::fs::create_directories(dir_ + "/" + s.name);
    const std::string file = dir_ + "/" + s.name + "/SKILL.md";
    if (!write_atomic_0600(file, s.content, err)) return false;
    s.installed = true;
    s.enabled = true;
    s.path = file;
    s.updated_at_ms = now_ms();
    return save_locked(err);
  }
  if (err) *err = "技能不存在: " + name;
  return false;
}
bool SkillStore::upsert_custom(const SkillDef& skill, std::string* err) {
  if (skill.name.empty()) { if (err) *err = "缺少技能 name"; return false; }
  if (skill.name.size() > 64) { if (err) *err = "技能名过长"; return false; }
  for (size_t i = 0; i < skill.name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(skill.name[i]);
    if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) {
      if (err) *err = "技能名只能包含字母数字 _ - ."; return false;
    }
  }
  if (skill.content.empty()) { if (err) *err = "技能内容不能为空"; return false; }
  std::lock_guard<std::mutex> lk(mu_);
  uvcat::fs::create_directories(dir_ + "/" + skill.name);
  const std::string file = dir_ + "/" + skill.name + "/SKILL.md";
  if (!write_atomic_0600(file, skill.content, err)) return false;
  bool found = false;
  for (auto& s : skills_) {
    if (s.name == skill.name) {
      if (s.source == "official") {
        if (err) *err = "官方技能不能用上传覆盖，请使用 download/install";
        return false;
      }
      s.title = skill.title.empty() ? s.title : skill.title;
      s.description = skill.description;
      s.content = skill.content;
      s.installed = true;
      s.enabled = skill.enabled;
      s.path = file;
      s.updated_at_ms = now_ms();
      found = true;
      break;
    }
  }
  if (!found) {
    SkillDef s = skill;
    s.source = "custom";
    s.installed = true;
    s.path = file;
    s.updated_at_ms = now_ms();
    skills_.push_back(std::move(s));
  }
  return save_locked(err);
}
bool SkillStore::set_enabled(const std::string& name, bool enabled, bool* found,
                             std::string* err) {
  if (found) *found = false;
  std::lock_guard<std::mutex> lk(mu_);
  for (auto& s : skills_) {
    if (s.name != name) continue;
    s.enabled = enabled;
    if (found) *found = true;
    s.updated_at_ms = now_ms();
    return save_locked(err);
  }
  return true;
}
bool SkillStore::remove(const std::string& name, bool* removed,
                        std::string* err) {
  if (removed) *removed = false;
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = skills_.begin(); it != skills_.end(); ++it) {
    if (it->name != name) continue;
    if (it->source == "official") {
      it->installed = false;
      it->enabled = false;
      if (removed) *removed = true;
      return save_locked(err);
    }
    ::unlink(it->path.c_str());
    skills_.erase(it);
    if (removed) *removed = true;
    return save_locked(err);
  }
  return save_locked(err);
}

}  // namespace uvcat
