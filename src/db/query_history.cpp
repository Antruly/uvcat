/**
 * 查询历史实现 —— 见 include/uvcat/db/query_history.h。
 *
 * 落盘格式为 JSON Lines：一行一条，追加写。读回时**从文件尾部倒读**，
 * 只解析最后 capacity 条，不把整个文件读进内存；坏行跳过（只计数并交给
 * 调用方记日志），不影响其余历史。文件权限在创建与读回后都收紧到 0600。
 *
 * `id` 取该行在文件里的起始字节偏移 + 1：追加写时用 lseek(SEEK_END) 拿到
 * 偏移，读回老行（没有 id 字段）时用倒读时的位置补上。偏移随文件增长严格
 * 递增，所以 id 唯一且单调，适合做 `before_id` 游标。
 */
#include "uvcat/db/query_history.h"
#include "uvcat/fs_compat.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <sstream>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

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
  o["id"] = e.id;
  o["ts"] = e.ts;
  o["connection_id"] = e.connection_id;
  if (!e.username.empty()) o["username"] = e.username;
  if (!e.connection_name.empty()) o["connection_name"] = e.connection_name;
  if (!e.connection_kind.empty()) o["connection_kind"] = e.connection_kind;
  if (!e.database.empty()) o["database"] = e.database;
  o["sql"] = e.sql;
  o["elapsed_ms"] = e.elapsed_ms;
  o["ok"] = e.ok;
  if (!e.error.empty()) o["error"] = e.error;
  if (!e.error_code.empty()) o["error_code"] = e.error_code;
  o["rows"] = e.rows;
  o["source"] = e.source;
  o["truncated"] = e.truncated;
  if (!e.tables.empty()) {
    json arr = json::array();
    for (const auto& t : e.tables) arr.push_back(t);
    o["tables"] = std::move(arr);
  }
  return o;
}

bool json_to_entry(const json& o, QueryHistoryEntry* e) {
  if (!o.is_object()) return false;
  e->id = uint_or(o, "id", 0);
  e->ts = str_or(o, "ts");
  e->connection_id = str_or(o, "connection_id");
  e->username = str_or(o, "username");
  e->connection_name = str_or(o, "connection_name");
  e->connection_kind = str_or(o, "connection_kind");
  e->database = str_or(o, "database");
  e->sql = str_or(o, "sql");
  e->elapsed_ms = uint_or(o, "elapsed_ms", 0);
  e->ok = bool_or(o, "ok", false);
  e->error = str_or(o, "error");
  e->error_code = str_or(o, "error_code");
  e->rows = uint_or(o, "rows", 0);
  e->source = str_or(o, "source");
  e->truncated = bool_or(o, "truncated", false);
  auto tit = o.find("tables");
  if (tit != o.end() && tit->is_array()) {
    for (const auto& t : *tit) {
      if (t.is_string()) e->tables.push_back(t.get<std::string>());
    }
  }
  return true;
}

std::string ascii_lower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

bool iequals(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char x = a[i], y = b[i];
    if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
    if (x != y) return false;
  }
  return true;
}

bool icontains(const std::string& hay, const std::string& needle) {
  if (needle.empty()) return true;
  if (needle.size() > hay.size()) return false;
  const std::string h = ascii_lower(hay);
  const std::string n = ascii_lower(needle);
  return h.find(n) != std::string::npos;
}

/// 表名匹配：允许过滤值只写表名（条目里是 `schema.table` 时比后缀）。
bool table_matches(const std::string& actual, const std::string& want) {
  if (iequals(actual, want)) return true;
  const size_t dot = actual.rfind('.');
  if (dot != std::string::npos && dot + 1 < actual.size()) {
    if (iequals(actual.substr(dot + 1), want)) return true;
  }
  return false;
}

bool matches_basic(const QueryHistoryEntry& e,
                   const QueryHistoryFilter& f) {
  if (!f.q.empty() && !icontains(e.sql, f.q)) return false;
  if (!f.database.empty() && !iequals(e.database, f.database)) return false;
  if (!f.table.empty()) {
    bool hit = false;
    for (const auto& t : e.tables) {
      if (table_matches(t, f.table)) { hit = true; break; }
    }
    if (!hit) return false;
  }
  if (f.has_min_ms && e.elapsed_ms < f.min_ms) return false;
  if (f.ok >= 0 && (e.ok ? 1 : 0) != f.ok) return false;
  return true;
}

