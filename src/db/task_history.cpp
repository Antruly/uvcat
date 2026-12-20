/**
 * 任务运行历史实现 —— 见 include/uvcat/db/task_history.h。
 *
 * 与 query_history.cpp 同一套做法：JSON Lines、追加写、0600、启动时从文件
 * 尾部倒读最后 capacity 行、id = 行起始偏移 + 1。区别是记录体是任务运行
 * （task_id / kind / status / source），过滤维度也只有任务、状态、触发方式。
 *
 * 额外一条：文件超过 kCompactBytes（8 MiB）时，load() 会把最后 capacity
 * 行原子重写成新文件。任务历史是纯运维记录，没有查询历史那样强的「保留
 * 全部」需求，压实后 `id` 仍然单调（取新文件里的偏移，再用 next_id_ 兜底）。
 */
#include "uvcat/db/task_history.h"
#include "uvcat/fs_compat.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

using json = nlohmann::json;

constexpr uint64_t kCompactBytes = 8 * 1024 * 1024;
constexpr size_t kMaxLineBytes = 1024 * 1024;   ///< 单行上限：超出按坏行丢弃

std::string now_iso8601_ms() {
  const auto now = std::chrono::system_clock::now();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      now.time_since_epoch()) % 1000;
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[64];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                tm.tm_min, tm.tm_sec, static_cast<int>(ms.count()));
  return buf;
}

std::string str_field(const json& o, const char* key) {
  auto it = o.find(key);
  if (it == o.end() || !it->is_string()) return {};
  return it->get<std::string>();
}

bool json_to_record(const json& o, TaskRunRecord* r) {
  if (!o.is_object()) return false;
  if (!o.contains("ts") || !str_field(o, "ts").size()) return false;
  r->ts = str_field(o, "ts");
  auto idit = o.find("id");
  if (idit != o.end() && idit->is_number_unsigned())
    r->id = idit->get<uint64_t>();
  auto dit = o.find("duration_ms");
  if (dit != o.end() && dit->is_number_unsigned())
    r->duration_ms = dit->get<uint64_t>();
  r->task_id = str_field(o, "task_id");
  r->task_name = str_field(o, "task_name");
  r->kind = str_field(o, "kind");
  r->schema = str_field(o, "schema");
  r->status = str_field(o, "status");
  r->error = str_field(o, "error");
  r->source = str_field(o, "source");
  r->output = str_field(o, "output");
  return true;
}

/// 写一行并返回它的稳定 id（行起始偏移 + 1）。失败时写 stderr 并回退。
bool append_line(const std::string& path, const std::string& line,
                 uint64_t* id_out, uint64_t fallback_id) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
  if (fd < 0) {
    std::fprintf(stderr, "uvcat: task_runs.jsonl 打开失败: %s\n",
                 std::strerror(errno));
    *id_out = fallback_id;
    return false;
  }
  const off_t off = ::lseek(fd, 0, SEEK_END);
  *id_out = off >= 0 ? static_cast<uint64_t>(off) + 1 : fallback_id;
  size_t written = 0;
  while (written < line.size()) {
    const ssize_t n = ::write(fd, line.data() + written, line.size() - written);
    if (n <= 0) {
      std::fprintf(stderr, "uvcat: task_runs.jsonl 写入失败: %s\n",
                   std::strerror(errno));
      break;
    }
    written += static_cast<size_t>(n);
  }
  ::close(fd);
  return written == line.size();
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
  ::close(fd);
  ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), path.c_str()) != 0) {
    if (err) *err = "rename 到 " + path + " 失败: " + std::strerror(errno);
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

}  // namespace

TaskHistory::TaskHistory(std::string data_dir, size_t capacity)
    : data_dir_(std::move(data_dir)), capacity_(capacity) {
  uvcat::fs::create_directories(data_dir_);
  path_ = data_dir_ + "/task_runs.jsonl";
}

std::string TaskHistory::to_json(const TaskRunRecord& r) {
  json o;
  o["ts"] = r.ts.empty() ? now_iso8601_ms() : r.ts;
  o["duration_ms"] = r.duration_ms;
  o["task_id"] = r.task_id;
  o["task_name"] = r.task_name;
  o["kind"] = r.kind;
  o["schema"] = r.schema;
  o["status"] = r.status;
  if (!r.error.empty()) o["error"] = r.error;
  o["source"] = r.source.empty() ? "timer" : r.source;
  if (!r.output.empty()) o["output"] = r.output;
  return o.dump();
}

