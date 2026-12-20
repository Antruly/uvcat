#include "schedule.h"
#include "schedule_time.h"
#include "uvcat/fs_compat.h"

#include "uvcat/db/backup.h"
#include "uvcat/db/export.h"
#include "uvcat/db/import.h"
#include "uvcat/db/sync.h"
#include "uvcat/db/transfer.h"
#include "uvcat/db/transfer_template_store.h"
#include "uvcat/db/metadata.h"
#include "uvcat/db/native_backup.h"
#include "uvcat/db/session.h"
#include "uvcat/db/task_history.h"

#include <handle/uvcpp_loop.h>
#include <handle/uvcpp_timer.h>
#include <req/uvcpp_work.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace uvcat {

namespace {


std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n";  break;
      case '\r': out += "\\r";  break;
      case '\t': out += "\\t";  break;
      case '\b': out += "\\b";  break;
      case '\f': out += "\\f";  break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out;
}

int64_t now_epoch() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string iso_now() {
  const std::time_t t = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

// ---------------------------------------------------------------------------
// 简化 JSON 解析 —— schedules.json 的结构完全由本文件产生
// ---------------------------------------------------------------------------

struct JVal {
  enum class T { Null, Bool, Num, Str, Arr, Obj };
  T t = T::Null;
  bool b = false;
  long long num = 0;
  std::string str;
  std::vector<JVal> arr;
  std::vector<std::pair<std::string, JVal>> obj;

  const JVal* find(const std::string& key) const {
    for (const auto& kv : obj)
      if (kv.first == key) return &kv.second;
    return nullptr;
  }
  std::string str_or(const std::string& def = "") const {
    return t == T::Str ? str : def;
  }
  long long num_or(long long def) const { return t == T::Num ? num : def; }
  bool bool_or(bool def) const { return t == T::Bool ? b : def; }
};

class JsonParser {
 public:
  explicit JsonParser(const std::string& s) : s_(s) {}

  bool parse(JVal* out, std::string* err) {
    skip_ws();
    if (!value(out)) {
      if (err) *err = "JSON 解析失败（位置 " + std::to_string(pos_) + "）";
      return false;
    }
    skip_ws();
    if (pos_ != s_.size()) {
      if (err) *err = "JSON 末尾有多余内容（位置 " + std::to_string(pos_) + "）";
      return false;
    }
    return true;
  }

 private:
  void skip_ws() {
    while (pos_ < s_.size() &&
           (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' ||
            s_[pos_] == '\r'))
      ++pos_;
  }

  bool value(JVal* v) {
    skip_ws();
    if (pos_ >= s_.size()) return false;
    const char c = s_[pos_];
    if (c == '{') return object(v);
    if (c == '[') return array(v);
    if (c == '"') {
      v->t = JVal::T::Str;
      return string(&v->str);
    }
    if (c == 't' && s_.compare(pos_, 4, "true") == 0) {
      pos_ += 4;
      v->t = JVal::T::Bool;
      v->b = true;
      return true;
    }
    if (c == 'f' && s_.compare(pos_, 5, "false") == 0) {
      pos_ += 5;
      v->t = JVal::T::Bool;
      v->b = false;
      return true;
    }
    if (c == 'n' && s_.compare(pos_, 4, "null") == 0) {
      pos_ += 4;
      v->t = JVal::T::Null;
      return true;
    }
    return number(v);
  }

  bool number(JVal* v) {
    const size_t start = pos_;
    if (pos_ < s_.size() && (s_[pos_] == '-' || s_[pos_] == '+')) ++pos_;
    while (pos_ < s_.size() && std::isdigit((unsigned char)s_[pos_])) ++pos_;
    // 小数/指数本文件不产生，遇到就跳过，整数部分足够
    while (pos_ < s_.size() &&
           (std::isdigit((unsigned char)s_[pos_]) || s_[pos_] == '.' ||
            s_[pos_] == 'e' || s_[pos_] == 'E' || s_[pos_] == '-' ||
            s_[pos_] == '+'))
      ++pos_;
    if (pos_ == start) return false;
    v->t = JVal::T::Num;
    try {
      v->num = std::stoll(s_.substr(start, pos_ - start));
    } catch (...) {
      v->num = 0;
    }
    return true;
  }

  bool string(std::string* out) {
    if (pos_ >= s_.size() || s_[pos_] != '"') return false;
    ++pos_;
    out->clear();
    while (pos_ < s_.size()) {
      const char c = s_[pos_++];
      if (c == '"') return true;
      if (c != '\\') { *out += c; continue; }
      if (pos_ >= s_.size()) return false;
      const char n = s_[pos_++];
      switch (n) {
        case '"':  *out += '"';  break;
        case '\\': *out += '\\'; break;
        case '/':  *out += '/';  break;
        case 'b':  *out += '\b'; break;
        case 'f':  *out += '\f'; break;
        case 'n':  *out += '\n'; break;
        case 'r':  *out += '\r'; break;
        case 't':  *out += '\t'; break;
        case 'u': {
          if (pos_ + 4 > s_.size()) return false;
          unsigned cp = 0;
          for (int i = 0; i < 4; ++i) {
            const char h = s_[pos_ + i];
            unsigned d;
            if (h >= '0' && h <= '9') d = (unsigned)(h - '0');
            else if (h >= 'a' && h <= 'f') d = (unsigned)(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') d = (unsigned)(h - 'A' + 10);
            else return false;
            cp = cp * 16 + d;
          }
          pos_ += 4;
          if (cp < 0x80) {
            *out += (char)cp;
          } else if (cp < 0x800) {
            *out += (char)(0xC0 | (cp >> 6));
            *out += (char)(0x80 | (cp & 0x3F));
          } else {
            *out += (char)(0xE0 | (cp >> 12));
            *out += (char)(0x80 | ((cp >> 6) & 0x3F));
            *out += (char)(0x80 | (cp & 0x3F));
          }
          break;
        }
        default: return false;
      }
    }
    return false;
  }

  bool object(JVal* v) {
    v->t = JVal::T::Obj;
    if (pos_ >= s_.size() || s_[pos_] != '{') return false;
    ++pos_;
    skip_ws();
    if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
    while (pos_ < s_.size()) {
      skip_ws();
      std::string key;
      if (!string(&key)) return false;
      skip_ws();
      if (pos_ >= s_.size() || s_[pos_] != ':') return false;
      ++pos_;
      JVal val;
      if (!value(&val)) return false;
      v->obj.emplace_back(std::move(key), std::move(val));
      skip_ws();
      if (pos_ >= s_.size()) return false;
      if (s_[pos_] == ',') { ++pos_; continue; }
      if (s_[pos_] == '}') { ++pos_; return true; }
      return false;
    }
    return false;
  }

  bool array(JVal* v) {
    v->t = JVal::T::Arr;
    if (pos_ >= s_.size() || s_[pos_] != '[') return false;
    ++pos_;
    skip_ws();
    if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
    while (pos_ < s_.size()) {
      JVal val;
      if (!value(&val)) return false;
      v->arr.push_back(std::move(val));
      skip_ws();
      if (pos_ >= s_.size()) return false;
      if (s_[pos_] == ',') { ++pos_; continue; }
      if (s_[pos_] == ']') { ++pos_; return true; }
      return false;
    }
    return false;
  }

  const std::string& s_;
  size_t pos_ = 0;
};

std::string conn_to_json(const ConnectionSpec& c) {
  std::ostringstream o;
  o << "{\"kind\":\"" << to_string(c.kind) << "\""
    << ",\"host\":\"" << json_escape(c.host) << "\""
    << ",\"port\":" << c.port
    << ",\"user\":\"" << json_escape(c.user) << "\""
    << ",\"password\":\"" << json_escape(c.password) << "\""
    << ",\"database\":\"" << json_escape(c.database) << "\"}";
  return o.str();
}

ScheduleTask task_from_json(const JVal& v) {
  ScheduleTask t;
  if (const JVal* p = v.find("id")) t.id = p->str_or();
  if (const JVal* p = v.find("name")) t.name = p->str_or();
  if (const JVal* p = v.find("kind")) t.kind = p->str_or();
  if (const JVal* p = v.find("schema")) t.schema = p->str_or();
  if (const JVal* p = v.find("out_dir")) t.out_dir = p->str_or();
  if (const JVal* p = v.find("interval_sec"))
    t.interval_sec = (int)p->num_or(60);
  if (const JVal* p = v.find("mode")) t.mode = p->str_or();
  if (const JVal* p = v.find("interval_value"))
    t.interval_value = p->num_or(0);
  if (const JVal* p = v.find("interval_unit")) t.interval_unit = p->str_or();
  if (const JVal* p = v.find("max_runs")) t.max_runs = (int)p->num_or(0);
  if (const JVal* p = v.find("runs_done")) t.runs_done = (int)p->num_or(0);
  if (const JVal* p = v.find("weekdays")) {
    if (p->t == JVal::T::Arr) {
      for (const auto& w : p->arr) {
        if (w.t == JVal::T::Num) t.weekdays.push_back((int)w.num);
      }
    }
  }
  if (const JVal* p = v.find("time")) t.time = p->str_or();
  if (const JVal* p = v.find("date")) t.date = p->str_or();
  if (const JVal* p = v.find("next_due")) t.next_due = p->num_or(0);
  if (const JVal* p = v.find("enabled")) t.enabled = p->bool_or(true);
  if (const JVal* p = v.find("format")) t.format = p->str_or();
  if (const JVal* p = v.find("sql")) t.sql = p->str_or();
  if (const JVal* p = v.find("table")) t.table = p->str_or();
  if (const JVal* p = v.find("file")) t.file = p->str_or();
  if (const JVal* p = v.find("target_schema")) t.target_schema = p->str_or();
  if (const JVal* p = v.find("template_name")) t.template_name = p->str_or();
  if (const JVal* p = v.find("has_target")) t.has_target = p->bool_or(false);
  if (const JVal* p = v.find("include_deletes")) t.include_deletes = p->bool_or(false);
  if (const JVal* p = v.find("include_drops")) t.include_drops = p->bool_or(false);
  if (const JVal* p = v.find("has_header")) t.has_header = p->bool_or(true);
  if (const JVal* p = v.find("last_run")) t.last_run = p->str_or();
  if (const JVal* p = v.find("last_status")) t.last_status = p->str_or();
  if (const JVal* p = v.find("last_error")) t.last_error = p->str_or();

  if (const JVal* c = v.find("connection")) {
    if (const JVal* p = c->find("kind"))
      t.connection.kind = db_kind_from_string(p->str_or("mysql"));
    if (const JVal* p = c->find("host")) t.connection.host = p->str_or();
    if (const JVal* p = c->find("port"))
      t.connection.port = (uint16_t)p->num_or(0);
    if (const JVal* p = c->find("user")) t.connection.user = p->str_or();
    if (const JVal* p = c->find("password"))
      t.connection.password = p->str_or();
    if (const JVal* p = c->find("database"))
      t.connection.database = p->str_or();
  }
  if (const JVal* c = v.find("target")) {
    if (const JVal* p = c->find("kind"))
      t.target.kind = db_kind_from_string(p->str_or("mysql"));
    if (const JVal* p = c->find("host")) t.target.host = p->str_or();
    if (const JVal* p = c->find("port")) t.target.port = (uint16_t)p->num_or(0);
    if (const JVal* p = c->find("user")) t.target.user = p->str_or();
    if (const JVal* p = c->find("password")) t.target.password = p->str_or();
    if (const JVal* p = c->find("database")) t.target.database = p->str_or();
    t.has_target = true;
  }
  // 历史任务没有 mode/结构化字段：归一化为秒间隔，保持旧 interval_sec 行为。
  if (t.mode.empty()) {
    t.mode = kScheduleModeInterval;
    if (t.interval_value <= 0) {
      t.interval_value = t.interval_sec > 0 ? t.interval_sec : 60;
      t.interval_unit = "second";
    }
  }
  if (t.mode == kScheduleModeInterval) {
    if (t.interval_unit.empty()) t.interval_unit = "second";
    if (t.interval_value <= 0 && t.interval_sec > 0)
      t.interval_value = t.interval_sec;
    long long mult = 0;
    if (!normalize_interval_unit(t.interval_unit, &mult).empty() && mult > 0 &&
        t.interval_value > 0)
      t.interval_sec = (int)(t.interval_value * mult);
  }
  if (t.max_runs < 0) t.max_runs = 0;
  if (t.runs_done < 0) t.runs_done = 0;
  if (t.mode == kScheduleModeDate && t.max_runs == 0) t.max_runs = 1;
  return t;
}

std::string task_to_json(const ScheduleTask& t) {
  std::ostringstream o;
  o << "{\"id\":\"" << json_escape(t.id) << "\""
    << ",\"name\":\"" << json_escape(t.name) << "\""
    << ",\"kind\":\"" << json_escape(t.kind) << "\""
    << ",\"connection\":" << conn_to_json(t.connection)
    << ",\"schema\":\"" << json_escape(t.schema) << "\""
    << ",\"out_dir\":\"" << json_escape(t.out_dir) << "\""
    << ",\"interval_sec\":" << t.interval_sec
    << ",\"mode\":\"" << json_escape(t.mode) << "\""
    << ",\"interval_value\":" << t.interval_value
    << ",\"interval_unit\":\"" << json_escape(t.interval_unit) << "\""
    << ",\"max_runs\":" << t.max_runs
    << ",\"runs_done\":" << t.runs_done
    << ",\"weekdays\":[";
  for (size_t i = 0; i < t.weekdays.size(); ++i) {
    if (i) o << ',';
    o << t.weekdays[i];
  }
  o << "]"
    << ",\"time\":\"" << json_escape(t.time) << "\""
    << ",\"date\":\"" << json_escape(t.date) << "\""
    << ",\"next_due\":" << t.next_due
    << ",\"enabled\":" << (t.enabled ? "true" : "false")
    << ",\"format\":\"" << json_escape(t.format) << "\""
    << ",\"sql\":\"" << json_escape(t.sql) << "\""
    << ",\"table\":\"" << json_escape(t.table) << "\""
    << ",\"file\":\"" << json_escape(t.file) << "\""
    << ",\"target_schema\":\"" << json_escape(t.target_schema) << "\""
    << ",\"template_name\":\"" << json_escape(t.template_name) << "\""
    << ",\"has_target\":" << (t.has_target ? "true" : "false")
    << ",\"include_deletes\":" << (t.include_deletes ? "true" : "false")
    << ",\"include_drops\":" << (t.include_drops ? "true" : "false")
    << ",\"has_header\":" << (t.has_header ? "true" : "false")
    << ",\"target\":" << (t.has_target ? conn_to_json(t.target) : std::string("null"))
    << ",\"last_run\":\"" << json_escape(t.last_run) << "\""
    << ",\"last_status\":\"" << json_escape(t.last_status) << "\""
    << ",\"last_error\":\"" << json_escape(t.last_error) << "\"}";
  return o.str();
}

bool write_atomic(const std::string& path, const std::string& content,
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
    off += (size_t)n;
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

uint64_t id_number(const std::string& id) {
  if (id.size() < 2 || id[0] != 's') return 0;
  try {
    return std::stoull(id.substr(1));
  } catch (...) {
    return 0;
  }
}

NativeFormat native_format_from_string(const std::string& s) {
  if (s == "pg_custom")      return NativeFormat::PgCustom;
  if (s == "mssql_bak")      return NativeFormat::SqlServerBak;
  if (s == "mongo_archive")  return NativeFormat::MongoArchive;
  if (s == "mongo_dir")      return NativeFormat::MongoDir;
  if (s == "sqlite_file")    return NativeFormat::SqliteFile;
  if (s == "redis_rdb")      return NativeFormat::RedisRdb;
  return NativeFormat::SqlDump;
}

std::string native_ext(NativeFormat f) {
  switch (f) {
    case NativeFormat::PgCustom:     return ".dump";
    case NativeFormat::SqlServerBak: return ".bak";
    case NativeFormat::MongoArchive: return ".archive";
    case NativeFormat::MongoDir:     return "";
    case NativeFormat::SqliteFile:   return ".db";
    case NativeFormat::RedisRdb:     return ".rdb";
    default:                         return ".sql";
  }
}

ScheduleSpec spec_from_task(const ScheduleTask& t) {
  ScheduleSpec sp;
  sp.mode = t.mode.empty() ? std::string(kScheduleModeInterval) : t.mode;
  sp.interval_value = t.interval_value;
  sp.interval_unit = t.interval_unit;
  sp.interval_sec = t.interval_sec;
  sp.weekdays = t.weekdays;
  sp.time = t.time;
  sp.date = t.date;
  sp.runs_done = t.runs_done;
  sp.max_runs = t.max_runs;
  sp.enabled = t.enabled;
  return sp;
}

}  // namespace

ScheduleService::ScheduleService(
    uvcpp::uvcpp_loop* loop, std::string data_dir,
    std::function<void(std::function<void()>)> post, TaskHistory* runs)
    : loop_(loop), data_dir_(std::move(data_dir)), post_(std::move(post)),
      runs_(runs), shared_(std::make_shared<Shared>()) {
  uvcat::fs::create_directories(data_dir_);
  file_path_ = data_dir_ + "/schedules.json";
  shared_->file_path = file_path_;
}

ScheduleService::~ScheduleService() {
  // 停掉巡检并等在途工作线程退出：worker 跑完 execute() 后会回到 finish()
  // 访问 this / entries_ / runs_，如果这里不等，~UvcatServer 删掉 Impl 之后
  // 就是 heap-use-after-free（ASAN 实测：worker 线程 T2 读已释放的 entries_）。
  stopping_.store(true);
  wait_idle();
  shared_->alive.store(false);
}

void ScheduleService::wait_idle() {
  std::unique_lock<std::mutex> lk(shared_->inflight_mu);
  // 有界等待：任务里可能卡在慢数据库调用上，不能为了退出无限期挂住；
  // 超时只报警告（此时析构继续，只可能在极端情况下留下 UAF 路径）。
  if (!shared_->inflight_cv.wait_for(lk, std::chrono::seconds(30),
                                     [this] { return shared_->inflight == 0; })) {
    std::fprintf(stderr,
                 "uvcat: 退出时仍有 %zu 个定时任务在运行，等待 30s 超时\n",
                 shared_->inflight);
  }
}

bool ScheduleService::load(std::string* err) {
  uvcat::fs::create_directories(data_dir_);

  std::ifstream f(file_path_);
  if (!f) return true;  // 首次启动，没有任务

  std::stringstream ss;
  ss << f.rdbuf();
  const std::string text = ss.str();
  if (text.empty()) return true;

  JVal root;
  std::string perr;
  if (!JsonParser(text).parse(&root, &perr)) {
    if (err) *err = file_path_ + ": " + perr;
    return false;
  }

  const JVal* tasks = root.find("tasks");
  if (!tasks || tasks->t != JVal::T::Arr) {
    if (err) *err = file_path_ + ": 缺少 tasks 数组";
    return false;
  }

  std::lock_guard<std::mutex> lk(mu_);
  entries_.clear();
  uint64_t max_id = 0;
  for (const auto& item : tasks->arr) {
    if (item.t != JVal::T::Obj) continue;
    Entry e;
    e.task = task_from_json(item);
    max_id = std::max(max_id, id_number(e.task.id));
    entries_.push_back(std::move(e));
  }
  next_id_ = max_id;

  // 文件里含口令，读入后收紧权限
  ::chmod(file_path_.c_str(), 0600);
  return true;
}

std::string ScheduleService::snapshot_locked() const {
  std::ostringstream o;
  o << "{\n  \"version\": 1,\n  \"tasks\": [";
  bool first = true;
  for (const auto& e : entries_) {
    o << (first ? "\n    " : ",\n    ") << task_to_json(e.task);
    first = false;
  }
  o << (first ? "]\n}\n" : "\n  ]\n}\n");
  return o.str();
}

void ScheduleService::persist_async() {
  std::string content;
  {
    std::lock_guard<std::mutex> lk(mu_);
    content = snapshot_locked();
  }
  std::shared_ptr<Shared> sh = shared_;
  uint64_t gen;
  {
    std::lock_guard<std::mutex> lk(sh->persist_mu);
    gen = ++sh->gen;
  }

  auto* w = new uvcpp::uvcpp_work();
  w->init();
  const int rc = w->queue_work(
      loop_,
      [sh, content, gen](uvcpp::uvcpp_work*) {
        std::lock_guard<std::mutex> lk(sh->persist_mu);
        if (gen <= sh->written_gen) return;
        std::string err;
        if (!write_atomic(sh->file_path, content, &err)) {
          std::fprintf(stderr, "uvcat: schedules.json 写入失败: %s\n",
                       err.c_str());
        } else {
          sh->written_gen = gen;
        }
      },
      [w](uvcpp::uvcpp_work*, int) { delete w; });
  if (rc != 0) delete w;
}

bool ScheduleService::persist_sync() {
  std::string content;
  uint64_t gen;
  std::shared_ptr<Shared> sh = shared_;
  {
    std::lock_guard<std::mutex> lk(mu_);
    content = snapshot_locked();
    std::lock_guard<std::mutex> lk2(sh->persist_mu);
    gen = ++sh->gen;
  }
  std::string err;
  if (!write_atomic(file_path_, content, &err)) {
    std::fprintf(stderr, "uvcat: schedules.json 写入失败: %s\n", err.c_str());
    return false;
  }
  std::lock_guard<std::mutex> lk(sh->persist_mu);
  // 同步写完要压过任何在途的异步写（否则异步那份旧内容可能后落地）
  if (gen > sh->written_gen) sh->written_gen = gen;
  return true;
}

bool ScheduleService::start_timer() {
  if (timer_) return true;
  timer_ = new uvcpp::uvcpp_timer(loop_);
  timer_->start(
      [this](uvcpp::uvcpp_timer*) {
        if (stopping_.load()) return;
        tick();
      },
      0, 500);
  return true;
}

void ScheduleService::request_stop() {
  stopping_.store(true);
  if (!post_) return;
  // 定时器句柄只能在 loop 线程上停/删。这个投递先于 app_.stop() 入队。
  post_([this]() {
    uvcpp::uvcpp_timer* t = timer_;
    timer_ = nullptr;
    if (t) {
      t->stop();
      delete t;
    }
  });
}

std::string ScheduleService::add(const ScheduleTask& task, std::string* err) {
  (void)err;
  std::string id;
  {
    std::lock_guard<std::mutex> lk(mu_);
    Entry e;
    e.task = task;
    e.task.id = "s" + std::to_string(++next_id_);
    if (e.task.next_due == 0) {
      // 未显式给出首次到期时间：旧间隔任务保留「立即评估一次」的行为，
      // 结构化任务按当前时间计算下一个触发点。
      const int64_t now = now_epoch();
      if (e.task.mode.empty() || e.task.mode == kScheduleModeInterval) {
        e.task.next_due = now;
      } else {
        e.task.next_due = compute_next_due(spec_from_task(e.task), now, false);
      }
    }
    id = e.task.id;
    entries_.push_back(std::move(e));
  }
  (void)persist_sync();  // 先落盘再返回：客户端拿到 200 就 kill 也不丢
  return id;
}

bool ScheduleService::remove(const std::string& id, std::string* err) {
  bool found = false;
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (it->task.id == id) {
        entries_.erase(it);
        found = true;
        break;
      }
    }
  }
  if (!found) {
    if (err) *err = "任务不存在: " + id;
    return false;
  }
  (void)persist_sync();
  return true;
}

