#include "uvcat/db/approval_store.h"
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
bool write_atomic_0600(const std::string& path, const std::string& content,
                       std::string* err) {
  const std::string tmp = path + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) { if (err) *err = std::string("打开临时文件失败: ") + std::strerror(errno); return false; }
  size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n <= 0) { if (err) *err = "写入失败"; ::close(fd); ::unlink(tmp.c_str()); return false; }
    off += static_cast<size_t>(n);
  }
  ::fsync(fd); ::close(fd); ::chmod(tmp.c_str(), 0600);
  if (::uvcat::fs::rename(tmp.c_str(), path.c_str()) != 0) { if (err) *err = "rename 失败"; ::unlink(tmp.c_str()); return false; }
  return true;
}
nlohmann::json to_json(const ApprovalRequest& r) {
  nlohmann::json j;
  j["id"] = r.id; j["ts"] = r.ts; j["requester"] = r.requester;
  j["requester_type"] = r.requester_type; j["api_key_name"] = r.api_key_name;
  j["connection_id"] = r.connection_id; j["schema"] = r.schema;
  j["sql"] = r.sql; j["reason"] = r.reason; j["risk"] = r.risk;
  j["guard_rule"] = r.guard_rule; j["status"] = r.status;
  j["approver"] = r.approver; j["note"] = r.note;
  j["created_at_ms"] = r.created_at_ms; j["decided_at_ms"] = r.decided_at_ms;
  j["executed_at_ms"] = r.executed_at_ms; j["result_summary"] = r.result_summary;
  j["error"] = r.error;
  return j;
}
ApprovalRequest from_json(const nlohmann::json& j) {
  ApprovalRequest r;
  r.id = j.value("id", 0LL);
  r.ts = j.value("ts", "");
  r.requester = j.value("requester", "");
  r.requester_type = j.value("requester_type", "");
  r.api_key_name = j.value("api_key_name", "");
  r.connection_id = j.value("connection_id", "");
  r.schema = j.value("schema", "");
  r.sql = j.value("sql", "");
  r.reason = j.value("reason", "");
  r.risk = j.value("risk", "low");
  r.guard_rule = j.value("guard_rule", "");
  r.status = j.value("status", "pending");
  r.approver = j.value("approver", "");
  r.note = j.value("note", "");
  r.created_at_ms = j.value("created_at_ms", 0LL);
  r.decided_at_ms = j.value("decided_at_ms", 0LL);
  r.executed_at_ms = j.value("executed_at_ms", 0LL);
  r.result_summary = j.value("result_summary", "");
  r.error = j.value("error", "");
  return r;
}
}  // namespace

ApprovalStore::ApprovalStore(const std::string& data_dir)
    : path_(data_dir + "/approvals.json") {}
ApprovalStore::~ApprovalStore() = default;

bool ApprovalStore::load(std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  items_.clear();
  next_id_ = 1;
  std::ifstream in(path_, std::ios::binary);
  if (!in) { if (err) err->clear(); return true; }
  std::ostringstream ss; ss << in.rdbuf();
  const std::string text = ss.str();
  if (text.find_first_not_of(" \t\r\n") == std::string::npos) return true;
  try {
    nlohmann::json root = nlohmann::json::parse(text);
    if (root.is_object() && root.contains("approvals") && root["approvals"].is_array()) {
      for (const auto& item : root["approvals"]) {
        if (!item.is_object()) continue;
        ApprovalRequest r = from_json(item);
        if (r.id >= next_id_) next_id_ = r.id + 1;
        items_.push_back(std::move(r));
      }
    }
  } catch (const std::exception& e) {
    if (err) *err = std::string("approvals.json 不是合法 JSON: ") + e.what();
    return false;
  }
  ::chmod(path_.c_str(), 0600);
  return true;
}

bool ApprovalStore::save_locked(std::string* err) const {
  nlohmann::json root;
  root["version"] = 1;
  nlohmann::json arr = nlohmann::json::array();
  for (size_t i = 0; i < items_.size(); ++i) arr.push_back(to_json(items_[i]));
  root["approvals"] = std::move(arr);
  return write_atomic_0600(path_, root.dump(2) + "\n", err);
}

bool ApprovalStore::create(ApprovalRequest* req, std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  req->id = next_id_++;
  if (req->ts.empty()) req->ts = now_iso();
  if (req->created_at_ms == 0) req->created_at_ms = now_ms();
  if (req->status.empty()) req->status = "pending";
  items_.push_back(*req);
  return save_locked(err);
}
bool ApprovalStore::get(long long id, ApprovalRequest* out) const {
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& r : items_) {
    if (r.id == id) { if (out) *out = r; return true; }
  }
  return false;
}
bool ApprovalStore::update(const ApprovalRequest& req, std::string* err) {
  std::lock_guard<std::mutex> lk(mu_);
  for (auto& r : items_) {
    if (r.id == req.id) { r = req; return save_locked(err); }
  }
  if (err) *err = "审批记录不存在";
  return false;
}
std::vector<ApprovalRequest> ApprovalStore::list(const std::string& status) const {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<ApprovalRequest> out;
  for (size_t i = items_.size(); i > 0; --i) {
    if (!status.empty() && items_[i - 1].status != status) continue;
    out.push_back(items_[i - 1]);
  }
  return out;
}

}  // namespace uvcat