// ---- 从 SQL 粗解析表名 ----

enum class TokKind { Word, Quoted, Literal, Punct, Other };

struct Token {
  TokKind kind;
  std::string text;
};

bool is_word_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '$' || c >= 0x80;
}

bool is_space(unsigned char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

/// 极简词法：跳过注释与字符串，保留标识符（含引号标识符）、标点、
/// 以及关键字（统一小写存进 Word）。解析失败时调用方拿到的表名为空。
std::vector<Token> tokenize_sql(const std::string& sql) {
  std::vector<Token> out;
  const size_t n = sql.size();
  size_t i = 0;
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(sql[i]);
    if (is_space(c)) { ++i; continue; }
    // -- 行注释
    if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
      i += 2;
      while (i < n && sql[i] != '\n') ++i;
      continue;
    }
    // # 行注释（MySQL）
    if (c == '#') {
      while (i < n && sql[i] != '\n') ++i;
      continue;
    }
    // /* ... */ 块注释
    if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
      i += 2;
      while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
      i = (i + 1 < n) ? i + 2 : n;
      continue;
    }
    // 单引号字符串
    if (c == '\'') {
      ++i;
      while (i < n) {
        if (sql[i] == '\\' && i + 1 < n) { i += 2; continue; }
        if (sql[i] == '\'') {
          if (i + 1 < n && sql[i + 1] == '\'') { i += 2; continue; }
          ++i;
          break;
        }
        ++i;
      }
      out.push_back(Token{TokKind::Literal, std::string()});
      continue;
    }
    // 双引号 / 反引号 / 方括号：标识符
    if (c == '"' || c == '`' || c == '[') {
      const char close = (c == '[') ? ']' : static_cast<char>(c);
      ++i;
      std::string name;
      while (i < n) {
        if (sql[i] == close) {
          if (i + 1 < n && sql[i + 1] == close) {  // 双写转义
            name.push_back(close);
            i += 2;
            continue;
          }
          ++i;
          break;
        }
        name.push_back(sql[i]);
        ++i;
      }
      out.push_back(Token{TokKind::Quoted, std::move(name)});
      continue;
    }
    if (is_word_char(c)) {
      const size_t start = i;
      while (i < n && is_word_char(static_cast<unsigned char>(sql[i]))) ++i;
      out.push_back(Token{TokKind::Word, ascii_lower(sql.substr(start, i - start))});
      continue;
    }
    out.push_back(Token{TokKind::Punct, std::string(1, static_cast<char>(c))});
    ++i;
  }
  return out;
}

bool is_word(const Token& t, const char* kw) {
  return t.kind == TokKind::Word && t.text == kw;
}

bool is_name_token(const Token& t) {
  if (t.kind == TokKind::Quoted) return !t.text.empty();
  if (t.kind != TokKind::Word) return false;
  if (t.text.empty()) return false;
  // 纯数字不是表名
  bool digits = true;
  for (char ch : t.text) {
    if (ch < '0' || ch > '9') { digits = false; break; }
  }
  return !digits;
}

bool is_from_terminator(const Token& t) {
  static const char* kStop[] = {
      "where", "group", "order", "having", "limit", "offset", "union",
      "except", "intersect", "on", "using", "set", "values", "returning",
      "window", "for", "lock", "join", "inner", "left", "right", "full",
      "cross", "natural", "straight_join", "lateral", "into", "select",
      "with"};
  for (const char* s : kStop) {
    if (is_word(t, s)) return true;
  }
  return false;
}

void add_table(std::vector<std::string>* out, const std::string& name) {
  if (name.empty()) return;
  for (const auto& t : *out) {
    if (iequals(t, name)) return;
  }
  out->push_back(name);
}