bool TaskHistory::load(std::string* warn) {
  const int fd = ::open(path_.c_str(), O_RDONLY);
  if (fd < 0) {
    if (errno == ENOENT) return true;  // 首次启动
    return false;
  }
  struct stat st;
  if (::fstat(fd, &st) != 0) {
    ::close(fd);
    return false;
  }
  const uint64_t file_size = static_cast<uint64_t>(st.st_size);

  std::deque<TaskRunRecord> loaded;
  size_t bad = 0;
  constexpr uint64_t kChunk = 64 * 1024;

  if (capacity_ > 0 && file_size > 0) {
    std::string carry;
    uint64_t pos = file_size;
    bool at_start = false;

    auto emit_line = [&](uint64_t line_start, const std::string& text) {
      std::string line = text;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) return;
      if (line.size() > kMaxLineBytes) { ++bad; return; }
      TaskRunRecord r;
      bool good = false;
      try {
        good = json_to_record(json::parse(line), &r);
      } catch (const std::exception&) {
        good = false;
      }
      if (!good) { ++bad; return; }
      if (r.id == 0) r.id = line_start + 1;
      if (r.source.empty()) r.source = "timer";
      loaded.push_front(std::move(r));
    };

    while (pos > 0 && loaded.size() < capacity_) {
      const uint64_t want = std::min<uint64_t>(kChunk, pos);
      std::string chunk(static_cast<size_t>(want), '\0');
      const ssize_t got = ::pread(fd, &chunk[0], static_cast<size_t>(want),
                                  static_cast<off_t>(pos - want));
      if (got <= 0) break;
      chunk.resize(static_cast<size_t>(got));
      const uint64_t chunk_start = pos - static_cast<uint64_t>(got);
      pos = chunk_start;
      at_start = (pos == 0);

      size_t seg_end = chunk.size();
      size_t nl = chunk.rfind('\n');
      while (true) {
        if (nl == std::string::npos) {
          if (carry.size() + seg_end > kMaxLineBytes) {
            carry.clear();
            ++bad;
            break;
          }
          carry.insert(0, chunk.substr(0, seg_end));
          break;
        }
        const size_t tail_len = seg_end - (nl + 1);
        if (carry.size() + tail_len > kMaxLineBytes) {
          ++bad;
          carry.clear();
        } else {
          std::string tail = chunk.substr(nl + 1, tail_len);
          if (carry.empty()) {
            emit_line(chunk_start + nl + 1, tail);
          } else {
            tail += carry;
            emit_line(chunk_start + nl + 1, tail);
            carry.clear();
          }
        }
        if (loaded.size() >= capacity_) break;
        seg_end = nl;
        if (seg_end == 0) break;
        nl = chunk.rfind('\n', seg_end - 1);
      }
      if (at_start) {
        if (!carry.empty() && loaded.size() < capacity_) emit_line(0, carry);
        break;
      }
    }
  }
  ::close(fd);

  uint64_t max_id = 0;
  for (const auto& r : loaded) max_id = std::max(max_id, r.id);
  {
    std::lock_guard<std::mutex> lk(mu_);
    entries_ = std::move(loaded);
    next_id_ = std::max(file_size + 1, max_id + 1);
  }
  ::chmod(path_.c_str(), 0600);

  if (bad > 0 && warn) {
    *warn = path_ + ": 尾部扫描跳过 " + std::to_string(bad) +
            " 行无法解析的记录";
  }

  // 文件过大：把内存里最后 capacity 行压成新文件。纯运维记录，不需要
  // 无限保留历史；压实后 id 仍单调（用 next_id_ 兜底）。
  if (capacity_ > 0 && file_size > kCompactBytes) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<TaskRunRecord> keep(entries_.begin(), entries_.end());
    compact_locked(keep);
  }
  return true;
}

void TaskHistory::compact_locked(const std::vector<TaskRunRecord>& keep) {
  // 先分配新 id（按新文件里的行偏移），再写盘，最后替换内存。
  std::string content;
  std::deque<TaskRunRecord> fresh;
  uint64_t off = 0;
  for (const auto& r : keep) {
    TaskRunRecord c = r;
    c.id = off + 1;
    const std::string line = to_json(c) + "\n";
    content += line;
    off += static_cast<uint64_t>(line.size());
    fresh.push_back(std::move(c));
  }
  std::string err;
  if (!write_atomic_0600(path_, content, &err)) {
    std::fprintf(stderr, "uvcat: task_runs.jsonl 压实失败: %s\n", err.c_str());
    return;
  }
  entries_ = std::move(fresh);
  next_id_ = std::max(next_id_, off + 1);
}

void TaskHistory::record(TaskRunRecord rec) {
  if (capacity_ == 0) return;  // 显式关闭记录
  if (rec.ts.empty()) rec.ts = now_iso8601_ms();
  if (rec.source.empty()) rec.source = "timer";
  std::lock_guard<std::mutex> lk(mu_);
  const std::string line = TaskHistory::to_json(rec) + "\n";
  append_line(path_, line, &rec.id, next_id_);
  next_id_ = std::max(next_id_, rec.id + 1);
  entries_.push_back(std::move(rec));
  while (entries_.size() > capacity_) entries_.pop_front();
}

std::vector<TaskRunRecord> TaskHistory::list(const TaskRunFilter& f,
                                             bool* truncated) const {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<TaskRunRecord> out;
  if (truncated) *truncated = false;
  size_t skipped = 0;
  const size_t limit = f.limit ? f.limit : 50;
  for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
    if (!f.task_id.empty() && it->task_id != f.task_id) continue;
    if (!f.status.empty() && it->status != f.status) continue;
    if (!f.source.empty() && it->source != f.source) continue;
    if (f.has_before_id && f.before_id > 0 && it->id >= f.before_id) continue;
    if (skipped < f.offset) { ++skipped; continue; }
    if (out.size() >= limit) {
      if (truncated) *truncated = true;
      break;
    }
    out.push_back(*it);
  }
  return out;
}

size_t TaskHistory::size() const {
  std::lock_guard<std::mutex> lk(mu_);
  return entries_.size();
}

void TaskHistory::forget_file() {
  std::lock_guard<std::mutex> lk(mu_);
  entries_.clear();
  next_id_ = 0;
}

bool TaskHistory::clear() {
  std::lock_guard<std::mutex> lk(mu_);
  entries_.clear();
  next_id_ = 1;
  const int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) return false;
  ::close(fd);
  return true;
}

}  // namespace uvcat
