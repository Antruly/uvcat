#include "uvcat/db/mask_template_store.h"
#include "uvcat/fs_compat.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace uvcat {
namespace {
using json = nlohmann::json;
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
  if (fd < 0) {
    if (err) *err = "打开 " + tmp + " 失败: " + std::strerror(errno);
    return false;
  }
  size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n <= 0) {
      if (err) *err = "写 " + tmp + " 失败: " + std::strerror(errno);
      ::close(fd); ::unlink(tmp.c_str()); return false;
    }
    off += static_cast<size_t>(n);
  }
  if (::fsync(fd) != 0 || ::close(fd) != 0) {
    if (err) *err = "写盘失败: " + std::string(std::strerror(errno));
    ::unlink(tmp.c_str()); return false;
  }
  ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), path.c_str()) != 0) {
    if (err) *err = "rename 失败: " + std::string(std::strerror(errno));
    ::unlink(tmp.c_str()); return false;
  }
  return true;
}
std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}
}  // namespace

MaskTemplateStore::MaskTemplateStore(const std::string& data_dir)
    : path_(data_dir + "/mask_templates.json") {}
MaskTemplateStore::~MaskTemplateStore() = default;

bool MaskTemplateStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  items_.clear();
  std::ifstream in(path_, std::ios::binary);
  if (!in) { if (err) err->clear(); return true; }
  std::ostringstream ss; ss << in.rdbuf();
  const std::string text = ss.str();
  if (trim(text).empty()) return true;
  json root;
  try { root = json::parse(text); }
  catch (const std::exception& e) {
    if (err) *err = std::string("mask_templates.json 不是合法 JSON: ") + e.what();
    return false;
  }
  if (!root.is_object() || !root.contains("templates") ||
      !root["templates"].is_array()) {
    if (err) *err = "mask_templates.json 缺少 templates 数组";
    return false;
  }
  for (const auto& item : root["templates"]) {
    if (!item.is_object()) continue;
    auto nit = item.find("name");
    if (nit == item.end() || !nit->is_string() || trim(nit->get<std::string>()).empty())
      continue;
    MaskTemplateRecord p;
    p.name = trim(nit->get<std::string>());
    auto sit = item.find("spec");
    p.spec = (sit != item.end() && sit->is_object()) ? *sit : json::object();
    auto uit = item.find("updated_at_ms");
    if (uit != item.end() && uit->is_number()) p.updated_at_ms = uit->get<long long>();
    items_.push_back(std::move(p));
  }
  ::chmod(path_.c_str(), 0600);
  return true;
}

bool MaskTemplateStore::save_locked(std::string* err) const {
  json root;
  root["version"] = 1;
  json arr = json::array();
  for (const auto& p : items_) {
    json o;
    o["name"] = p.name;
    o["spec"] = p.spec;
    o["updated_at_ms"] = p.updated_at_ms;
    arr.push_back(std::move(o));
  }
  root["templates"] = std::move(arr);
  return write_atomic_0600(path_, root.dump(2) + "\n", err);
}

bool MaskTemplateStore::upsert(const std::string& name, const nlohmann::json& spec,
                               std::string* err) {
  const std::string n = trim(name);
  if (n.empty()) { if (err) *err = "模板名不能为空"; return false; }
  if (!spec.is_object()) { if (err) *err = "模板 spec 必须是 JSON 对象"; return false; }
  std::lock_guard<std::mutex> lk(mu_);
  const long long ts = now_ms();
  bool found = false;
  for (auto& p : items_) {
    if (p.name == n) { p.spec = spec; p.updated_at_ms = ts; found = true; break; }
  }
  if (!found) {
    MaskTemplateRecord p; p.name = n; p.spec = spec; p.updated_at_ms = ts;
    items_.push_back(std::move(p));
  }
  return save_locked(err);
}

bool MaskTemplateStore::get(const std::string& name, nlohmann::json* spec,
                            long long* updated_at_ms) const {
  const std::string n = trim(name);
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& p : items_) {
    if (p.name == n) {
      if (spec) *spec = p.spec;
      if (updated_at_ms) *updated_at_ms = p.updated_at_ms;
      return true;
    }
  }
  return false;
}

std::vector<MaskTemplateRecord> MaskTemplateStore::list() const {
  std::lock_guard<std::mutex> lk(mu_);
  return items_;
}

bool MaskTemplateStore::remove(const std::string& name, bool* removed,
                               std::string* err) {
  const std::string n = trim(name);
  if (removed) *removed = false;
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = items_.begin(); it != items_.end(); ++it) {
    if (it->name == n) {
      items_.erase(it);
      if (removed) *removed = true;
      return save_locked(err);
    }
  }
  return save_locked(err);
}

}  // namespace uvcat
