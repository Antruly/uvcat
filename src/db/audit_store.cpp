#include "uvcat/db/audit_store.h"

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
long long now_ms() {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}
std::string now_iso() {
  const long long ms = now_ms();
  const time_t sec = static_cast<time_t>(ms / 1000);
  std::tm tm{};
  gmtime_r(&sec, &tm);
  char b[64];
  std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S", &tm);
  char out[80];
  std::snprintf(out, sizeof out, "%s.%03lldZ", b, ms % 1000);
  return out;
}
nlohmann::json to_json(const AuditEntry& e) {
  nlohmann::json j;
  j["id"] = e.id;
  j["ts"] = e.ts;
  j["actor"] = e.actor;
  j["actor_type"] = e.actor_type;
  j["action"] = e.action;
  j["connection_id"] = e.connection_id;
  j["schema"] = e.schema;
  j["sql"] = e.sql;
  j["ok"] = e.ok;
  j["code"] = e.code;
  j["error"] = e.error;
  j["elapsed_ms"] = e.elapsed_ms;
  j["detail"] = e.detail;
  return j;
}
AuditEntry from_json(const nlohmann::json& j) {
  AuditEntry e;
  e.id = j.value("id", 0LL);
  e.ts = j.value("ts", "");
  e.actor = j.value("actor", "");
  e.actor_type = j.value("actor_type", "");
  e.action = j.value("action", "");
  e.connection_id = j.value("connection_id", "");
  e.schema = j.value("schema", "");
  e.sql = j.value("sql", "");
  e.ok = j.value("ok", true);
  e.code = j.value("code", "");
  e.error = j.value("error", "");
  e.elapsed_ms = j.value("elapsed_ms", 0LL);
  e.detail = j.value("detail", "");
  return e;
}
}  // namespace

AuditStore::AuditStore(const std::string& data_dir)
    : path_(data_dir + "/audit.jsonl") {}
AuditStore::~AuditStore() = default;

bool AuditStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  entries_.clear();
  next_id_ = 1;
  std::ifstream in(path_, std::ios::binary);
  if (!in) { if (err) err->clear(); return true; }
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    try {
      nlohmann::json j = nlohmann::json::parse(line);
      AuditEntry e = from_json(j);
      if (e.id <= 0) e.id = next_id_;
      if (e.id >= next_id_) next_id_ = e.id + 1;
      entries_.push_back(std::move(e));
    } catch (...) {}
  }
  ::chmod(path_.c_str(), 0600);
  return true;
}

bool AuditStore::record(AuditEntry* entry) {
  std::lock_guard<std::mutex> lk(mu_);
  entry->id = next_id_++;
  if (entry->ts.empty()) entry->ts = now_iso();
  const std::string line = to_json(*entry).dump(-1, ' ', false,
                                                nlohmann::json::error_handler_t::replace) + "\n";
  const int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
  if (fd >= 0) {
    size_t off = 0;
    while (off < line.size()) {
      const ssize_t n = ::write(fd, line.data() + off, line.size() - off);
      if (n <= 0) break;
      off += static_cast<size_t>(n);
    }
    ::close(fd);
    ::chmod(path_.c_str(), 0600);
  }
  entries_.push_back(*entry);
  return true;
}

bool AuditStore::get(long long id, AuditEntry* out) const {
  std::lock_guard<std::mutex> lk(mu_);
  for (size_t i = entries_.size(); i > 0; --i) {
    if (entries_[i - 1].id == id) { if (out) *out = entries_[i - 1]; return true; }
  }
  return false;
}

std::vector<AuditEntry> AuditStore::list(const AuditFilter& f, size_t limit,
                                         bool* has_more) const {
  std::lock_guard<std::mutex> lk(mu_);
  if (limit == 0) limit = 100;
  if (limit > 1000) limit = 1000;
  std::vector<AuditEntry> out;
  size_t total_match = 0;
  for (size_t i = entries_.size(); i > 0; --i) {
    const AuditEntry& e = entries_[i - 1];
    if (f.before_id > 0 && e.id >= f.before_id) continue;
    if (!f.actor.empty() && e.actor != f.actor) continue;
    if (!f.action.empty() && e.action != f.action) continue;
    if (!f.connection_id.empty() && e.connection_id != f.connection_id) continue;
    if (!f.code.empty() && e.code != f.code) continue;
    if (f.has_ok && e.ok != f.ok) continue;
    ++total_match;
    if (out.size() < limit) out.push_back(e);
  }
  if (has_more) *has_more = total_match > out.size();
  return out;
}

void AuditStore::forget_file() {
  std::lock_guard<std::mutex> lk(mu_);
  entries_.clear();
  next_id_ = 1;
}

bool AuditStore::clear(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  entries_.clear();
  next_id_ = 1;
  const int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    if (err) *err = "无法清空审计日志: " + std::string(std::strerror(errno));
    return false;
  }
  ::close(fd);
  ::chmod(path_.c_str(), 0600);
  return true;
}

}  // namespace uvcat
