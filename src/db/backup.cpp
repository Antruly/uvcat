#include "uvcat/db/backup.h"
#include "uvcat/fs_compat.h"

#include <zlib.h>

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace uvcat {


namespace {

std::string now_iso8601() {
  auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += static_cast<char>(c);
    }
  }
  return out;
}

/// TSV 单元格转义：反斜杠、制表、换行、回车
std::string tsv_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (char c : s) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\t': out += "\\t";  break;
      case '\n': out += "\\n";  break;
      case '\r': out += "\\r";  break;
      default:   out.push_back(c);
    }
  }
  return out;
}

/// gzip 写文件
class GzipWriter {
 public:
  explicit GzipWriter(const std::string& path) {
    gz_ = gzopen(path.c_str(), "wb6");
  }
  ~GzipWriter() { close(); }
  void close() { if (gz_) { gzclose(gz_); gz_ = nullptr; } }
  bool ok() const { return gz_ != nullptr; }
  bool write(const std::string& s) {
    if (!gz_) return false;
    return gzwrite(gz_, s.data(), static_cast<unsigned>(s.size())) ==
           static_cast<int>(s.size());
  }
 private:
  gzFile gz_ = nullptr;
};

// ---- 还原用的辅助函数 ----

/// TSV 反转义。`\N`（未被转义的原始标记）表示 NULL。
std::string tsv_unescape(const std::string& s, bool* is_null) {
  *is_null = (s == "\\N");
  if (*is_null) return std::string();
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      switch (s[i + 1]) {
        case '\\': out.push_back('\\'); ++i; break;
        case 't':  out.push_back('\t'); ++i; break;
        case 'n':  out.push_back('\n'); ++i; break;
        case 'r':  out.push_back('\r'); ++i; break;
        default:   out.push_back(s[i]);
      }
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

/// 反转义 manifest 里被 json_escape 处理过的字符串
std::string json_unescape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\' || i + 1 >= s.size()) { out.push_back(s[i]); continue; }
    const char n = s[++i];
    switch (n) {
      case 'n': out.push_back('\n'); break;
      case 'r': out.push_back('\r'); break;
      case 't': out.push_back('\t'); break;
      case 'u':
        // 只处理 BMP 内的 \uXXXX；表名里基本不会出现
        if (i + 4 < s.size()) {
          unsigned cp = 0;
          bool ok = true;
          for (int k = 1; k <= 4; ++k) {
            const char h = s[i + k];
            unsigned d;
            if (h >= '0' && h <= '9') d = h - '0';
            else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
            else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
            else { ok = false; break; }
            cp = cp * 16 + d;
          }
          if (ok) {
            i += 4;
            if (cp < 0x80) out.push_back(static_cast<char>(cp));
            else if (cp < 0x800) {
              out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
              out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
              out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
              out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
              out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
          }
        }
        break;
      default: out.push_back(n);  // \" \\ \/ 等
    }
  }
  return out;
}

/// 按制表符拆 TSV 行（单元格内的制表符已被转义，可直接拆）
std::vector<std::string> split_tsv(const std::string& line) {
  std::vector<std::string> cells;
  std::string cur;
  for (char c : line) {
    if (c == '\t') { cells.push_back(cur); cur.clear(); }
    else cur.push_back(c);
  }
  cells.push_back(cur);
  return cells;
}

bool read_text_file(const std::string& path, std::string* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::stringstream ss;
  ss << f.rdbuf();
  *out = ss.str();
  return true;
}

/// 大小写不敏感查找
size_t find_ci(const std::string& hay, const std::string& needle, size_t from = 0) {
  if (needle.empty()) return from;
  for (size_t i = from; i + needle.size() <= hay.size(); ++i) {
    bool hit = true;
    for (size_t k = 0; k < needle.size(); ++k) {
      if (std::tolower(static_cast<unsigned char>(hay[i + k])) !=
          std::tolower(static_cast<unsigned char>(needle[k]))) {
        hit = false;
        break;
      }
    }
    if (hit) return i;
  }
  return std::string::npos;
}

