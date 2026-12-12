/**
 * 查询历史实现 —— 见 include/uvcat/db/query_history.h。
 *
 * 落盘格式为 JSON Lines：一行一条，追加写。读回时逐行解析，坏行跳过
 * （只计数并交给调用方记日志），不影响其余历史。文件权限在创建与读回后
 * 都收紧到 0600。
 */
#include "uvcat/db/query_history.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

/// 去掉尾部不完整的 UTF-8 序列：只在字符边界处截断。
size_t utf8_boundary(const std::string& s, size_t limit) {
  if (limit >= s.size()) return s.size();
  size_t cut = limit;
  // 回退到最后一个非续字节（0b10xxxxxx）之后
  while (cut > 0 &&
         (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) {
    --cut;
  }
  // 若切点前是一个多字节序列的首字节，且序列不完整，则整体丢弃
  if (cut > 0 && cut < s.size()) {
    const unsigned char lead = static_cast<unsigned char>(s[cut]);
    size_t need = 0;
    if ((lead & 0xE0) == 0xC0) need = 2;
    else if ((lead & 0xF0) == 0xE0) need = 3;
    else if ((lead & 0xF8) == 0xF0) need = 4;
    if (need > 0 && cut + need > limit) return cut;
  }
  return cut;
}

std::string str_or(const json& obj, const char* key,
                   const std::string& fallback = {}) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) return fallback;
  return it->get<std::string>();
}

uint64_t uint_or(const json& obj, const char* key, uint64_t fallback) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_number()) return fallback;
  const long long n = it->get<long long>();
  return n < 0 ? fallback : static_cast<uint64_t>(n);
}

bool bool_or(const json& obj, const char* key, bool fallback) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_boolean()) return fallback;
  return it->get<bool>();
}

json entry_to_json(const QueryHistoryEntry& e) {
  json o = json::object();
  o["ts"] = e.ts;
  o["connection_id"] = e.connection_id;
  if (!e.connection_name.empty()) o["connection_name"] = e.connection_name;
  o["sql"] = e.sql;
  o["elapsed_ms"] = e.elapsed_ms;
  o["ok"] = e.ok;
  if (!e.error.empty()) o["error"] = e.error;
  o["rows"] = e.rows;
  o["source"] = e.source;
  o["truncated"] = e.truncated;
  return o;
}

bool json_to_entry(const json& o, QueryHistoryEntry* e) {
  if (!o.is_object()) return false;
  e->ts = str_or(o, "ts");
  e->connection_id = str_or(o, "connection_id");
  e->connection_name = str_or(o, "connection_name");
  e->sql = str_or(o, "sql");
  e->elapsed_ms = uint_or(o, "elapsed_ms", 0);
  e->ok = bool_or(o, "ok", false);
  e->error = str_or(o, "error");
  e->rows = uint_or(o, "rows", 0);
  e->source = str_or(o, "source");
  e->truncated = bool_or(o, "truncated", false);
  return true;
}

}  // namespace

std::string QueryHistory::now_iso8601_ms() {
  const auto now = std::chrono::system_clock::now();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      now.time_since_epoch()) %
                  1000;
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[64];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                tm.tm_min, tm.tm_sec, static_cast<int>(ms.count()));
  return buf;
}

QueryHistory::QueryHistory(std::string data_dir, size_t capacity)
    : data_dir_(std::move(data_dir)), capacity_(capacity) {
  std::error_code ec;
  fs::create_directories(data_dir_, ec);
  path_ = data_dir_ + "/history.jsonl";
}

bool QueryHistory::load(std::string* warn) {
  std::ifstream f(path_);
  if (!f) return true;  // 首次启动

  size_t bad = 0;
  size_t first_bad_line = 0;
  size_t lineno = 0;
  std::deque<QueryHistoryEntry> loaded;
  std::string line;
  while (std::getline(f, line)) {
    ++lineno;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    QueryHistoryEntry e;
    bool good = false;
    try {
      const json o = json::parse(line);
      good = json_to_entry(o, &e);
    } catch (const std::exception&) {
      good = false;
    }
    if (!good) {
      if (bad == 0) first_bad_line = lineno;
      ++bad;
      continue;
    }
    loaded.push_back(std::move(e));
    // 只保留最后 capacity 条；capacity==0 时不保留
    while (loaded.size() > capacity_) loaded.pop_front();
  }

  {
    std::lock_guard<std::mutex> lk(mu_);
    entries_ = std::move(loaded);
  }
  ::chmod(path_.c_str(), 0600);

  if (bad > 0 && warn) {
    *warn = path_ + ": 跳过 " + std::to_string(bad) + " 行无法解析的记录（首行 " +
            std::to_string(first_bad_line) + "）";
  }
  return true;
}

void QueryHistory::truncate_sql(QueryHistoryEntry* e) {
  if (e->sql.size() <= kMaxSqlBytes) return;
  const size_t cut = utf8_boundary(e->sql, kMaxSqlBytes);
  e->sql.resize(cut);
  e->truncated = true;
}

void QueryHistory::append_locked(const QueryHistoryEntry& e) {
  const std::string line = entry_to_json(e).dump() + "\n";
  const int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
  if (fd < 0) {
    std::fprintf(stderr, "uvcat: history.jsonl 打开失败: %s\n",
                 std::strerror(errno));
    return;
  }
  size_t off = 0;
  while (off < line.size()) {
    const ssize_t n = ::write(fd, line.data() + off, line.size() - off);
    if (n <= 0) {
      std::fprintf(stderr, "uvcat: history.jsonl 写入失败: %s\n",
                   std::strerror(errno));
      break;
    }
    off += static_cast<size_t>(n);
  }
  ::close(fd);
}

void QueryHistory::record(QueryHistoryEntry entry) {
  if (capacity_ == 0) return;  // 显式关闭记录
  truncate_sql(&entry);
  std::lock_guard<std::mutex> lk(mu_);
  entries_.push_back(std::move(entry));
  while (entries_.size() > capacity_) entries_.pop_front();
  append_locked(entries_.back());
}

std::vector<QueryHistoryRow> QueryHistory::list(size_t limit, size_t offset,
                                                bool ok_only,
                                                size_t* total) const {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<QueryHistoryRow> out;
  size_t matched = 0;
  size_t skipped = 0;
  size_t index = 0;  // 完整倒序列表里的下标
  for (auto it = entries_.rbegin(); it != entries_.rend(); ++it, ++index) {
    if (ok_only && !it->ok) continue;
    ++matched;
    if (skipped < offset) {
      ++skipped;
      continue;
    }
    if (out.size() >= limit) continue;  // 仍需数完 total
    out.push_back(QueryHistoryRow{index, *it});
  }
  if (total) *total = matched;
  return out;
}

bool QueryHistory::at(size_t index_from_newest, QueryHistoryEntry* out) const {
  std::lock_guard<std::mutex> lk(mu_);
  if (index_from_newest >= entries_.size()) return false;
  if (out) *out = entries_[entries_.size() - 1 - index_from_newest];
  return true;
}

size_t QueryHistory::clear() {
  std::lock_guard<std::mutex> lk(mu_);
  const size_t n = entries_.size();
  entries_.clear();
  const int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd >= 0) {
    ::close(fd);
  } else {
    std::fprintf(stderr, "uvcat: history.jsonl 清空失败: %s\n",
                 std::strerror(errno));
  }
  return n;
}

size_t QueryHistory::size() const {
  std::lock_guard<std::mutex> lk(mu_);
  return entries_.size();
}

}  // namespace uvcat
