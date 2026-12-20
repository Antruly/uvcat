/**
 * 收藏夹存储实现 —— 见 include/uvcat/db/favorite_store.h。
 *
 * JSON 用随 libuvcpp 一起提供的 nlohmann/json 单头文件；读盘时只取需要的
 * 字段，未知字段自然被忽略。写盘走 0600 + fsync + chmod + rename
 * （与 connection_store.cpp 的策略一致）。
 */
#include "uvcat/db/favorite_store.h"
#include "uvcat/fs_compat.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

using json = nlohmann::json;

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

std::string str_field(const json& obj, const char* key) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) return {};
  return it->get<std::string>();
}

unsigned port_field(const json& obj, const char* key) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_number_integer()) return 0;
  const long long n = it->get<long long>();
  if (n < 0 || n > 65535) return 0;
  return static_cast<unsigned>(n);
}

std::vector<std::string> tags_field(const json& obj, const char* key) {
  std::vector<std::string> out;
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_array()) return out;
  for (const auto& v : *it) {
    if (v.is_string()) out.push_back(v.get<std::string>());
  }
  return out;
}

/// 从 id 里取数字部分（"f12" -> 12）；不合法返回 0。
uint64_t id_number(const std::string& id) {
  if (id.size() < 2 || id[0] != 'f') return 0;
  try {
    return std::stoull(id.substr(1));
  } catch (...) {
    return 0;
  }
}

/// 名字去掉首尾空白；空白名字不允许保存。
std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

}  // namespace

FavoriteStore::FavoriteStore(std::string data_dir)
    : data_dir_(std::move(data_dir)) {
  path_ = data_dir_ + "/favorites.json";
}

bool FavoriteStore::load(std::string* err) {
  uvcat::fs::create_directories(data_dir_);

  std::ifstream f(path_);
  if (!f) return true;  // 首次启动，没有收藏

  std::stringstream ss;
  ss << f.rdbuf();
  const std::string text = ss.str();
  if (text.empty()) {
    std::lock_guard<std::mutex> lk(mu_);
    items_.clear();
    return true;
  }

  std::vector<Favorite> parsed;
  bool bad = false;
  std::string parse_err;
  try {
    const json root = json::parse(text);
    if (!root.is_object()) {
      bad = true;
      parse_err = "根节点不是对象";
    } else {
      auto it = root.find("favorites");
      if (it == root.end() || !it->is_array()) {
        bad = true;
        parse_err = "缺少 favorites 数组";
      } else {
        for (const auto& item : *it) {
          if (!item.is_object()) continue;
          Favorite fav;
          fav.id = str_field(item, "id");
          fav.name = str_field(item, "name");
          if (fav.id.empty() && fav.name.empty()) continue;  // 空记录跳过
          fav.kind = str_field(item, "kind");
          fav.host = str_field(item, "host");
          fav.port = port_field(item, "port");
          fav.user = str_field(item, "user");
          fav.database = str_field(item, "database");
          fav.tags = tags_field(item, "tags");
          parsed.push_back(std::move(fav));
        }
      }
    }
  } catch (const std::exception& e) {
    bad = true;
    parse_err = e.what();
  }

  if (bad) {
    // 坏 JSON：改名备份，按空列表继续。备份失败也不让服务起不来。
    const auto ts = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    const std::string backup = path_ + ".bad-" + std::to_string(ts);
    const bool moved_aside = uvcat::fs::rename(path_, backup);
    if (err) {
      *err = path_ + ": " + parse_err +
             (moved_aside ? "；已备份为 " + backup
                          : "；改名备份失败，原文件将被覆盖");
    }
    std::lock_guard<std::mutex> lk(mu_);
    items_ = std::move(parsed);
    return true;
  }

  uint64_t max_id = 0;
  for (const auto& fav : parsed) max_id = std::max(max_id, id_number(fav.id));
  {
    std::lock_guard<std::mutex> lk(mu_);
    items_ = std::move(parsed);
    next_id_ = max_id;
  }
  // 文件里没有口令，但仍按私密数据对待（用户可能放了内网地址）。
  ::chmod(path_.c_str(), 0600);
  return true;
}

std::string FavoriteStore::to_json_locked(
    const std::vector<Favorite>& items) {
  json root;
  root["version"] = 1;
  json arr = json::array();
  for (const auto& fav : items) {
    json o;
    o["id"] = fav.id;
    o["name"] = fav.name;
    o["kind"] = fav.kind;
    o["host"] = fav.host;
    o["port"] = fav.port;
    o["user"] = fav.user;
    o["database"] = fav.database;
    o["tags"] = fav.tags;
    arr.push_back(std::move(o));
  }
  root["favorites"] = std::move(arr);
  return root.dump(2) + "\n";
}

bool FavoriteStore::save_locked(std::string* err) {
  const std::string content = to_json_locked(items_);
  return write_atomic_0600(path_, content, err);
}

std::string FavoriteStore::add(Favorite fav, std::string* err) {
  std::string name = trim(fav.name);
  if (name.empty()) {
    if (err) *err = "name 不能为空";
    return std::string();
  }
  fav.name = name;
  std::lock_guard<std::mutex> lk(mu_);
  fav.id = "f" + std::to_string(++next_id_);
  items_.push_back(fav);
  std::string werr;
  if (!save_locked(&werr)) {
    // 落盘失败时回滚内存，避免「返回了 id 但重启后消失」。
    items_.pop_back();
    --next_id_;
    if (err) *err = werr;
    return std::string();
  }
  return fav.id;
}

bool FavoriteStore::remove(const std::string& id) {
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = items_.begin(); it != items_.end(); ++it) {
    if (it->id != id) continue;
    Favorite removed = *it;
    const size_t idx = static_cast<size_t>(it - items_.begin());
    items_.erase(it);
    std::string werr;
    if (!save_locked(&werr)) {
      // 落盘失败时把删掉的放回去，保持内存与磁盘一致。
      items_.insert(items_.begin() + static_cast<std::ptrdiff_t>(idx),
                    std::move(removed));
      return false;
    }
    return true;
  }
  return false;
}

std::vector<Favorite> FavoriteStore::list() const {
  std::lock_guard<std::mutex> lk(mu_);
  return items_;
}

}  // namespace uvcat
