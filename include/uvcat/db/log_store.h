#pragma once
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

struct LogEntry {
  long long id = 0;
  std::string ts;
  std::string category;   ///< sql / error / exception
  bool ok = true;
  std::string sql;        ///< 原始执行 SQL（不截断）
  std::string error;
  std::string code;
  long long elapsed_ms = 0;
  std::string connection_id;
  std::string schema;
  std::string actor;
  std::string action;
  std::string detail;
  std::string source;
};

struct LogSettings {
  bool sql_enabled = false;
  bool error_enabled = true;
  bool exception_enabled = true;
  int retention_days = 180;
};

struct LogFilter {
  std::string category;
  std::string keyword;
  std::string connection_id;
  std::string action;
  bool has_ok = false;
  bool ok = true;
  bool sql_only = false;
  long long before_id = 0;
};

class LogStore {
 public:
  explicit LogStore(const std::string& data_dir);
  ~LogStore();
  LogStore(const LogStore&) = delete;
  LogStore& operator=(const LogStore&) = delete;

  bool load(std::string* err);
  void record(LogEntry* entry);
  bool get(long long id, LogEntry* out) const;
  std::vector<LogEntry> list(const LogFilter& f, size_t limit,
                             bool* has_more = nullptr,
                             size_t* total = nullptr);
  bool clear(const std::string& category, std::string* err,
             size_t* removed = nullptr);
  LogSettings settings() const;
  bool set_settings(const LogSettings& s, std::string* err);
  size_t prune_expired();
  void prune_if_due();
  /// 磁盘文件被外部删除后清空内存条目（不触碰文件），后续写入会重建文件。
  void forget_file();
  std::string path() const { return path_; }
  std::string settings_path() const { return settings_path_; }
  size_t size() const;
  long long last_prune_ms() const;

 private:
  void prune_locked(long long now_ms);
  bool rewrite_locked(std::string* err);
  bool save_settings_locked(std::string* err);

  mutable std::mutex mu_;
  std::string path_;
  std::string settings_path_;
  std::vector<LogEntry> entries_;
  long long next_id_ = 1;
  LogSettings settings_;
  long long last_prune_ms_ = 0;
};

}  // namespace uvcat