/// 从 `idx`（应指向表名）解析一个 `[schema.]table`，返回下一个待处理下标。
size_t parse_table_ref(const std::vector<Token>& toks, size_t idx,
                       std::string* name) {
  if (idx >= toks.size() || !is_name_token(toks[idx])) return idx;
  std::string n = toks[idx].text;
  size_t j = idx + 1;
  if (j + 1 < toks.size() && toks[j].kind == TokKind::Punct &&
      toks[j].text == "." && is_name_token(toks[j + 1])) {
    n += ".";
    n += toks[j + 1].text;
    j += 2;
  }
  *name = n;
  return j;
}

}  // namespace

std::vector<std::string> QueryHistory::extract_tables(const std::string& sql) {
  std::vector<std::string> out;
  const std::vector<Token> toks = tokenize_sql(sql);
  const size_t n = toks.size();
  for (size_t i = 0; i < n; ++i) {
    const Token& t = toks[i];
    if (t.kind != TokKind::Word) continue;
    const bool from = (t.text == "from");
    const bool join = (t.text == "join" || t.text == "straight_join");
    const bool update = (t.text == "update");
    const bool into = (t.text == "into");
    const bool table = (t.text == "table");
    if (!from && !join && !update && !into && !table) continue;

    size_t j = i + 1;
    // INSERT OR REPLACE INTO / CREATE TABLE IF NOT EXISTS: 跳过修饰词
    while (j < n) {
      if (is_word(toks[j], "if") || is_word(toks[j], "not") ||
          is_word(toks[j], "exists") || is_word(toks[j], "only") ||
          is_word(toks[j], "low_priority") || is_word(toks[j], "ignore")) {
        ++j;
        continue;
      }
      break;
    }
    if (j >= n) continue;

    // 子查询 / 函数：本段不贡献表名（括号内的 FROM/JOIN 会在后续迭代命中）
    if (toks[j].kind == TokKind::Punct && toks[j].text == "(") continue;

    std::string first;
    size_t next = parse_table_ref(toks, j, &first);
    if (first.empty()) continue;
    // FROM / JOIN 后紧跟 `(` 的是表函数（generate_series / unnest），不是表；
    // INSERT INTO t (…)、CREATE TABLE t (…) 里的括号是列清单，不受影响。
    if ((from || join) && next < n && toks[next].kind == TokKind::Punct &&
        toks[next].text == "(")
      continue;
    add_table(&out, first);

    // FROM 支持逗号列表；其余关键字只取一个表
    if (!from) continue;
    size_t k = next;
    while (k < n) {
      // 跳过别名（一个标识符，且不是保留字 / 标点）
      if (is_name_token(toks[k]) && !is_from_terminator(toks[k])) {
        ++k;
      }
      if (k >= n) break;
      if (toks[k].kind == TokKind::Punct && toks[k].text == ",") {
        ++k;
        std::string nm;
        k = parse_table_ref(toks, k, &nm);
        if (!nm.empty()) add_table(&out, nm);
        continue;
      }
      break;
    }
  }
  return out;
}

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
  uvcat::fs::create_directories(data_dir_);
  path_ = data_dir_ + "/history.jsonl";
}