/// 从 DDL 里读 REFERENCES 后面那个表名（取最后一段，去掉引号）
std::string ddl_reference_name(const std::string& ddl, size_t pos) {
  const size_t n = ddl.size();
  while (pos < n && std::isspace(static_cast<unsigned char>(ddl[pos]))) ++pos;
  std::string last, cur;
  while (pos < n) {
    const char c = ddl[pos];
    if (c == '"' || c == '`' || c == '[') {
      const char close = (c == '[') ? ']' : c;
      ++pos;
      while (pos < n && ddl[pos] != close) cur.push_back(ddl[pos++]);
      if (pos < n) ++pos;
    } else if (c == '.') {
      if (!cur.empty()) last = cur;
      cur.clear();
      ++pos;
    } else if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' ||
               c == '$' || c == '#') {
      cur.push_back(c);
      ++pos;
    } else {
      break;
    }
  }
  if (!cur.empty()) last = cur;
  return last;
}

/// 从 DDL 中解析出被引用的表（只保留备份里也有的表）
std::vector<std::string> ddl_dependencies(const std::string& ddl,
                                          const std::set<std::string>& known) {
  std::vector<std::string> deps;
  size_t p = 0;
  while ((p = find_ci(ddl, "references", p)) != std::string::npos) {
    const std::string name = ddl_reference_name(ddl, p + 10);
    if (known.count(name)) deps.push_back(name);
    p += 10;
  }
  return deps;
}

/// 按外键依赖排序：被引用的表先建、先灌数据。
/// 有环或解析不出依赖时退回原始顺序，保证不会死循环。
std::vector<std::string> order_tables_by_dependency(
    const std::vector<std::string>& tables,
    const std::map<std::string, std::string>& ddl_by_table) {
  const std::set<std::string> known(tables.begin(), tables.end());
  std::map<std::string, std::vector<std::string>> deps;
  for (const auto& t : tables) {
    auto it = ddl_by_table.find(t);
    if (it != ddl_by_table.end()) deps[t] = ddl_dependencies(it->second, known);
  }

  std::set<std::string> remaining(tables.begin(), tables.end());
  std::vector<std::string> ordered;
  ordered.reserve(tables.size());
  while (!remaining.empty()) {
    bool progressed = false;
    for (const auto& t : tables) {
      if (!remaining.count(t)) continue;
      bool ready = true;
      for (const auto& d : deps[t]) {
        if (d != t && remaining.count(d)) { ready = false; break; }
      }
      if (ready) {
        ordered.push_back(t);
        remaining.erase(t);
        progressed = true;
      }
    }
    if (!progressed) {  // 循环依赖：保持剩余表的原始顺序
      for (const auto& t : tables) {
        if (remaining.count(t)) ordered.push_back(t);
      }
      break;
    }
  }
  return ordered;
}

/// 把 DDL 里的表名改写为目标库下、备份里的表名。
/// 备份中的 DDL 是原始语句（MySQL 不带库名，PG/SQL Server 带原库名），
/// 直接执行会落到连接默认库，或落到原库。
std::string qualify_ddl(std::string ddl, const std::string& table,
                        const std::string& target_schema,
                        MetadataProvider& meta) {
  while (!ddl.empty() &&
         (std::isspace(static_cast<unsigned char>(ddl.back())) ||
          ddl.back() == ';')) {
    ddl.pop_back();
  }
  const size_t ct = find_ci(ddl, "create table");
  if (ct == std::string::npos) return ddl;
  const size_t lp = ddl.find('(', ct + 12);
  if (lp == std::string::npos) return ddl;
  return ddl.substr(0, ct) + "CREATE TABLE " +
         meta.quote_ident(target_schema) + "." + meta.quote_ident(table) +
         " " + ddl.substr(lp);
}

/// 读出 gz 文件里的行（不含换行）。返回 false 表示打不开。
bool read_gz_lines(const std::string& path,
                   const std::function<void(const std::string&)>& on_line) {
  gzFile gz = gzopen(path.c_str(), "rb");
  if (!gz) return false;
  std::string line;
  char buf[8192];
  int n;
  while ((n = gzread(gz, buf, sizeof buf)) > 0) {
    for (int i = 0; i < n; ++i) {
      if (buf[i] == '\n') {
        on_line(line);
        line.clear();
      } else {
        line.push_back(buf[i]);
      }
    }
  }
  if (!line.empty()) on_line(line);
  gzclose(gz);
  return true;
}

}  // namespace