bool ScheduleService::set_enabled(const std::string& id, bool enabled,
                                  std::string* err) {
  bool found = false;
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& e : entries_) {
      if (e.task.id != id) continue;
      if (enabled) {
        ScheduleSpec sp = spec_from_task(e.task);
        if (schedule_completed(sp)) {
          if (err) *err = "任务已完成，执行次数已用尽";
          return false;
        }
        e.task.enabled = true;
        e.task.next_due =
            sp.mode == kScheduleModeInterval
                ? now_epoch()
                : compute_next_due(sp, now_epoch(), false);
      } else {
        e.task.enabled = false;
        e.task.next_due = 0;
      }
      found = true;
      break;
    }
  }
  if (!found) {
    if (err) *err = "任务不存在: " + id;
    return false;
  }
  (void)persist_sync();
  return true;
}

bool ScheduleService::run_now(const std::string& id, std::string* err) {
  ScheduleTask task;
  {
    std::lock_guard<std::mutex> lk(mu_);
    bool found = false;
    for (auto& e : entries_) {
      if (e.task.id != id) continue;
      if (e.running) {
        if (err) *err = "任务正在运行中";
        return false;
      }
      e.running = true;
      e.task.last_status = "running";
      // manual run_now 不消耗计划次数（runs_done 不变）；间隔任务与旧行为一致
      // 顺延下一次，每周/指定日期任务保持原下一次触发时间。
      ScheduleSpec sp = spec_from_task(e.task);
      if (sp.mode == kScheduleModeInterval && !schedule_completed(sp)) {
        e.task.next_due = now_epoch() + sp.interval_sec;
      }
      task = e.task;
      found = true;
      break;
    }
    if (!found) {
      if (err) *err = "任务不存在: " + id;
      return false;
    }
  }
  dispatch_with_source(task, "manual");
  return true;
}

