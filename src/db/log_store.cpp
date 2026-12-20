#include "uvcat/db/log_store.h"
#include "uvcat/fs_compat.h"

#include <algorithm>
#include <cctype>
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
long long now_ms() {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}
std::string iso_from_ms(long long ms) {
  const time_t sec = static_cast<time_t>(ms / 1000);
  std::tm tm{};
  gmtime_r(&sec, &tm);
  char b[64];
  std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S", &tm);
  char out[80];
  std::snprintf(out, sizeof out, "%s.%03lldZ", b, ms % 1000);
  return out;
}
std::string now_iso() { return iso_from_ms(now_ms()); }
std::string lower(const std::string& s) {
  std::string out = s;
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}
nlohmann::json to_json(const LogEntry& e) {
  nlohmann::json j;
  j["id"] = e.id;
  j["ts"] = e.ts;
  j["category"] = e.category;
  j["ok"] = e.ok;
  j["sql"] = e.sql;
  j["error"] = e.error;
  j["code"] = e.code;
  j["elapsed_ms"] = e.elapsed_ms;
  j["connection_id"] = e.connection_id;
  j["schema"] = e.schema;
  j["actor"] = e.actor;
  j["action"] = e.action;
  j["detail"] = e.detail;
  j["source"] = e.source;
  return j;
}
LogEntry from_json(const nlohmann::json& j) {
  LogEntry e;
  e.id = j.value("id", 0LL);
  e.ts = j.value("ts", "");
  e.category = j.value("category", "");
  e.ok = j.value("ok", true);
  e.sql = j.value("sql", "");
  e.error = j.value("error", "");
  e.code = j.value("code", "");
  e.elapsed_ms = j.value("elapsed_ms", 0LL);
  e.connection_id = j.value("connection_id", "");
  e.schema = j.value("schema", "");
  e.actor = j.value("actor", "");
  e.action = j.value("action", "");
  e.detail = j.value("detail", "");
  e.source = j.value("source", "");
  return e;
}
}  // namespace

LogStore::LogStore(const std::string& data_dir)
    : path_(data_dir + "/logs.jsonl"),
      settings_path_(data_dir + "/logs_settings.json") {}
LogStore::~LogStore() = default;

bool LogStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  settings_ = LogSettings();
  {
    std::ifstream in(settings_path_, std::ios::binary);
    if (in) {
      std::string txt((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
      nlohmann::json j = nlohmann::json::parse(txt, nullptr, false);
      if (!j.is_discarded() && j.is_object()) {
        settings_.sql_enabled = j.value("sql_enabled", false);
        settings_.error_enabled = j.value("error_enabled", true);
        settings_.exception_enabled = j.value("exception_enabled", true);
        int days = j.value("retention_days", 180);
        if (days < 1) days = 1;
        if (days > 3650) days = 3650;
        settings_.retention_days = days;
      }
    } else {
      std::string serr;
      save_settings_locked(&serr);
    }
  }
  entries_.clear();
  next_id_ = 1;
  std::ifstream in(path_, std::ios::binary);
  if (in) {
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty()) continue;
      try {
        nlohmann::json j = nlohmann::json::parse(line);
        LogEntry e = from_json(j);
        if (e.id <= 0) e.id = next_id_;
        if (e.id >= next_id_) next_id_ = e.id + 1;
        entries_.push_back(std::move(e));
      } catch (...) {}
    }
    ::chmod(path_.c_str(), 0600);
  }
  last_prune_ms_ = now_ms();
  prune_locked(last_prune_ms_);
  if (err) err->clear();
  return true;
}

void LogStore::record(LogEntry* entry) {
  if (!entry) return;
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
  const long long now = now_ms();
  if (last_prune_ms_ == 0 || now - last_prune_ms_ >= 3600LL * 1000LL) {
    last_prune_ms_ = now;
    prune_locked(now);
  }
}

bool LogStore::get(long long id, LogEntry* out) const {
  std::lock_guard<std::mutex> lk(mu_);
  for (size_t i = entries_.size(); i > 0; --i) {
    if (entries_[i - 1].id == id) {
      if (out) *out = entries_[i - 1];
      return true;
    }
  }
  return false;
}

std::vector<LogEntry> LogStore::list(const LogFilter& f, size_t limit,
                                     bool* has_more, size_t* total) {
  prune_if_due();
  std::lock_guard<std::mutex> lk(mu_);
  if (limit == 0) limit = 200;
  if (limit > 1000) limit = 1000;
  const std::string kw = lower(f.keyword);
  std::vector<LogEntry> out;
  size_t total_match = 0;
  for (size_t i = entries_.size(); i > 0; --i) {
    const LogEntry& e = entries_[i - 1];
    if (f.before_id > 0 && e.id >= f.before_id) continue;
    if (!f.category.empty() && e.category != f.category) continue;
    if (!f.connection_id.empty() && e.connection_id != f.connection_id) continue;
    if (!f.action.empty() && e.action != f.action) continue;
    if (f.has_ok && e.ok != f.ok) continue;
    if (f.sql_only && e.sql.empty()) continue;
    if (!kw.empty()) {
      const std::string hay = lower(e.sql + "\n" + e.error + "\n" + e.detail + "\n" +
                                    e.action + "\n" + e.actor + "\n" + e.source + "\n" +
                                    e.schema + "\n" + e.connection_id + "\n" + e.code);
      if (hay.find(kw) == std::string::npos) continue;
    }
    ++total_match;
    if (out.size() < limit) out.push_back(e);
  }
  if (has_more) *has_more = total_match > out.size();
  if (total) *total = total_match;
  return out;
}