bool BackupService::backup_schema(const std::string& schema,
                                  const std::string& out_dir,
                                  const BackupOptions& opt,
                                  BackupReport* report, std::string* err) {
  report->output_dir = out_dir;
  report->schema = schema;
  uvcat::fs::create_directories(out_dir + "/schema");
  if (!uvcat::fs::create_directories(out_dir + "/data")) {
    if (err) *err = "创建目录失败: " + out_dir;
    return false;
  }

  std::vector<TableInfo> tables;
  if (!meta_.list_tables(schema, &tables, err)) return false;

  std::ostringstream manifest_tables;
  bool first = true;
  for (const auto& t : tables) {
    if (t.type != "BASE TABLE") continue;    // 视图不备份数据
    ++report->tables;

    // 结构
    if (opt.include_schema) {
      std::string ddl, e;
      if (meta_.show_create_table(schema, t.name, &ddl, &e)) {
        std::ofstream f(out_dir + "/schema/" + t.name + ".sql", std::ios::binary);
        f << ddl << ";\n";
      } else {
        report->errors.push_back("schema " + t.name + ": " + e);
      }
    }

    // 数据
    uint64_t rows = 0, bytes = 0;
    if (opt.include_data) {
      std::string e;
      if (!write_table_data(schema, t.name, out_dir, opt, &rows, &bytes, &e)) {
        report->errors.push_back("data " + t.name + ": " + e);
      }
    }
    report->total_rows += rows;
    report->bytes_written += bytes;

    if (!first) manifest_tables << ',';
    first = false;
    manifest_tables << "{\"name\":\"" << json_escape(t.name) << "\""
                    << ",\"rows\":" << rows
                    << ",\"data_bytes\":" << bytes << "}";
  }

  // manifest
  std::ofstream mf(out_dir + "/manifest.json", std::ios::binary);
  mf << "{\n"
     << "  \"format\": \"uvcat-backup\",\n"
     << "  \"version\": 1,\n"
     << "  \"created_at\": \"" << now_iso8601() << "\",\n"
     << "  \"source\": {\"backend\": \"" << json_escape(sess_.backend())
     << "\", \"schema\": \"" << json_escape(schema) << "\"},\n"
     << "  \"tables\": [" << manifest_tables.str() << "]\n"
     << "}\n";
  return true;
}

bool BackupService::backup_table(const std::string& schema,
                                 const std::string& table,
                                 const std::string& out_dir,
                                 const BackupOptions& opt,
                                 BackupReport* report, std::string* err) {
  uvcat::fs::create_directories(out_dir + "/schema");
  uvcat::fs::create_directories(out_dir + "/data");
  report->output_dir = out_dir;
  report->schema = schema;

  if (opt.include_schema) {
    std::string ddl;
    if (meta_.show_create_table(schema, table, &ddl, err)) {
      std::ofstream f(out_dir + "/schema/" + table + ".sql", std::ios::binary);
      f << ddl << ";\n";
    } else {
      return false;
    }
  }
  if (opt.include_data) {
    uint64_t rows = 0, bytes = 0;
    if (!write_table_data(schema, table, out_dir, opt, &rows, &bytes, err))
      return false;
    report->total_rows = rows;
    report->bytes_written = bytes;
    report->tables = 1;
  }
  return true;
}

bool BackupService::write_table_data(const std::string& schema,
                                     const std::string& table,
                                     const std::string& out_dir,
                                     const BackupOptions& opt,
                                     uint64_t* rows_out, uint64_t* bytes_out,
                                     std::string* err) {
  std::vector<ColumnInfo> cols;
  if (!meta_.list_columns(schema, table, &cols, err)) return false;
  if (cols.empty()) { if (err) *err = "无列信息"; return false; }

  const std::string path = out_dir + "/data/" + table + ".tsv.gz";
  GzipWriter w(path);
  if (!w.ok()) { if (err) *err = "无法写入 " + path; return false; }

  // 表头（列名）
  std::string header;
  for (size_t i = 0; i < cols.size(); ++i) {
    if (i) header.push_back('\t');
    header += tsv_escape(cols[i].name);
  }
  header.push_back('\n');
  if (!w.write(header)) { if (err) *err = "写表头失败"; return false; }

  // 分块读取
  uint64_t total = 0;
  size_t offset = 0;
  const size_t batch = opt.batch_rows ? opt.batch_rows : 1000;
  bool more = true;
  while (more) {
    std::ostringstream sql;
    sql << "SELECT ";
    for (size_t i = 0; i < cols.size(); ++i) {
      if (i) sql << ", ";
      sql << meta_.quote_ident(cols[i].name);
    }
    sql << " FROM " << meta_.quote_ident(schema) << "."
        << meta_.quote_ident(table)
        << " LIMIT " << batch << " OFFSET " << offset;

    ResultSet rs = sess_.query(sql.str());
    if (!rs.ok) { if (err) *err = rs.error; return false; }
    if (rs.rows.empty()) break;

    for (const auto& row : rs.rows) {
      std::string line;
      for (size_t i = 0; i < row.size(); ++i) {
        if (i) line.push_back('\t');
        // \N 表示 NULL，输出为空字段并保留原始标记
        if (row[i] == "\\N") {
          line += "\\N";
        } else {
          std::string v = row[i];
          if (opt.mask_value && i < cols.size())
            v = opt.mask_value(table, cols[i].name, v);
          line += tsv_escape(v);
        }
      }
      line.push_back('\n');
      if (!w.write(line)) { if (err) *err = "写入失败"; return false; }
      ++total;
      if (opt.max_rows_per_table && total >= opt.max_rows_per_table) {
        more = false;
        break;
      }
    }
    offset += rs.rows.size();
    if (rs.rows.size() < batch) break;
    if (opt.progress) opt.progress(table, total, 0);
  }

  w.close();          // 必须先关闭 gzip 才会 flush 完，file_size 才准确
  *rows_out = total;
  std::error_code fec;
  uvcat::fs::file_size(path, bytes_out);
  if (fec) *bytes_out = 0;
  return true;
}

