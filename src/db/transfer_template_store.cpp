#include "uvcat/db/transfer_template_store.h"
#include "uvcat/fs_compat.h"

#include <cctype>
#include <chrono>
#include <fcntl.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include "uvcat/db/transfer.h"

namespace uvcat {
namespace {

uint64_t now_ms() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count());
}

bool write_all_file(const std::string& path, const std::string& content) {
  const std::string tmp = path + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) return false;
  size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n <= 0) { ::close(fd); ::unlink(tmp.c_str()); return false; }
    off += static_cast<size_t>(n);
  }
  ::fsync(fd);
  ::close(fd);
  ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), path.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

}  // namespace

TransferTemplateStore::TransferTemplateStore(std::string data_dir)
    : data_dir_(std::move(data_dir)),
      path_(data_dir_ + "/transfer_templates.json") {}

bool TransferTemplateStore::valid_name(const std::string& name) {
  if (name.empty() || name.size() > 64) return false;
  for (char c : name) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (!(std::isalnum(u) || c == '_' || c == '-' || c == '.')) return false;
  }
  return true;
}

bool TransferTemplateStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  items_.clear();
  std::ifstream in(path_.c_str(), std::ios::binary);
  if (!in) return true;
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string raw = ss.str();
  if (raw.empty()) return true;
  nlohmann::json j;
  try {
    j = nlohmann::json::parse(raw);
  } catch (...) {
    // 坏文件备份后按空列表继续（不阻塞启动）
    const std::string bad = path_ + ".bad-" + std::to_string(now_ms());
    ::uvcat::fs::rename(path_.c_str(), bad.c_str());
    if (err) *err = "transfer_templates.json 损坏，已备份为 " + bad;
    return false;
  }
  if (!j.is_object() || !j.contains("templates") || !j["templates"].is_array())
    return true;
  for (auto it = j["templates"].begin(); it != j["templates"].end(); ++it) {
    if (!it->is_object()) continue;
    Entry e;
    e.name = it->value("name", "");
    e.description = it->value("description", "");
    e.updated_at_ms = it->value("updated_at_ms", static_cast<uint64_t>(0));
    if (it->contains("template") && (*it)["template"].is_object()) {
      e.template_json = (*it)["template"].dump(-1, ' ', false,
          nlohmann::json::error_handler_t::replace);
    } else if (it->contains("template_json") && (*it)["template_json"].is_string()) {
      e.template_json = (*it)["template_json"].get<std::string>();
    }
    if (!valid_name(e.name) || e.template_json.empty()) continue;
    items_.push_back(std::move(e));
  }
  ::chmod(path_.c_str(), 0600);
  return true;
}

std::string TransferTemplateStore::file_json_locked(
    const std::vector<Entry>& items) {
  nlohmann::json j;
  j["version"] = 1;
  nlohmann::json arr = nlohmann::json::array();
  for (size_t i = 0; i < items.size(); ++i) {
    nlohmann::json tj;
    try {
      tj = nlohmann::json::parse(items[i].template_json);
    } catch (...) {
      tj = nlohmann::json::object();
    }
    arr.push_back({{"name", items[i].name},
                   {"description", items[i].description},
                   {"updated_at_ms", items[i].updated_at_ms},
                   {"template", std::move(tj)}});
  }
  j["templates"] = std::move(arr);
  return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

bool TransferTemplateStore::save_locked(std::string* err) {
  const std::string content = file_json_locked(items_);
  if (!write_all_file(path_, content)) {
    if (err) *err = "写入 " + path_ + " 失败";
    return false;
  }
  return true;
}

bool TransferTemplateStore::save(const std::string& name,
                                 const std::string& description,
                                 const std::string& template_json,
                                 std::string* err) {
  if (!valid_name(name)) {
    if (err) *err = "模板名非法（只允许字母/数字/_/-/.，长度 <= 64）";
    return false;
  }
  TransferTemplate parsed;
  std::string perr;
  if (!transfer_template_deserialize(template_json, &parsed, &perr)) {
    if (err) *err = "模板内容无效: " + perr;
    return false;
  }
  // 规范化后再落盘
  const std::string canonical = transfer_template_serialize(parsed);
  std::lock_guard<std::mutex> lk(mu_);
  bool updated = false;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (items_[i].name == name) {
      items_[i].description = description;
      items_[i].updated_at_ms = now_ms();
      items_[i].template_json = canonical;
      updated = true;
      break;
    }
  }
  if (!updated) {
    Entry e;
    e.name = name;
    e.description = description;
    e.updated_at_ms = now_ms();
    e.template_json = canonical;
    items_.push_back(std::move(e));
  }
  return save_locked(err);
}

bool TransferTemplateStore::get(const std::string& name,
                                std::string* template_json,
                                std::string* description,
                                uint64_t* updated_at_ms) const {
  std::lock_guard<std::mutex> lk(mu_);
  for (size_t i = 0; i < items_.size(); ++i) {
    if (items_[i].name != name) continue;
    if (template_json) *template_json = items_[i].template_json;
    if (description) *description = items_[i].description;
    if (updated_at_ms) *updated_at_ms = items_[i].updated_at_ms;
    return true;
  }
  return false;
}

bool TransferTemplateStore::remove(const std::string& name, bool* removed,
                                   std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  bool found = false;
  for (auto it = items_.begin(); it != items_.end(); ++it) {
    if (it->name == name) {
      items_.erase(it);
      found = true;
      break;
    }
  }
  if (removed) *removed = found;
  if (found) return save_locked(err);
  return true;
}

std::vector<TransferTemplateStore::Summary> TransferTemplateStore::list() const {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<Summary> out;
  for (size_t i = 0; i < items_.size(); ++i) {
    Summary s;
    s.name = items_[i].name;
    s.description = items_[i].description;
    s.updated_at_ms = items_[i].updated_at_ms;
    TransferTemplate t;
    if (transfer_template_deserialize(items_[i].template_json, &t, nullptr)) {
      s.source_schema = t.source_schema;
      s.target_schema = t.target_schema;
      s.source_backend = t.source_backend;
      s.target_backend = t.target_backend;
      s.tables_count = t.tables.size();
      s.mask_enabled = t.mask_enabled;
    }
    out.push_back(std::move(s));
  }
  return out;
}

}  // namespace uvcat
