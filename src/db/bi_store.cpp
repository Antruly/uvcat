/**
 * BI 图表 / 仪表板持久化实现 —— 见 include/uvcat/db/bi_store.h。
 */
#include "uvcat/db/bi_store.h"
#include "uvcat/fs_compat.h"

#include <cerrno>
#include <chrono>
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
      ::close(fd);
      ::unlink(tmp.c_str());
      return false;
    }
    off += static_cast<size_t>(n);
  }
  if (::fsync(fd) != 0) {
    if (err) *err = "fsync " + tmp + " 失败: " + std::strerror(errno);
    ::close(fd);
    ::unlink(tmp.c_str());
    return false;
  }
  if (::close(fd) != 0) {
    if (err) *err = "关闭 " + tmp + " 失败: " + std::strerror(errno);
    ::unlink(tmp.c_str());
    return false;
  }
  if (::chmod(tmp.c_str(), 0600) != 0) {
    if (err) *err = "chmod " + tmp + " 失败: " + std::strerror(errno);
    ::unlink(tmp.c_str());
    return false;
  }
  if (::uvcat::fs::rename(tmp.c_str(), path.c_str()) != 0) {
    if (err) *err = "rename 到 " + path + " 失败: " + std::strerror(errno);
    ::unlink(tmp.c_str());
    return false;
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

BiStore::BiStore(const std::string& data_dir)
    : path_(data_dir + "/bi.json") {}

BiStore::~BiStore() = default;

bool BiStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  items_.clear();
  std::ifstream in(path_, std::ios::binary);
  if (!in) {
    if (err) err->clear();
    return true;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  if (trim(text).empty()) return true;
  json root;
  try {
    root = json::parse(text);
  } catch (const std::exception& e) {
    if (err) *err = std::string("bi.json 不是合法 JSON: ") + e.what();
    return false;
  }
  if (!root.is_object() || !root.contains("items") || !root["items"].is_array()) {
    if (err) *err = "bi.json 缺少 items 数组";
    return false;
  }
  for (const auto& item : root["items"]) {
    if (!item.is_object()) continue;
    StoredBiItem b;
    auto kit = item.find("kind");
    auto nit = item.find("name");
    auto sit = item.find("spec");
    if (kit == item.end() || !kit->is_string() ||
        nit == item.end() || !nit->is_string())
      continue;
    b.kind = trim(kit->get<std::string>());
    b.name = trim(nit->get<std::string>());
    if (!valid_kind(b.kind) || b.name.empty()) continue;
    b.spec = (sit != item.end()) ? *sit : json::object();
    if (!b.spec.is_object()) b.spec = json::object();
    auto uit = item.find("updated_at_ms");
    if (uit != item.end() && uit->is_number()) b.updated_at_ms = uit->get<long long>();
    items_.push_back(std::move(b));
  }
  ::chmod(path_.c_str(), 0600);
  return true;
}

bool BiStore::save_locked(std::string* err) const {
  json root;
  root["version"] = 1;
  json arr = json::array();
  for (const auto& b : items_) {
    json o;
    o["kind"] = b.kind;
    o["name"] = b.name;
    o["spec"] = b.spec;
    o["updated_at_ms"] = b.updated_at_ms;
    arr.push_back(std::move(o));
  }
  root["items"] = std::move(arr);
  return write_atomic_0600(path_, root.dump(2) + "\n", err);
}

bool BiStore::upsert(const std::string& kind, const std::string& name,
                     const nlohmann::json& spec, std::string* err) {
  const std::string k = trim(kind);
  const std::string n = trim(name);
  if (!valid_kind(k)) {
    if (err) *err = "kind 只支持 charts / dashboards";
    return false;
  }
  if (n.empty()) {
    if (err) *err = "name 不能为空";
    return false;
  }
  if (!spec.is_object()) {
    if (err) *err = "spec 必须是 JSON 对象";
    return false;
  }
  std::lock_guard<std::mutex> lk(mu_);
  const long long ts = now_ms();
  bool found = false;
  for (auto& b : items_) {
    if (b.kind == k && b.name == n) {
      b.spec = spec;
      b.updated_at_ms = ts;
      found = true;
      break;
    }
  }
  if (!found) {
    StoredBiItem b;
    b.kind = k;
    b.name = n;
    b.spec = spec;
    b.updated_at_ms = ts;
    items_.push_back(std::move(b));
  }
  return save_locked(err);
}

bool BiStore::get(const std::string& kind, const std::string& name,
                  nlohmann::json* spec, long long* updated_at_ms) const {
  const std::string k = trim(kind);
  const std::string n = trim(name);
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& b : items_) {
    if (b.kind == k && b.name == n) {
      if (spec) *spec = b.spec;
      if (updated_at_ms) *updated_at_ms = b.updated_at_ms;
      return true;
    }
  }
  return false;
}

std::vector<StoredBiItem> BiStore::list(const std::string& kind) const {
  const std::string k = trim(kind);
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<StoredBiItem> out;
  for (const auto& b : items_)
    if (k.empty() || b.kind == k) out.push_back(b);
  return out;
}

bool BiStore::remove(const std::string& kind, const std::string& name,
                     bool* removed, std::string* err) {
  const std::string k = trim(kind);
  const std::string n = trim(name);
  if (!valid_kind(k)) {
    if (err) *err = "kind 只支持 charts / dashboards";
    return false;
  }
  if (n.empty()) {
    if (err) *err = "name 不能为空";
    return false;
  }
  std::lock_guard<std::mutex> lk(mu_);
  bool did = false;
  for (auto it = items_.begin(); it != items_.end();) {
    if (it->kind == k && it->name == n) {
      it = items_.erase(it);
      did = true;
    } else ++it;
  }
  if (removed) *removed = did;
  if (!did) return true;
  return save_locked(err);
}

}  // namespace uvcat