std::vector<ScheduleTask> ScheduleService::list() const {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<ScheduleTask> out;
  out.reserve(entries_.size());
  for (const auto& e : entries_) out.push_back(e.task);
  return out;
}

void ScheduleService::tick() {
  const int64_t now = now_epoch();
  std::vector<ScheduleTask> due;
  bool dirty = false;
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& e : entries_) {
      ScheduleSpec sp = spec_from_task(e.task);

      // 已达到次数上限：不再调度，标记停用。
      if (schedule_completed(sp)) {
        if (e.task.next_due != 0) {
          e.task.next_due = 0;
          dirty = true;
        }
        if (e.task.enabled) {
          e.task.enabled = false;
          dirty = true;
        }
        continue;
      }
      if (!e.task.enabled) continue;

      if (e.task.next_due == 0) {
        // 历史文件/刚加载的任务没有 next_due：旧间隔任务立即评估一次；
        // 每周/指定日期任务按当前时间计算下一次。
        if (sp.mode == kScheduleModeInterval) {
          e.task.next_due = now;
        } else {
          e.task.next_due = compute_next_due(sp, now, false);
          if (e.task.next_due == 0) continue;
        }
        dirty = true;
      }
      if (now < e.task.next_due) continue;

      if (e.running) {
        // 上一次还没跑完：本次跳过，不并发叠加，也不消耗计划次数。
        // 注意**不要**写 last_status —— 那个字段语义是「上一次实际运行的结果」。
        // 手动 run_now 与定时 tick 会撞上（tick 先记 skipped，finish 又因这条判断
        // 丢掉真实结果），验收用例 5.2 就是钉这个。跳过只记在 last_error 里。
        e.task.last_error = "上一次运行尚未结束，跳过本次";
        if (sp.mode != kScheduleModeDate) {
          e.task.next_due = compute_next_due(sp, now, true);
        }
        dirty = true;
        continue;
      }

      e.running = true;
      e.task.last_status = "running";
      e.task.last_error.clear();
      // 定时触发无论成功/失败都消耗一次计划次数；manual 不经过这里。
      e.task.runs_done++;
      sp.runs_done = e.task.runs_done;
      e.task.next_due = compute_next_due(sp, now, true);
      if (e.task.next_due == 0 && sp.max_runs > 0 &&
          e.task.runs_done >= sp.max_runs) {
        // 达到次数上限（含一次性日期任务）：停用并标记已完成。
        e.task.enabled = false;
      }
      dirty = true;
      due.push_back(e.task);
    }
  }
  if (dirty) persist_async();
  for (const auto& t : due) dispatch(t);
}