bool BackupService::restore(const std::string& backup_dir,
                            const std::string& target_schema,
                            const RestoreOptions& opt,
                            RestoreReport* report, std::string* err) {
  const auto t0 = std::chrono::steady_clock::now();
  report->backup_dir = backup_dir;
  report->dry_run = opt.dry_run;
  report->cancelled = false;
  report->source_schema.clear();
  report->target_schema.clear();
  report->statements = 0;
  report->rows = 0;
  report->conflicts.clear();
  report->objects.clear();

  if (!has_cap(sess_.capabilities(), DbCapability::Sql)) {
    if (err) *err = "该后端不支持 SQL 还原";
    return false;
  }

  std::string manifest;
  if (!read_text_file(backup_dir + "/manifest.json", &manifest)) {
    if (err) *err = "不是 uvcat 备份目录（缺 manifest.json）";
    return false;
  }
  if (manifest.find("\"format\": \"uvcat-backup\"") == std::string::npos &&
      manifest.find("\"format\":\"uvcat-backup\"") == std::string::npos) {
    if (err) *err = "manifest 格式不符";
    return false;
  }

  // 从 manifest 提取原库名与表名列表。
  // 备份写出的格式是 "schema": "x" / "name":"y"，两种都兼容。
  {
    size_t sp = manifest.find("\"schema\"");
    if (sp != std::string::npos) {
      sp = manifest.find(':', sp);
      if (sp != std::string::npos) {
        ++sp;
        while (sp < manifest.size() &&
               std::isspace(static_cast<unsigned char>(manifest[sp]))) ++sp;
        if (sp < manifest.size() && manifest[sp] == '"') {
          const size_t e = manifest.find('"', sp + 1);
          if (e != std::string::npos)
            report->source_schema =
                json_unescape(manifest.substr(sp + 1, e - sp - 1));
        }
      }
    }
  }

  std::vector<std::string> tables;
  size_t p = 0;
  while ((p = manifest.find("\"name\"", p)) != std::string::npos) {
    p = manifest.find(':', p + 6);
    if (p == std::string::npos) break;
    ++p;
    while (p < manifest.size() &&
           std::isspace(static_cast<unsigned char>(manifest[p]))) ++p;
    if (p >= manifest.size() || manifest[p] != '"') continue;
    const size_t e = manifest.find('"', p + 1);
    if (e == std::string::npos) break;
    tables.push_back(json_unescape(manifest.substr(p + 1, e - p - 1)));
    p = e + 1;
  }
  if (tables.empty()) { if (err) *err = "manifest 里没有表"; return false; }

  report->target_schema =
      target_schema.empty() ? report->source_schema : target_schema;
  const std::string& target = report->target_schema;
  if (target.empty()) { if (err) *err = "缺少目标库名"; return false; }

  // 目标库存在性：list_schemas 成功且不含目标库时提前失败。
  // 有些后端（非命名空间模型）不支持，失败就跳过这项校验。
  {
    std::vector<SchemaInfo> schemas;
    std::string list_err;
    if (meta_.list_schemas(&schemas, &list_err)) {
      bool found = false;
      for (const auto& s : schemas) {
        if (s.name == target) { found = true; break; }
      }
      if (!found) {
        if (err) *err = "目标库不存在: " + target;
        return false;
      }
    }
  }

  // 读回结构 DDL，并按外键依赖排序（被引用的表先建、先灌数据）。
  std::map<std::string, std::string> ddl_by_table;
  for (const auto& t : tables) {
    std::string ddl;
    if (read_text_file(backup_dir + "/schema/" + t + ".sql", &ddl) &&
        !ddl.empty()) {
      ddl_by_table[t] = ddl;
    }
  }
  const std::vector<std::string> ordered =
      order_tables_by_dependency(tables, ddl_by_table);

  // 冲突检测：目标已有同名对象时，overwrite=false 不做任何写操作。
  std::map<std::string, bool> exists;
  {
    std::vector<TableInfo> current;
    std::string list_err;
    if (!meta_.list_tables(target, &current, &list_err)) {
      if (err) *err = "读取目标库对象失败: " + list_err;
      return false;
    }
    for (const auto& ti : current) exists[ti.name] = true;
  }
  if (!opt.overwrite) {
    for (const auto& t : ordered) {
      if (exists.count(t)) {
        report->conflicts.push_back(t);
        report->objects.push_back({t, "table", "conflict", "目标已存在，未执行", 0});
      }
    }
  }
  if (!report->conflicts.empty()) {
    if (err) {
      *err = "目标库已有 " + std::to_string(report->conflicts.size()) +
             " 个同名对象，未执行任何写操作（overwrite=false）";
    }
    report->elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
    return false;
  }

  bool any_failed = false;
  bool restore_cancelled = false;
  auto elapsed = [&]() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
  };
  std::shared_ptr<JobControl> ctl = opt.control;
  auto checkpoint = [&]() -> bool {
    if (ctl && !ctl->checkpoint()) { restore_cancelled = true; return false; }
    return true;
  };
  const uint64_t tables_total_r = static_cast<uint64_t>(ordered.size());
  auto emit_progress = [&](const std::string& phase, const std::string& table,
                           uint64_t tables_done, uint64_t rows_done) {
    if (!opt.on_progress) return;
    TaskProgress p;
    p.phase = phase;
    p.current_table = table;
    p.tables_done = tables_done;
    p.tables_total = tables_total_r;
    p.rows_done = rows_done;
    if (tables_total_r > 0) {
      int pc = static_cast<int>(tables_done * 100 / tables_total_r);
      if (pc > 99) pc = 99;
      p.percent = pc;
    } else {
      p.percent = 99;
    }
    p.message = table.empty() ? "正在还原" : ("正在还原 " + table);
    opt.on_progress(p);
  };
  emit_progress("restoring", "", 0, 0);
  if (!checkpoint()) {
    if (err) *err = "已取消";
    report->cancelled = true;
    report->elapsed_ms = elapsed();
    return false;
  }

  // overwrite=true 时先按依赖倒序 DROP 所有已存在的表：
  // 被引用的父表不能先删，必须先删子表。
  // 只有重建结构时才 DROP，避免只灌数据时误删目标表。
  std::map<std::string, std::string> drop_errors;
  if (opt.overwrite && opt.create_tables) {
    std::vector<std::string> existing;
    for (const auto& t : ordered) {
      if (exists.count(t)) existing.push_back(t);
    }
    if (opt.dry_run) {
      report->statements += existing.size();
    } else {
      for (auto it = existing.rbegin(); it != existing.rend(); ++it) {
        ResultSet dr = sess_.query("DROP TABLE " + meta_.quote_ident(target) +
                                   "." + meta_.quote_ident(*it));
        ++report->statements;
        if (dr.ok) {
          exists.erase(*it);
        } else {
          drop_errors[*it] = "DROP TABLE 失败: " + dr.error;
        }
      }
    }
  }

  uint64_t tables_done_r = 0;
  for (const auto& t : ordered) {
    if (!checkpoint()) {
      if (err) *err = "已取消";
      report->cancelled = true;
      report->elapsed_ms = elapsed();
      return false;
    }
    emit_progress("restoring", t, tables_done_r, report->rows);
    bool table_ready = true;
    if (drop_errors.count(t)) {
      report->objects.push_back({t, "table", "failed", drop_errors[t], 0});
      table_ready = false;
      any_failed = true;
    }

    // ---- 结构 ----
    if (opt.create_tables && table_ready) {
      std::string ddl = ddl_by_table.count(t) ? ddl_by_table[t] : std::string();
      if (ddl.empty()) {
        report->objects.push_back(
            {t, "table", "skipped", "备份目录缺少 schema/" + t + ".sql", 0});
        table_ready = false;
      } else if (opt.dry_run) {
        report->statements += 1;  // CREATE（DROP 已在上面的 existing 统计里）
        report->objects.push_back({t, "table", "planned", "", 0});
      } else {
        ResultSet cr = sess_.query(qualify_ddl(ddl, t, target, meta_));
        ++report->statements;
        if (cr.ok) {
          report->objects.push_back({t, "table", "ok", "", 0});
        } else {
          report->objects.push_back(
              {t, "table", "failed", "CREATE TABLE 失败: " + cr.error, 0});
          table_ready = false;
          any_failed = true;
        }
      }
    }

    // ---- 数据 ----
    if (opt.insert_data) {
      const std::string data_path = backup_dir + "/data/" + t + ".tsv.gz";
      if (!uvcat::fs::exists(data_path)) {
        report->objects.push_back({t, "data", "skipped", "备份目录缺少数据文件", 0});
        ++tables_done_r;
        emit_progress("restoring", t, tables_done_r, report->rows);
        continue;
      }
      if (!table_ready) {
        report->objects.push_back(
            {t, "data", "skipped", "表结构未就绪，未写入数据", 0});
        ++tables_done_r;
        emit_progress("restoring", t, tables_done_r, report->rows);
        continue;
      }

      bool header_seen = false;
      std::vector<std::string> columns;
      std::string first_error;
      uint64_t rows = 0;
      uint64_t row_no = 0;
      const bool opened = read_gz_lines(
          data_path, [&](const std::string& line) {
            if (!header_seen) {
              header_seen = true;
              for (const auto& c : split_tsv(line)) {
                bool is_null = false;
                columns.push_back(tsv_unescape(c, &is_null));
              }
              return;
            }
            ++row_no;
            if ((row_no & 63u) == 0) {
              if (ctl && !ctl->checkpoint()) { restore_cancelled = true; return; }
              if (opt.on_progress) {
                TaskProgress p;
                p.phase = "restoring";
                p.current_table = t;
                p.tables_done = tables_done_r;
                p.tables_total = tables_total_r;
                p.rows_done = report->rows + rows;
                p.percent = tables_total_r > 0
                    ? static_cast<int>(tables_done_r * 100 / tables_total_r) : -1;
                if (p.percent > 99) p.percent = 99;
                p.message = "正在还原 " + t;
                opt.on_progress(p);
              }
            }
            if (restore_cancelled) return;
            if (!first_error.empty()) return;  // 已失败，仅继续计数
            if (opt.dry_run) {
              ++rows;
              ++report->statements;  // 每行一条 INSERT
              return;
            }
            if (columns.empty()) {
              first_error = "数据文件缺少表头";
              return;
            }
            const std::vector<std::string> cells = split_tsv(line);
            if (cells.size() != columns.size()) {
              first_error = "第 " + std::to_string(row_no) + " 行列数 " +
                            std::to_string(cells.size()) + " 与表头 " +
                            std::to_string(columns.size()) + " 不一致";
              return;
            }

            std::ostringstream sql;
            sql << "INSERT INTO " << meta_.quote_ident(target) << "."
                << meta_.quote_ident(t) << " (";
            for (size_t i = 0; i < columns.size(); ++i) {
              if (i) sql << ", ";
              sql << meta_.quote_ident(columns[i]);
            }
            sql << ") VALUES (";
            std::vector<std::string> params;
            for (size_t i = 0; i < cells.size(); ++i) {
              if (i) sql << ", ";
              bool is_null = false;
              std::string v = tsv_unescape(cells[i], &is_null);
              if (is_null) {
                sql << "NULL";  // 参数化接口无法表达 NULL，这里写 SQL 字面量
              } else {
                sql << meta_.placeholder(params.size() + 1);
                params.push_back(std::move(v));
              }
            }
            sql << ")";

            ResultSet rs = params.empty() ? sess_.query(sql.str())
                                          : sess_.query(sql.str(), params);
            ++report->statements;
            if (!rs.ok) {
              first_error = "第 " + std::to_string(row_no) + " 行: " + rs.error;
              return;
            }
            ++rows;
          });

      if (restore_cancelled) {
        report->cancelled = true;
        if (err) *err = "已取消";
        report->elapsed_ms = elapsed();
        return false;
      }
      if (!opened) {
        report->objects.push_back(
            {t, "data", "failed", "打不开数据文件: " + data_path, 0});
        any_failed = true;
        continue;
      }
      report->rows += rows;
      ++tables_done_r;
      emit_progress("restoring", t, tables_done_r, report->rows);
      if (!first_error.empty()) {
        report->objects.push_back({t, "data", "failed", first_error, rows});
        any_failed = true;
      } else {
        report->objects.push_back(
            {t, "data", opt.dry_run ? "planned" : "ok", "", rows});
      }
      if (opt.progress && !opt.dry_run) opt.progress(t, rows);
    }
  }

  report->elapsed_ms = elapsed();
  if (any_failed) {
    if (err) *err = "部分对象还原失败，详见 objects";
    return false;
  }
  return true;
}

