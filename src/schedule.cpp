#include "schedule.h"
#include "uvcat/fs_compat.h"

#include "uvcat/db/backup.h"
#include "uvcat/db/metadata.h"
#include "uvcat/db/native_backup.h"
#include "uvcat/db/session.h"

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
  if (const JVal* p = v.find("enabled")) t.enabled = p->bool_or(true);
  if (const JVal* p = v.find("format")) t.format = p->str_or();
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
    << ",\"enabled\":" << (t.enabled ? "true" : "false")
    << ",\"format\":\"" << json_escape(t.format) << "\""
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
  if (::rename(tmp.c_str(), path.c_str()) != 0) {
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

}  // namespace

ScheduleService::ScheduleService(
    uvcpp::uvcpp_loop* loop, std::string data_dir,
    std::function<void(std::function<void()>)> post)
    : loop_(loop), data_dir_(std::move(data_dir)), post_(std::move(post)) {
  uvcat::fs::create_directories(data_dir_);
  file_path_ = data_dir_ + "/schedules.json";
}

ScheduleService::~ScheduleService() {}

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
  uint64_t gen;
  {
    std::lock_guard<std::mutex> lk(persist_mu_);
    gen = ++gen_;
  }

  auto* w = new uvcpp::uvcpp_work();
  w->init();
  const int rc = w->queue_work(
      loop_,
      [this, content, gen](uvcpp::uvcpp_work*) {
        std::lock_guard<std::mutex> lk(persist_mu_);
        if (gen <= written_gen_) return;
        std::string err;
        if (!write_atomic(file_path_, content, &err)) {
          std::fprintf(stderr, "uvcat: schedules.json 写入失败: %s\n",
                       err.c_str());
        } else {
          written_gen_ = gen;
        }
      },
      [w](uvcpp::uvcpp_work*, int) { delete w; });
  if (rc != 0) delete w;
}

bool ScheduleService::persist_sync() {
  std::string content;
  uint64_t gen;
  {
    std::lock_guard<std::mutex> lk(mu_);
    content = snapshot_locked();
    std::lock_guard<std::mutex> lk2(persist_mu_);
    gen = ++gen_;
  }
  std::string err;
  if (!write_atomic(file_path_, content, &err)) {
    std::fprintf(stderr, "uvcat: schedules.json 写入失败: %s\n", err.c_str());
    return false;
  }
  std::lock_guard<std::mutex> lk(persist_mu_);
  // 同步写完要压过任何在途的异步写（否则异步那份旧内容可能后落地）
  if (gen > written_gen_) written_gen_ = gen;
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
    e.next_due = now_epoch();  // 新任务立即评估一次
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
      e.task.enabled = enabled;
      e.next_due = enabled ? now_epoch() : 0;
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
      e.next_due = now_epoch() + e.task.interval_sec;
      task = e.task;
      found = true;
      break;
    }
    if (!found) {
      if (err) *err = "任务不存在: " + id;
      return false;
    }
  }
  dispatch(task);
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
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& e : entries_) {
      if (e.next_due == 0) e.next_due = now;
      if (!e.task.enabled) continue;
      if (now < e.next_due) continue;

      if (e.running) {
        // 上一次还没跑完：本次跳过，不并发叠加。
        // 注意**不要**写 last_status —— 那个字段语义是「上一次实际运行的结果」。
        // 手动 run_now 与定时 tick 会撞上（tick 先记 skipped，finish 又因这条判断
        // 丢掉真实结果），验收用例 5.2 就是钉这个。跳过只记在 last_error 里。
        e.task.last_error = "上一次运行尚未结束，跳过本次";
        e.next_due = now + e.task.interval_sec;
        continue;
      }

      e.running = true;
      e.task.last_status = "running";
      e.task.last_error.clear();
      e.next_due = now + e.task.interval_sec;
      due.push_back(e.task);
    }
  }
  for (const auto& t : due) dispatch(t);
}

void ScheduleService::dispatch(const ScheduleTask& task) {
  auto* w = new uvcpp::uvcpp_work();
  w->init();
  const int rc = w->queue_work(
      loop_,
      [this, task](uvcpp::uvcpp_work*) {
        std::string status = "error";
        std::string error;
        execute(this, task, &status, &error);
        finish(task.id, status, error);
      },
      [this, w](uvcpp::uvcpp_work*, int) {
        persist_async();
        delete w;
      });
  if (rc != 0) {
    finish(task.id, "error", "无法投递到工作线程");
    delete w;
  }
}

void ScheduleService::finish(const std::string& id, const std::string& status,
                             const std::string& error) {
  std::lock_guard<std::mutex> lk(mu_);
  for (auto& e : entries_) {
    if (e.task.id != id) continue;
    e.running = false;
    // 实际运行的结果永远覆盖：跳过是「另一个时刻」的事，不该盖住这次的结果
    e.task.last_status = status;
    e.task.last_error = error;
    e.task.last_run = iso_now();
    break;
  }
}

void ScheduleService::execute(ScheduleService* self, const ScheduleTask& task,
                              std::string* status, std::string* error) {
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
    if (schema.empty()) {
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
      NativeResult r = svc.backup(schema, opt);
      ok = r.ok;
      if (!r.ok) *error = r.error;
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
