#pragma once
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {

struct ApprovalRequest {
  long long id = 0;
  std::string ts;
  std::string requester;
  std::string requester_type;  ///< user / api_key / local
  std::string api_key_name;
  std::string connection_id;
  std::string schema;
  std::string sql;
  std::string reason;
  std::string risk;            ///< low / medium / high / critical
  std::string guard_rule;
  std::string status;          ///< pending / approved / rejected / executed / failed
  std::string approver;
  std::string note;
  long long created_at_ms = 0;
  long long decided_at_ms = 0;
  long long executed_at_ms = 0;
  std::string result_summary;
  std::string error;
};

class ApprovalStore {
 public:
  explicit ApprovalStore(const std::string& data_dir);
  ~ApprovalStore();
  ApprovalStore(const ApprovalStore&) = delete;
  ApprovalStore& operator=(const ApprovalStore&) = delete;

  bool load(std::string* err);
  bool create(ApprovalRequest* req, std::string* err);
  bool get(long long id, ApprovalRequest* out) const;
  bool update(const ApprovalRequest& req, std::string* err);
  std::vector<ApprovalRequest> list(const std::string& status) const;
  std::string path() const { return path_; }

 private:
  bool save_locked(std::string* err) const;
  mutable std::mutex mu_;
  std::string path_;
  std::vector<ApprovalRequest> items_;
  long long next_id_ = 1;
};

}  // namespace uvcat