bool BackupService::dump_sql(const std::string& schema, const std::string& out_file,
                             const BackupOptions& opt, BackupReport* report,
                             std::string* err) {
  report->output_dir = out_file;
  report->schema = schema;
  std::shared_ptr<JobControl> ctl = opt.control;
  auto cancelled = [&]() -> bool {
    return ctl && ctl->is_cancelled();
  };
  auto calc_percent = [](uint64_t rows_done, uint64_t rows_total,
                         uint64_t tables_done, uint64_t tables_total) -> int {
    double f = 0.0;
    if (rows_total > 0)
      f = static_cast<double>(rows_done) / static_cast<double>(rows_total);
    else if (tables_total > 0)
      f = static_cast<double>(tables_done) / static_cast<double>(tables_total);
    int pc = static_cast<int>(f * 100.0);
    if (pc < 0) pc = 0;
    if (pc > 99) pc = 99;
    return pc;
  };
  auto emit = [&](const std::string& phase, const std::string& table,
                  uint64_t rows_done, uint64_t rows_total,
                  uint64_t tables_done, uint64_t tables_total,
                  uint64_t processed_bytes, const std::string& msg) {
    if (!opt.on_progress) return;
    TaskProgress p;
    p.percent = calc_percent(rows_done, rows_total, tables_done, tables_total);
    p.phase = phase;
    p.message = msg;
    p.current_table = table;
    p.processed_bytes = processed_bytes;
    p.total_bytes = 0;
    p.tables_done = tables_done;
    p.tables_total = tables_total;
    p.rows_done = rows_done;
    p.rows_total = rows_total;
    opt.on_progress(p);
  };
  auto fail_cancel = [&]() -> bool {
    report->cancelled = true;
    report->code = "cancelled";
    if (err) *err = "已取消";
    return false;
  };
  if (ctl && !ctl->checkpoint()) return fail_cancel();

  std::vector<TableInfo> all_tables;
  if (!meta_.list_tables(schema, &all_tables, err)) return false;
  std::vector<TableInfo> tables;
  for (size_t i = 0; i < all_tables.size(); ++i)
    if (all_tables[i].type == "BASE TABLE") tables.push_back(all_tables[i]);
  const uint64_t tables_total = tables.size();

  // 统计总行数（算不出则退回按表数估算百分比）
  uint64_t rows_total = 0;
  for (size_t i = 0; i < tables.size(); ++i) {
    if (ctl && !ctl->checkpoint()) return fail_cancel();
    emit("preparing", tables[i].name, 0, rows_total, 0, tables_total, 0,
         "正在统计行数");
    ResultSet cr = sess_.query("SELECT COUNT(*) FROM " +
                               meta_.quote_ident(schema) + "." +
                               meta_.quote_ident(tables[i].name));
    if (cr.ok && !cr.rows.empty() && !cr.rows[0].empty()) {
      long long n = std::atoll(cr.rows[0][0].c_str());
      if (n > 0) rows_total += static_cast<uint64_t>(n);
    }
  }
  if (opt.max_rows_per_table > 0 && !tables.empty() &&
      rows_total > tables.size() * opt.max_rows_per_table)
    rows_total = tables.size() * opt.max_rows_per_table;

  if (ctl && !ctl->checkpoint()) return fail_cancel();
  std::ofstream out(out_file, std::ios::binary);
  if (!out) { if (err) *err = "无法写入 " + out_file; return false; }

  out << "-- uvcat SQL dump\n"
      << "-- schema: " << schema << "\n"
      << "-- created: " << now_iso8601() << "\n\n"
      << "SET NAMES utf8mb4;\n\n";

  uint64_t tables_done = 0;
  uint64_t rows_done = 0;
  std::streamoff last_emit_bytes = 0;
  const std::string phase = "backup";
  emit(phase, "", rows_done, rows_total, tables_done, tables_total,
       static_cast<uint64_t>(out.tellp()), "开始导出 SQL");

  for (size_t ti = 0; ti < tables.size(); ++ti) {
    const TableInfo& t = tables[ti];
    if (ctl && !ctl->checkpoint()) { out.close(); return fail_cancel(); }
    ++report->tables;

    std::string ddl;
    if (meta_.show_create_table(schema, t.name, &ddl, err)) {
      out << "DROP TABLE IF EXISTS " << meta_.quote_ident(t.name) << ";\n";
      out << ddl << ";\n\n";
    }
    if (opt.include_data) {
      std::vector<ColumnInfo> cols;
      if (meta_.list_columns(schema, t.name, &cols, err)) {
        ResultSet rs = sess_.query("SELECT * FROM " +
                                   meta_.quote_ident(schema) + "." +
                                   meta_.quote_ident(t.name));
        if (!rs.ok) {
          report->errors.push_back(t.name + ": " + rs.error);
        } else {
          uint64_t rows_in_table = 0;
          for (size_t ri = 0; ri < rs.rows.size(); ++ri) {
            const auto& row = rs.rows[ri];
            if ((ri & 15) == 0) {
              if (ctl && !ctl->checkpoint()) {
                out.close();
                return fail_cancel();
              }
            }
            out << "INSERT INTO " << meta_.quote_ident(t.name) << " (";
            for (size_t i = 0; i < cols.size(); ++i) {
              if (i) out << ", ";
              out << meta_.quote_ident(cols[i].name);
            }
            out << ") VALUES (";
            for (size_t i = 0; i < row.size(); ++i) {
              if (i) out << ", ";
              if (row[i] == "\\N") {
                out << "NULL";
              } else {
                std::string v = row[i];
                if (opt.mask_value && i < cols.size())
                  v = opt.mask_value(t.name, cols[i].name, v);
                out << meta_.quote_literal(v);
              }
            }
            out << ");\n";
            ++report->total_rows;
            ++rows_done;
            ++rows_in_table;
            std::streamoff cur = out.tellp();
            if (cur - last_emit_bytes >= 65536) {
              last_emit_bytes = cur;
              emit(phase, t.name, rows_done, rows_total, tables_done,
                   tables_total, static_cast<uint64_t>(cur),
                   "正在导出 " + t.name);
            }
            if (opt.max_rows_per_table > 0 &&
                rows_in_table >= opt.max_rows_per_table)
              break;
          }
        }
      }
      out << "\n";
    }
    ++tables_done;
    report->bytes_written = static_cast<uint64_t>(out.tellp());
    last_emit_bytes = out.tellp();
    emit(phase, t.name, rows_done, rows_total, tables_done, tables_total,
         report->bytes_written, "已导出表 " + t.name);
    if (ctl && !ctl->checkpoint()) { out.close(); return fail_cancel(); }
  }
  out.flush();
  if (!out.good()) {
    report->errors.push_back("写入 SQL 失败: " + out_file);
    if (err) *err = "写入 SQL 文件失败（磁盘满或配额不足）: " + out_file;
    out.close();
    return false;
  }
  report->bytes_written = static_cast<uint64_t>(out.tellp());
  return true;
}