void ScheduleService::dispatch(const ScheduleTask& task) {
  dispatch_with_source(task, "timer");
}

void ScheduleService::dispatch_with_source(const ScheduleTask& task,
                                           const std::string& source) {
  const std::string started_ts = iso_now();
  const auto t0 = std::chrono::steady_clock::now();
  std::shared_ptr<Shared> sh = shared_;
  {
    std::lock_guard<std::mutex> lk(sh->inflight_mu);
    ++sh->inflight;
  }
  auto* w = new uvcpp::uvcpp_work();
  w->init();
  const int rc = w->queue_work(
      loop_,
      [this, task, source, started_ts, t0, sh](uvcpp::uvcpp_work*) {
        std::string status = "error";
        std::string error;
        std::string output;
        if (sh->alive.load()) {
          execute(this, task, &status, &error, &output);
          // 再查一次：execute 可能跑了很久（数据库连接超时等），期间析构
          // 可能已超时返回并销毁了 entries_ / runs_。这时不能再碰 this。
          if (sh->alive.load()) {
            const uint64_t ms = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0).count());
            finish(task.id, status, error, source, started_ts, ms, output);
          }
        }
        {
          std::lock_guard<std::mutex> lk(sh->inflight_mu);
          --sh->inflight;
        }
        sh->inflight_cv.notify_all();
      },
      [this, w, sh](uvcpp::uvcpp_work*, int) {
        if (sh->alive.load()) persist_async();
        delete w;
      });
  if (rc != 0) {
    finish(task.id, "error", "无法投递到工作线程", source, started_ts, 0,
           std::string());
    {
      std::lock_guard<std::mutex> lk(sh->inflight_mu);
      --sh->inflight;
    }
    sh->inflight_cv.notify_all();
    delete w;
  }
}