bool LogStore::rewrite_locked(std::string* err) {
  const std::string tmp = path_ + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    if (err) *err = "无法写入日志文件: " + std::string(std::strerror(errno));
    return false;
  }
  bool ok = true;
  for (const auto& e : entries_) {
    const std::string line = to_json(e).dump(-1, ' ', false,
                                            nlohmann::json::error_handler_t::replace) + "\n";
    size_t off = 0;
    while (off < line.size()) {
      const ssize_t n = ::write(fd, line.data() + off, line.size() - off);
      if (n <= 0) { ok = false; break; }
      off += static_cast<size_t>(n);
    }
    if (!ok) break;
  }
  ::close(fd);
  if (!ok) {
    ::unlink(tmp.c_str());
    if (err) *err = "写入日志文件失败";
    return false;
  }
  ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), path_.c_str()) != 0) {
    ::unlink(tmp.c_str());
    if (err) *err = "替换日志文件失败: " + std::string(std::strerror(errno));
    return false;
  }
  if (err) err->clear();
  return true;
}

void LogStore::forget_file() {
  std::lock_guard<std::mutex> lk(mu_);
  entries_.clear();
  next_id_ = 1;
}

bool LogStore::clear(const std::string& category, std::string* err,
                     size_t* removed) {
  std::lock_guard<std::mutex> lk(mu_);
  const size_t before = entries_.size();
  if (category.empty()) {
    entries_.clear();
    next_id_ = 1;
  } else {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const LogEntry& e) {
                                    return e.category == category;
                                  }),
                   entries_.end());
  }
  if (removed) *removed = before - entries_.size();
  return rewrite_locked(err);
}

LogSettings LogStore::settings() const {
  std::lock_guard<std::mutex> lk(mu_);
  return settings_;
}

bool LogStore::set_settings(const LogSettings& s, std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  LogSettings next = s;
  if (next.retention_days < 1) next.retention_days = 1;
  if (next.retention_days > 3650) next.retention_days = 3650;
  settings_ = next;
  if (!save_settings_locked(err)) return false;
  last_prune_ms_ = now_ms();
  prune_locked(last_prune_ms_);
  if (err) err->clear();
  return true;
}

bool LogStore::save_settings_locked(std::string* err) {
  nlohmann::json j;
  j["sql_enabled"] = settings_.sql_enabled;
  j["error_enabled"] = settings_.error_enabled;
  j["exception_enabled"] = settings_.exception_enabled;
  j["retention_days"] = settings_.retention_days;
  const std::string tmp = settings_path_ + ".tmp";
  std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (err) *err = "无法写入日志设置";
    return false;
  }
  out << j.dump(2) << "\n";
  out.close();
  if (!out) {
    if (err) *err = "写入日志设置失败";
    return false;
  }
  ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), settings_path_.c_str()) != 0) {
    if (err) *err = "保存日志设置失败: " + std::string(std::strerror(errno));
    return false;
  }
  return true;
}

void LogStore::prune_locked(long long now) {
  const long long cutoff = now - static_cast<long long>(settings_.retention_days) * 86400LL * 1000LL;
  const std::string cut_iso = iso_from_ms(cutoff);
  const size_t before = entries_.size();
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                [&](const LogEntry& e) {
                                  return !e.ts.empty() && e.ts < cut_iso;
                                }),
                 entries_.end());
  if (entries_.size() != before) rewrite_locked(nullptr);
}

size_t LogStore::prune_expired() {
  std::lock_guard<std::mutex> lk(mu_);
  const size_t before = entries_.size();
  last_prune_ms_ = now_ms();
  prune_locked(last_prune_ms_);
  return before - entries_.size();
}

void LogStore::prune_if_due() {
  const long long now = now_ms();
  std::lock_guard<std::mutex> lk(mu_);
  if (last_prune_ms_ == 0 || now - last_prune_ms_ >= 3600LL * 1000LL) {
    last_prune_ms_ = now;
    prune_locked(now);
  }
}

size_t LogStore::size() const {
  std::lock_guard<std::mutex> lk(mu_);
  return entries_.size();
}

long long LogStore::last_prune_ms() const {
  std::lock_guard<std::mutex> lk(mu_);
  return last_prune_ms_;
}

}  // namespace uvcat