bool BackupService::is_backup_dir(const std::string& path, std::string* schema) {
  std::ifstream mf(path + "/manifest.json");
  if (!mf) return false;
  std::stringstream ss;
  ss << mf.rdbuf();
  const std::string s = ss.str();
  if (s.find("uvcat-backup") == std::string::npos) return false;
  if (schema) {
    size_t p = s.find("\"schema\": \"");
    if (p != std::string::npos) {
      p += 12;
      size_t e = s.find('"', p);
      if (e != std::string::npos) *schema = s.substr(p, e - p);
    }
  }
  return true;
}

bool BackupService::probe_nb3(const std::string& path, std::string* report) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { *report = "无法打开 " + path; return false; }
  char head[16] = {};
  f.read(head, sizeof head);
  const size_t n = static_cast<size_t>(f.gcount());

  std::ostringstream o;
  o << "文件: " << path << "\n"
    << "前 " << n << " 字节: ";
  for (size_t i = 0; i < n; ++i) {
    char b[8];
    std::snprintf(b, sizeof b, "%02x ", static_cast<unsigned char>(head[i]));
    o << b;
  }
  o << "\n\n结论: 该文件不是可解析的 .uvb / .nb3 归档（tar + gzip + JSON）。\n"
       "`.uvb` 与 `.nb3` 同构，读取按内容判断；拿到样本后可用 "
       "scripts/nb3-probe.py 分析其结构。\n"
       "uvcat 自身的备份格式见 docs/BACKUP-SYNC.md。\n";
  *report = o.str();
  return false;   // 明确表示「未实现」
}

}  // namespace uvcat