bool QueryHistory::load(std::string* warn) {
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

  std::deque<QueryHistoryEntry> loaded;
  size_t bad = 0;
  bool stopped_early = false;
  constexpr uint64_t kChunk = 64 * 1024;
  constexpr uint64_t kMaxScanMiB = 64;
  constexpr uint64_t kMaxScan = kMaxScanMiB * 1024 * 1024;

  if (capacity_ > 0 && file_size > 0) {
    // 从文件尾部按块倒读，**每块只读一次**（总量 ≤ capacity 行需要的
    // 字节数），不会把整个大文件读进内存，也不会反复重扫已读部分。
    //
    // 一次只持有一个 64 KiB 块的缓冲区；跨块的行尾片段单独留在 `carry`
    // 里（一行 ≤ 2 KB，正常最多一个块大小）。读取在 `pos` 处向前推进，
    // 遇到换行就切出一整行交给解析。
    //
    // 保险丝：最多倒扫 64 MiB（正常 200 条 × 2 KB 远用不到）。真遇到超大
    // 单行或大量坏行时只扫尾部这么多，历史仍可用。
    std::string carry;              // 当前行的尾部片段（已读、未满一行）
    uint64_t pos = file_size;
    uint64_t scanned = 0;
    bool at_start = (pos == 0);
    // 单行超过这个长度必然是异常数据（SQL 上限 2 KB）：丢弃这一行、继续
    // 往更早的行扫，避免把几百 MB 的脏行攒进 carry 撑爆内存。
    constexpr size_t kMaxLineBytes = 1024 * 1024;
    bool skipping = false;

    auto emit_line = [&](uint64_t line_start, const std::string& text) {
      std::string line = text;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) return;
      QueryHistoryEntry e;
      bool good = false;
      try {
        const json o = json::parse(line);
        good = json_to_entry(o, &e);
      } catch (const std::exception&) {
        good = false;
      }
      if (!good) {
        ++bad;
        return;
      }
      if (e.id == 0) e.id = line_start + 1;  // 老行：按文件偏移补 id
      if (!e.ok && e.error_code.empty()) e.error_code = "failed";
      if (e.tables.empty()) e.tables = extract_tables(e.sql);
      // 老行可能存着更长的 SQL；读回时同样按当前上限截断，否则大历史会把
      // 文件大小级别的文本留在内存里。表名在截断前已解析。
      truncate_sql(&e);
      loaded.push_front(std::move(e));
    };

    while (pos > 0 && loaded.size() < capacity_) {
      if (scanned >= kMaxScan) { stopped_early = true; break; }
      const uint64_t want = std::min<uint64_t>(
          kChunk, std::min<uint64_t>(pos, kMaxScan - scanned));
      if (want == 0) { stopped_early = true; break; }
      std::string chunk(static_cast<size_t>(want), '\0');
      const ssize_t got = ::pread(fd, &chunk[0], static_cast<size_t>(want),
                                  static_cast<off_t>(pos - want));
      if (got <= 0) break;
      chunk.resize(static_cast<size_t>(got));
      const uint64_t chunk_start = pos - static_cast<uint64_t>(got);
      pos = chunk_start;
      scanned += static_cast<uint64_t>(got);
      at_start = (pos == 0);

      // 从块尾向前找换行：每一段 [nl+1, seg_end) 加上 carry 是一整行。
      size_t seg_end = chunk.size();
      size_t nl = chunk.rfind('\n');
      while (true) {
        if (nl == std::string::npos) {
          // 本块内没有换行：整块都是某行的前缀，并入 carry。
          if (skipping) break;  // 超长行：不攒内容，继续往前找行首换行
          if (carry.size() + seg_end > kMaxLineBytes) {
            skipping = true;
            carry.clear();
            ++bad;
            break;
          }
          carry.insert(0, chunk.substr(0, seg_end));
          break;
        }
        // 段 [nl+1, seg_end) 是行尾部分（先出现的内容在后）：把它拼到 carry
        // 前面，得到完整一行。
        if (skipping) {
          // 超长行到此结束（前面遇到换行）：整行丢弃，从换行处继续。
          skipping = false;
          if (loaded.size() < capacity_) {
            seg_end = nl;
            if (seg_end == 0) break;
            nl = chunk.rfind('\n', seg_end - 1);
            continue;
          }
          break;
        }
        const size_t tail_len = seg_end - (nl + 1);
        if (carry.empty() && tail_len > kMaxLineBytes) {
          ++bad;  // 这一行本身就超长，直接丢弃
        } else if (carry.size() + tail_len > kMaxLineBytes) {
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
        // 文件第一行没有前导换行：carry 是完整的第一行。
        if (!carry.empty() && loaded.size() < capacity_) {
          emit_line(0, carry);
          carry.clear();
        }
        break;
      }
    }
  }

  ::close(fd);

  uint64_t max_id = 0;
  for (const auto& e : loaded) max_id = std::max(max_id, e.id);
  {
    std::lock_guard<std::mutex> lk(mu_);
    entries_ = std::move(loaded);
    // 新记录的 id = 写入时的文件偏移 + 1；文件被外部截短时 next_id_ 兜底，
    // 保证不回退到已用过的 id。
    next_id_ = std::max(file_size + 1, max_id + 1);
  }
  ::chmod(path_.c_str(), 0600);

  if (stopped_early && warn) {
    *warn = path_ + ": 历史文件过大，只扫描了尾部 " +
            std::to_string(kMaxScanMiB) + " MiB";
  }
  if (bad > 0 && warn) {
    if (!warn->empty()) *warn += "；";
    *warn += path_ + ": 尾部扫描跳过 " + std::to_string(bad) +
             " 行无法解析的记录";
  }
  return true;
}