void ScheduleService::finish(const std::string& id, const std::string& status,
                             const std::string& error,
                             const std::string& source,
                             const std::string& started_ts,
                             uint64_t duration_ms,
                             const std::string& output) {
  TaskRunRecord rec;
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& e : entries_) {
      if (e.task.id != id) continue;
      e.running = false;
      // 实际运行的结果永远覆盖：跳过是「另一个时刻」的事，不该盖住这次的结果
      e.task.last_status = status;
      e.task.last_error = error;
      e.task.last_run = iso_now();
      rec.task_id = e.task.id;
      rec.task_name = e.task.name;
      rec.kind = e.task.kind;
      rec.schema = e.task.schema.empty() ? e.task.connection.database
                                         : e.task.schema;
      break;
    }
  }
  // 记录在锁外做：TaskHistory 自己加锁，写盘也不该占着 entries_ 的锁。
  if (runs_ == nullptr || rec.task_id.empty()) return;
  rec.ts = started_ts.empty() ? iso_now() : started_ts;
  rec.duration_ms = duration_ms;
  rec.status = status;
  rec.error = error;
  rec.source = source.empty() ? "timer" : source;
  rec.output = output;
  runs_->record(std::move(rec));
}

void ScheduleService::execute(ScheduleService* self, const ScheduleTask& task,
                              std::string* status, std::string* error,
                              std::string* output) {
  (void)self;
  *status = "error";
  try {
    std::error_code ec;
    if (task.out_dir.empty()) {
      *error = "out_dir 为空";
      return;
    }
    uvcat::fs::create_directories(task.out_dir);
    if (ec) {
      *error = "创建输出目录失败: " + ec.message();
      return;
    }

    const std::string schema =
        task.schema.empty() ? task.connection.database : task.schema;
    if (schema.empty() && task.kind != "transfer_template") {
      *error = "未指定 schema，且连接里没有 database";
      return;
    }

    auto sess = make_session(task.connection.kind);
    if (!sess) {
      *error = "后端不可用: " + std::string(to_string(task.connection.kind));
      return;
    }
    if (!sess->open(task.connection)) {
      *error = sess->last_error().empty() ? "连接失败" : sess->last_error();
      return;
    }

    bool ok = false;
    if (task.kind == "schema") {
      auto meta = make_metadata_provider(task.connection.kind, *sess);
      if (!meta) {
        *error = "该后端暂不支持元数据浏览";
        sess->close();
        return;
      }
      BackupService bs(*sess, *meta);
      BackupOptions opt;
      BackupReport rep;
      ok = bs.backup_schema(schema, task.out_dir, opt, &rep, error);
      if (output) *output = rep.output_dir.empty() ? task.out_dir : rep.output_dir;
      if (ok && !rep.errors.empty()) {
        ok = false;
        *error = rep.errors.front();
      }
    } else if (task.kind == "dump_sql") {
      auto meta = make_metadata_provider(task.connection.kind, *sess);
      if (!meta) {
        *error = "该后端暂不支持元数据浏览";
        sess->close();
        return;
      }
      BackupService bs(*sess, *meta);
      BackupOptions opt;
      BackupReport rep;
      const std::string out_file = task.out_dir + "/" + schema + ".sql";
      if (output) *output = out_file;
      ok = bs.dump_sql(schema, out_file, opt, &rep, error);
      if (ok && !rep.errors.empty()) {
        ok = false;
        *error = rep.errors.front();
      }
    } else if (task.kind == "native") {
      NativeBackupService svc(*sess, task.connection);
      NativeBackupOptions opt;
      opt.format = native_format_from_string(task.format);
      opt.output = task.out_dir + "/" + schema + native_ext(opt.format);
      if (output) *output = opt.output;
      NativeResult r = svc.backup(schema, opt);
      ok = r.ok;
      if (!r.ok) *error = r.error;
    } else if (task.kind == "query") {
      if (task.sql.empty()) {
        *error = "query 任务缺少 sql";
      } else {
        ResultSet rs = sess->query(task.sql);
        if (!rs.ok) {
          *error = rs.error;
        } else {
          ok = true;
          if (output) {
            *output = "rows=" + std::to_string(rs.rows.size()) +
                      " affected=" + std::to_string(rs.affected_rows);
          }
        }
      }
    } else if (task.kind == "export") {
      if (task.sql.empty()) {
        *error = "export 任务缺少 sql";
      } else {
        ResultSet rs = sess->query(task.sql);
        if (!rs.ok) {
          *error = rs.error;
        } else {
          const std::string fmt = task.format.empty() ? "csv" : task.format;
          ExportOptions eo;
          eo.csv_bom = false;
          if (fmt == "txt" || fmt == "tsv") eo.csv_delimiter = '\t';
          std::string content;
          if (fmt == "csv" || fmt == "txt" || fmt == "tsv") {
            content = ResultExporter::to_csv(rs, eo);
          } else if (fmt == "json") {
            content = ResultExporter::to_json(rs);
          } else if (fmt == "xml") {
            content = ResultExporter::to_xml(rs);
          } else if (fmt == "sql") {
            if (task.table.empty()) {
              *error = "export format=sql 需要 table";
            } else {
              content = ResultExporter::to_sql_inserts(rs, schema, task.table);
            }
          } else {
            *error = "export 不支持的 format: " + fmt;
          }
          if (error->empty()) {
            std::string base = task.table.empty() ? task.name : task.table;
            if (base.empty()) base = "export";
            for (char& ch : base) {
              if (ch == '/' || ch == '\\' || ch == ':' || ch == ' ') ch = '_';
            }
            const std::string ext = (fmt == "tsv") ? ".tsv"
                                   : (fmt == "txt") ? ".txt"
                                   : (fmt == "json") ? ".json"
                                   : (fmt == "xml") ? ".xml"
                                   : (fmt == "sql") ? ".sql" : ".csv";
            const std::string path = task.out_dir + "/" + base + ext;
            std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
            if (!ofs) {
              *error = "无法写入导出文件: " + path;
            } else {
              ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
              ofs.close();
              ::chmod(path.c_str(), 0600);
              ok = true;
              if (output) *output = path;
            }
          }
        }
      }
    } else if (task.kind == "sync_data" || task.kind == "sync_structure" ||
               task.kind == "transfer") {
      if (!task.has_target || task.target.database.empty() &&
          task.target_schema.empty()) {
        *error = task.kind + " 任务需要 target 连接（target.database 或 target_schema）";
      } else {
        auto tsess = make_session(task.target.kind);
        if (!tsess) {
          *error = "目标后端不可用: " + std::string(to_string(task.target.kind));
        } else if (!tsess->open(task.target)) {
          *error = "连接目标库失败: " +
                   (tsess->last_error().empty() ? std::string("连接失败")
                                                : tsess->last_error());
        } else {
          const std::string dst_schema =
              task.target_schema.empty() ? task.target.database : task.target_schema;
          auto smeta = make_metadata_provider(task.connection.kind, *sess);
          auto dmeta = make_metadata_provider(task.target.kind, *tsess);
          if (!smeta || !dmeta) {
            *error = "源或目标后端不支持元数据浏览";
          } else if (dst_schema.empty()) {
            *error = "缺少目标 schema";
          } else {
            std::string err;
            bool branch_ok = true;
            std::string summary;
            if (task.kind == "sync_structure" || task.kind == "transfer") {
              StructSyncService ss(*sess, *smeta, *tsess, *dmeta);
              StructSyncOptions so;
              so.include_drops = task.include_drops;
              StructSyncReport sr;
              if (!ss.diff(schema, dst_schema, so, &sr, &err)) {
                *error = err;
                branch_ok = false;
              } else {
                std::vector<std::string> fails;
                std::string aerr;
                if (!ss.apply(sr.ddl_script, &fails, &aerr)) {
                  *error = aerr;
                  branch_ok = false;
                } else if (!fails.empty()) {
                  *error = fails.front();
                  branch_ok = false;
                } else {
                  summary += "structure_changes=" + std::to_string(sr.changes);
                }
              }
            }
            if (branch_ok && (task.kind == "sync_data" ||
                              task.kind == "transfer")) {
              // 结构同步可能刚建了表；重新取目标元数据
              dmeta = make_metadata_provider(task.target.kind, *tsess);
              DataSyncService ds(*sess, *smeta, *tsess, *dmeta);
              DataSyncOptions dop;
              dop.include_deletes = task.include_deletes;
              DataSyncReport dr;
              err.clear();
              if (!ds.diff(schema, dst_schema, dop, &dr, &err)) {
                *error = err;
                branch_ok = false;
              } else {
                std::vector<std::string> fails;
                std::string aerr;
                bool applied = true;
                if (!dr.batches.empty()) {
                  applied = ds.apply_batches(dr.batches, &fails, &err,
                                             dop.commit_batch);
                } else if (!dr.sql_script.empty()) {
                  applied = ds.apply(dr.sql_script, &fails, &err,
                                     dop.commit_batch);
                }
                if (!applied) {
                  *error = err.empty() ? (fails.empty() ? "同步失败" : fails.front()) : err;
                  branch_ok = false;
                } else if (!fails.empty()) {
                  *error = fails.front();
                  branch_ok = false;
                } else {
                  if (!summary.empty()) summary += " ";
                  summary += "inserts=" + std::to_string(dr.inserts) +
                             " updates=" + std::to_string(dr.updates) +
                             " deletes=" + std::to_string(dr.deletes);
                }
              }
            }
            if (branch_ok) {
              ok = true;
              if (output) *output = summary;
            }
          }
          tsess->close();
        }
      }
    } else if (task.kind == "transfer_template") {
      if (!task.has_target) {
        *error = "transfer_template 任务需要 target 连接";
      } else if (task.template_name.empty()) {
        *error = "transfer_template 任务需要 template_name";
      } else {
        auto tsess = make_session(task.target.kind);
        if (!tsess) {
          *error = "目标后端不可用: " + std::string(to_string(task.target.kind));
        } else if (!tsess->open(task.target)) {
          *error = "连接目标库失败: " +
                   (tsess->last_error().empty() ? std::string("连接失败")
                                                : tsess->last_error());
        } else {
          auto smeta = make_metadata_provider(task.connection.kind, *sess);
          auto dmeta = make_metadata_provider(task.target.kind, *tsess);
          if (!smeta || !dmeta) {
            *error = "源或目标后端不支持元数据浏览";
          } else {
            TransferTemplateStore store(self ? self->data_dir_ : "");
            std::string lerr;
            store.load(&lerr);
            std::string raw;
            if (!store.get(task.template_name, &raw)) {
              *error = "传输模板不存在: " + task.template_name;
            } else {
              TransferTemplate tmpl;
              std::string derr;
              if (!transfer_template_deserialize(raw, &tmpl, &derr)) {
                *error = "传输模板无效: " + derr;
              } else {
                auto norm_be = [](DbKind k) {
                  std::string b = to_string(k);
                  return b == "mariadb" ? std::string("mysql") : b;
                };
                tmpl.source_backend = norm_be(task.connection.kind);
                tmpl.target_backend = norm_be(task.target.kind);
                std::string ddl;
                TransferApplyReport rep = apply_transfer(
                    task.connection.kind, *sess, *smeta, task.target.kind,
                    *tsess, *dmeta, tmpl, tmpl.include_structure,
                    tmpl.include_data, false, true, &ddl, nullptr);
                if (!rep.ok) {
                  *error = rep.error.empty() ? "传输失败" : rep.error;
                } else {
                  ok = true;
                  if (output) {
                    *output = "tables_ok=" + std::to_string(rep.tables_ok) +
                              "/" + std::to_string(rep.tables_total) +
                              " rows_written=" + std::to_string(rep.rows_written);
                  }
                }
              }
            }
          }
          tsess->close();
        }
      }
    } else if (task.kind == "import") {
      if (task.file.empty()) {
        *error = "import 任务缺少 file";
      } else if (task.table.empty() && task.format != "sql") {
        *error = "import 任务缺少 table";
      } else {
        auto meta = make_metadata_provider(task.connection.kind, *sess);
        if (!meta) {
          *error = "该后端暂不支持导入（需要表结构）";
        } else {
          const std::string fmt = task.format.empty() ? "csv" : task.format;
          ImportOptions io;
          io.has_header = task.has_header;
          io.batch_rows = 1000;
          io.max_rows = 100000;
          ImportService svc(*sess, *meta);
          ImportReport rep;
          if (fmt == "csv") {
            rep = svc.import_csv_file(schema, task.table, task.file, io, nullptr);
          } else if (fmt == "txt") {
            io.csv_delimiter = '\t';
            rep = svc.import_csv_file(schema, task.table, task.file, io, nullptr);
          } else if (fmt == "json") {
            rep = svc.import_json_file(schema, task.table, task.file, {}, io, nullptr);
          } else if (fmt == "xml") {
            rep = svc.import_xml_file(schema, task.table, task.file, {}, io, nullptr);
          } else if (fmt == "sql") {
            rep = svc.import_sql_file(task.file, io, nullptr);
          } else {
            *error = "import 不支持的 format: " + fmt;
          }
          if (error->empty()) {
            if (!rep.ok) {
              if (!rep.error.empty()) *error = rep.error;
              else if (!rep.errors.empty())
                *error = "第 " + std::to_string(rep.errors.front().line) +
                         " 行: " + rep.errors.front().reason;
              else *error = "导入失败";
            } else {
              ok = true;
              if (output)
                *output = "rows=" + std::to_string(rep.rows) +
                          " skipped=" + std::to_string(rep.skipped);
            }
          }
        }
      }
    } else {
      *error = "未知任务类型: " + task.kind;
    }

    sess->close();
    if (ok) {
      *status = "ok";
      error->clear();
    }
  } catch (const std::exception& e) {
    *error = std::string("异常: ") + e.what();
  } catch (...) {
    *error = "未知异常";
  }
}

}  // namespace uvcat
