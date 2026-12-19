#pragma once
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

struct AuditEntry {
  long long id = 0;
  std::string ts;
  std::string actor;      ///< username / apikey:name / local
  std::string actor_type; ///< user / api_key / local
  std::string action;     ///< query / mcp_query / export / backup / approval_request / approval_execute / guard_blocked / login / logout / config / ...
  std::string connection_id;
  std::string schema;
  std::string sql;
  bool ok = true;
  std::string code;
  std::string error;
  long long elapsed_ms = 0;
  std::string detail;
};

struct AuditFilter {
  std::string actor, action, connection_id, code;
  bool has_ok = false;
  bool ok = true;
  long long before_id = 0;  ///< < before_id，0 = 不限
};

class AuditStore {
 public:
  explicit AuditStore(const std::string& data_dir);
  ~AuditStore();
  AuditStore(const AuditStore&) = delete;
  AuditStore& operator=(const AuditStore&) = delete;

  bool load(std::string* err);
  bool record(AuditEntry* entry);
  bool get(long long id, AuditEntry* out) const;
  std::vector<AuditEntry> list(const AuditFilter& f, size_t limit,
                               bool* has_more = nullptr) const;
  bool clear(std::string* err);
  /// 磁盘文件被外部删除后清空内存条目（不触碰文件），下次记录会重建文件。
  void forget_file();
  std::string path() const { return path_; }

 private:
  mutable std::mutex mu_;
  std::string path_;
  std::vector<AuditEntry> entries_;
  long long next_id_ = 1;
};

}  // namespace uvcat