void QueryHistory::truncate_sql(QueryHistoryEntry* e) {
  if (e->sql.size() <= kMaxSqlBytes) return;
  const size_t cut = utf8_boundary(e->sql, kMaxSqlBytes);
  e->sql.resize(cut);
  e->truncated = true;
}

bool QueryHistory::append_locked(QueryHistoryEntry* e) {
  const int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
  if (fd < 0) {
    std::fprintf(stderr, "uvcat: history.jsonl 打开失败: %s\n",
                 std::strerror(errno));
    e->id = next_id_++;
    return false;
  }
  const off_t off = ::lseek(fd, 0, SEEK_END);
  e->id = off >= 0 ? static_cast<uint64_t>(off) + 1 : next_id_++;
  next_id_ = std::max(next_id_, e->id + 1);

  const std::string line = entry_to_json(*e).dump() + "\n";
  size_t written = 0;
  while (written < line.size()) {
    const ssize_t n = ::write(fd, line.data() + written,
                              line.size() - written);
    if (n <= 0) {
      std::fprintf(stderr, "uvcat: history.jsonl 写入失败: %s\n",
                   std::strerror(errno));
      break;
    }
    written += static_cast<size_t>(n);
  }
  ::close(fd);
  return written == line.size();
}

void QueryHistory::record(QueryHistoryEntry entry) {
  if (capacity_ == 0) return;  // 显式关闭记录
  // 表名从**完整** SQL 里解析，截断后的片段可能丢掉 FROM/JOIN。
  if (entry.tables.empty()) entry.tables = extract_tables(entry.sql);
  if (!entry.ok && entry.error_code.empty()) entry.error_code = "failed";
  truncate_sql(&entry);
  std::lock_guard<std::mutex> lk(mu_);
  append_locked(&entry);
  entries_.push_back(std::move(entry));
  while (entries_.size() > capacity_) entries_.pop_front();
}

std::vector<QueryHistoryRow> QueryHistory::list(
    const QueryHistoryFilter& filter, size_t* total) const {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<QueryHistoryRow> out;
  size_t matched = 0;   // 满足过滤条件（含 before_id 游标）的总条数
  size_t skipped = 0;
  size_t index = 0;     // 完整倒序列表里的下标
  for (auto it = entries_.rbegin(); it != entries_.rend(); ++it, ++index) {
    if (!matches_basic(*it, filter)) continue;
    if (filter.has_before_id && filter.before_id > 0 &&
        it->id >= filter.before_id) {
      continue;  // 游标之前（更新）的记录不进入本页
    }
    ++matched;
    if (skipped < filter.offset) {
      ++skipped;
      continue;
    }
    if (filter.limit == 0 || out.size() >= filter.limit) continue;  // 仍需数完 total
    out.push_back(QueryHistoryRow{index, *it});
  }
  if (total) *total = matched;
  return out;
}

bool QueryHistory::find_by_id(uint64_t id, QueryHistoryEntry* out) const {
  if (id == 0) return false;
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
    if (it->id == id) {
      if (out) *out = *it;
      return true;
    }
  }
  return false;
}

bool QueryHistory::at(size_t index_from_newest, QueryHistoryEntry* out) const {
  std::lock_guard<std::mutex> lk(mu_);
  if (index_from_newest >= entries_.size()) return false;
  if (out) *out = entries_[entries_.size() - 1 - index_from_newest];
  return true;
}

void QueryHistory::forget_file() {
  std::lock_guard<std::mutex> lk(mu_);
  entries_.clear();
  next_id_ = 1;
}

size_t QueryHistory::clear() {
  std::lock_guard<std::mutex> lk(mu_);
  const size_t n = entries_.size();
  entries_.clear();
  next_id_ = 1;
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
