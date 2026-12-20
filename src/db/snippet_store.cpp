/**
 * SQL 代码片段库实现 —— 见 include/uvcat/db/snippet_store.h。
 *
 * 自定义片段落盘 <data-dir>/snippets.json，写盘走 0600 + fsync + rename
 * （与 favorite_store.cpp 一致）；内置片段是编译期常量模板，不落盘。
 */
#include "uvcat/db/snippet_store.h"
#include "uvcat/fs_compat.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

using json = nlohmann::json;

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

std::string str_field(const json& obj, const char* key) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) return {};
  return it->get<std::string>();
}

std::vector<std::string> str_array_field(const json& obj, const char* key) {
  std::vector<std::string> out;
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_array()) return out;
  for (const auto& v : *it) {
    if (v.is_string()) out.push_back(v.get<std::string>());
  }
  return out;
}

std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

uint64_t id_number(const std::string& id) {
  if (id.size() < 2 || id[0] != 's') return 0;
  try {
    return std::stoull(id.substr(1));
  } catch (...) {
    return 0;
  }
}

bool kind_valid(const std::string& k) {
  return k == "mysql" || k == "mariadb" || k == "postgres" || k == "sqlite" ||
         k == "sqlserver" || k == "oracle" || k == "redis" || k == "mongodb" ||
         k == "snowflake" || k == "all";
}

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

/// 构造一个内置片段（placeholders 需在 code 中出现）。
Snippet mk(const std::string& id, const std::string& kind,
           const std::string& label, const std::string& name,
           const std::string& remarks, const std::string& code,
           const std::vector<std::string>& ph = {}) {
  Snippet s;
  s.id = id;
  s.kind = kind;
  s.label = label;
  s.name = name;
  s.remarks = remarks;
  s.code = code;
  s.placeholders = ph;
  s.builtin = true;
  return s;
}


}  // namespace

std::string normalize_snippet_kind(const std::string& raw) {
  std::string k = lower_ascii(trim(raw));
  if (k == "postgresql") k = "postgres";
  if (k == "generic") k = "all";
  return k;
}

bool validate_snippet(const Snippet& s, std::string* err) {
  if (trim(s.name).empty()) {
    if (err) *err = "name 不能为空";
    return false;
  }
  if (s.name.size() > 120) {
    if (err) *err = "name 不能超过 120 个字符";
    return false;
  }
  if (!kind_valid(s.kind)) {
    if (err) {
      *err = "未知 kind: " + s.kind +
             "（支持 mysql/mariadb/postgres/sqlite/sqlserver/oracle/"
             "redis/mongodb/snowflake/all）";
    }
    return false;
  }
  if (s.code.empty()) {
    if (err) *err = "code 不能为空";
    return false;
  }
  if (s.code.size() > 100000) {
    if (err) *err = "code 不能超过 100000 字节";
    return false;
  }
  if (s.remarks.size() > 2000) {
    if (err) *err = "remarks 不能超过 2000 个字符";
    return false;
  }
  if (s.label.size() > 100) {
    if (err) *err = "label 不能超过 100 个字符";
    return false;
  }
  for (const auto& p : s.placeholders) {
    if (p.empty()) {
      if (err) *err = "placeholder 不能为空字符串";
      return false;
    }
    if (s.code.find(p) == std::string::npos) {
      if (err) *err = "placeholder \"" + p + "\" 没有出现在 code 中";
      return false;
    }
  }
  return true;
}

std::vector<Snippet> builtin_snippets() {
  std::vector<Snippet> v;
  // ---- 通用 ----
  v.push_back(mk("p-all-tx", "all", "Transaction", "Transaction block",
                 "把多条语句包在一个事务里",
                 "BEGIN;\n\n-- statements\n\nCOMMIT;"));
  v.push_back(mk("p-all-count", "all", "Select", "Count rows",
                 "统计表行数",
                 "SELECT COUNT(*) AS total\nFROM table_name;", {"table_name"}));

  // ---- MySQL / MariaDB ----
  for (const std::string kind : {"mysql", "mariadb"}) {
    const std::string p = "p-" + kind + "-";
    v.push_back(mk(p + "select100", kind, "Select", "Select first 100 rows",
                   "取前 100 行",
                   "SELECT *\nFROM `table_name`\nLIMIT 100;", {"table_name"}));
    v.push_back(mk(p + "create", kind, "DDL", "Create table",
                   "新建 InnoDB 表（自增主键）",
                   "CREATE TABLE `table_name` (\n"
                   "  `id` BIGINT NOT NULL AUTO_INCREMENT,\n"
                   "  `name` VARCHAR(255) NOT NULL,\n"
                   "  `created_at` DATETIME DEFAULT CURRENT_TIMESTAMP,\n"
                   "  PRIMARY KEY (`id`)\n"
                   ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
                   {"table_name"}));
    v.push_back(mk(p + "insert", kind, "DML", "Insert row",
                   "插入一行（参数化占位）",
                   "INSERT INTO `table_name` (`column1`, `column2`)\n"
                   "VALUES (?, ?);", {"table_name", "column1", "column2"}));
    v.push_back(mk(p + "update", kind, "DML", "Update rows",
                   "按条件更新",
                   "UPDATE `table_name`\nSET `column1` = ?\nWHERE `id` = ?;",
                   {"table_name", "column1", "id"}));
    v.push_back(mk(p + "delete", kind, "DML", "Delete rows",
                   "按条件删除",
                   "DELETE FROM `table_name`\nWHERE `id` = ?;",
                   {"table_name", "id"}));
    v.push_back(mk(p + "upsert", kind, "DML", "Upsert (ON DUPLICATE KEY)",
                   "主键冲突时更新",
                   "INSERT INTO `table_name` (`id`, `value`)\n"
                   "VALUES (?, ?)\n"
                   "ON DUPLICATE KEY UPDATE `value` = VALUES(`value`);",
                   {"table_name"}));
    v.push_back(mk(p + "show_tables", kind, "Metadata", "List tables",
                   "列出当前库的表", "SHOW FULL TABLES;"));
    v.push_back(mk(p + "show_create", kind, "Metadata", "Show create table",
                   "查看建表语句",
                   "SHOW CREATE TABLE `table_name`;", {"table_name"}));
  }

  // ---- PostgreSQL ----
  v.push_back(mk("p-pg-select100", "postgres", "Select",
                 "Select first 100 rows", "取前 100 行",
                 "SELECT *\nFROM table_name\nLIMIT 100;", {"table_name"}));
  v.push_back(mk("p-pg-create", "postgres", "DDL", "Create table",
                 "新建表（SERIAL 主键）",
                 "CREATE TABLE table_name (\n"
                 "  id SERIAL PRIMARY KEY,\n"
                 "  name VARCHAR(255) NOT NULL,\n"
                 "  created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP\n"
                 ");", {"table_name"}));
  v.push_back(mk("p-pg-upsert", "postgres", "DML", "Upsert (ON CONFLICT)",
                 "主键冲突时更新",
                 "INSERT INTO table_name (id, value)\n"
                 "VALUES ($1, $2)\n"
                 "ON CONFLICT (id) DO UPDATE SET value = EXCLUDED.value;",
                 {"table_name"}));
  v.push_back(mk("p-pg-list_tables", "postgres", "Metadata", "List tables",
                 "列出当前 schema 的表",
                 "SELECT table_name\nFROM information_schema.tables\n"
                 "WHERE table_schema = 'public' AND table_type = 'BASE TABLE'\n"
                 "ORDER BY table_name;"));
  v.push_back(mk("p-pg-columns", "postgres", "Metadata", "Show columns",
                 "查看表列定义",
                 "SELECT column_name, data_type, is_nullable, column_default\n"
                 "FROM information_schema.columns\n"
                 "WHERE table_schema = 'public' AND table_name = 'table_name'\n"
                 "ORDER BY ordinal_position;", {"table_name"}));

  // ---- SQLite ----
  v.push_back(mk("p-sqlite-select100", "sqlite", "Select",
                 "Select first 100 rows", "取前 100 行",
                 "SELECT *\nFROM \"table_name\"\nLIMIT 100;", {"table_name"}));
  v.push_back(mk("p-sqlite-create", "sqlite", "DDL", "Create table",
                 "新建表（自增主键）",
                 "CREATE TABLE \"table_name\" (\n"
                 "  id INTEGER PRIMARY KEY AUTOINCREMENT,\n"
                 "  name TEXT NOT NULL\n"
                 ");", {"table_name"}));
  v.push_back(mk("p-sqlite-upsert", "sqlite", "DML",
                 "Upsert (ON CONFLICT)", "主键冲突时更新",
                 "INSERT INTO \"table_name\" (id, value)\n"
                 "VALUES (?, ?)\n"
                 "ON CONFLICT(id) DO UPDATE SET value = excluded.value;",
                 {"table_name"}));
  v.push_back(mk("p-sqlite-list_tables", "sqlite", "Metadata",
                 "List tables", "列出表与视图",
                 "SELECT name, type\nFROM sqlite_master\n"
                 "WHERE type IN ('table', 'view')\nORDER BY name;"));

  // ---- SQL Server ----
  v.push_back(mk("p-mssql-select100", "sqlserver", "Select",
                 "Select first 100 rows", "取前 100 行",
                 "SELECT TOP (100) *\nFROM [table_name];", {"table_name"}));
  v.push_back(mk("p-mssql-create", "sqlserver", "DDL", "Create table",
                 "新建表（IDENTITY 主键）",
                 "CREATE TABLE [table_name] (\n"
                 "  [id] INT IDENTITY(1,1) NOT NULL PRIMARY KEY,\n"
                 "  [name] NVARCHAR(255) NOT NULL\n"
                 ");", {"table_name"}));
  v.push_back(mk("p-mssql-merge", "sqlserver", "DML", "Upsert (MERGE)",
                 "MERGE 实现存在则更新、不存在则插入",
                 "MERGE [table_name] AS t\n"
                 "USING (SELECT @id AS id, @value AS value) AS s\n"
                 "  ON t.id = s.id\n"
                 "WHEN MATCHED THEN UPDATE SET t.value = s.value\n"
                 "WHEN NOT MATCHED THEN INSERT (id, value) VALUES (s.id, s.value);",
                 {"table_name"}));
  v.push_back(mk("p-mssql-list_tables", "sqlserver", "Metadata",
                 "List tables", "列出当前数据库的表",
                 "SELECT TABLE_SCHEMA, TABLE_NAME\n"
                 "FROM INFORMATION_SCHEMA.TABLES\n"
                 "WHERE TABLE_TYPE = 'BASE TABLE'\nORDER BY TABLE_SCHEMA, TABLE_NAME;"));

  // ---- Oracle ----
  v.push_back(mk("p-oracle-select100", "oracle", "Select",
                 "Select first 100 rows", "取前 100 行（兼容 11g）",
                 "SELECT *\nFROM table_name\nWHERE ROWNUM <= 100;",
                 {"table_name"}));
  v.push_back(mk("p-oracle-create", "oracle", "DDL", "Create table",
                 "新建表（序列主键）",
                 "CREATE TABLE table_name (\n"
                 "  id NUMBER PRIMARY KEY,\n"
                 "  name VARCHAR2(255) NOT NULL,\n"
                 "  created_at TIMESTAMP DEFAULT SYSTIMESTAMP\n"
                 ");", {"table_name"}));
  v.push_back(mk("p-oracle-merge", "oracle", "DML", "Upsert (MERGE)",
                 "MERGE 实现存在则更新、不存在则插入",
                 "MERGE INTO table_name t\n"
                 "USING (SELECT :id AS id, :value AS value FROM dual) s\n"
                 "  ON (t.id = s.id)\n"
                 "WHEN MATCHED THEN UPDATE SET t.value = s.value\n"
                 "WHEN NOT MATCHED THEN INSERT (id, value) VALUES (s.id, s.value);",
                 {"table_name"}));
  v.push_back(mk("p-oracle-list_tables", "oracle", "Metadata",
                 "List tables", "列出当前用户下的表",
                 "SELECT table_name\nFROM user_tables\nORDER BY table_name;"));

  // ---- Redis ----
  v.push_back(mk("p-redis-scan", "redis", "Keys", "Scan keys",
                 "用 SCAN 遍历键（不要用 KEYS）", "SCAN 0 MATCH * COUNT 100"));
  v.push_back(mk("p-redis-get", "redis", "String", "Get / Set",
                 "读写字符串键", "GET my_key\nSET my_key \"value\" EX 3600",
                 {"my_key"}));

  // ---- MongoDB ----
  v.push_back(mk("p-mongo-find", "mongodb", "Query", "Find documents",
                 "查询集合文档",
                 "db.collection.find({}).limit(100)", {"collection"}));
  v.push_back(mk("p-mongo-count", "mongodb", "Query", "Count documents",
                 "统计集合文档数",
                 "db.collection.countDocuments({})", {"collection"}));

  return v;
}

SnippetStore::SnippetStore(std::string data_dir)
    : data_dir_(std::move(data_dir)) {
  path_ = data_dir_ + "/snippets.json";
}

bool SnippetStore::load(std::string* err) {
  uvcat::fs::create_directories(data_dir_);
  std::ifstream f(path_);
  if (!f) return true;

  std::stringstream ss;
  ss << f.rdbuf();
  const std::string text = ss.str();
  if (text.empty()) {
    std::lock_guard<std::mutex> lk(mu_);
    items_.clear();
    return true;
  }

  std::vector<Snippet> parsed;
  bool bad = false;
  std::string parse_err;
  try {
    const json root = json::parse(text);
    if (!root.is_object()) {
      bad = true;
      parse_err = "根节点不是对象";
    } else {
      auto it = root.find("snippets");
      if (it == root.end() || !it->is_array()) {
        bad = true;
        parse_err = "缺少 snippets 数组";
      } else {
        for (const auto& item : *it) {
          if (!item.is_object()) continue;
          Snippet sn;
          sn.id = str_field(item, "id");
          sn.name = str_field(item, "name");
          if (sn.id.empty() && sn.name.empty()) continue;
          sn.kind = normalize_snippet_kind(str_field(item, "kind"));
          if (sn.kind.empty()) sn.kind = "all";
          sn.label = str_field(item, "label");
          sn.remarks = str_field(item, "remarks");
          sn.code = str_field(item, "code");
          sn.placeholders = str_array_field(item, "placeholders");
          parsed.push_back(std::move(sn));
        }
      }
    }
  } catch (const std::exception& e) {
    bad = true;
    parse_err = e.what();
  }

  if (bad) {
    const auto ts = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    const std::string backup = path_ + ".bad-" + std::to_string(ts);
    const bool moved_aside = uvcat::fs::rename(path_, backup);
    if (err) {
      *err = path_ + ": " + parse_err +
             (moved_aside ? "；已备份为 " + backup
                          : "；改名备份失败，原文件将被覆盖");
    }
    std::lock_guard<std::mutex> lk(mu_);
    items_ = std::move(parsed);
    return true;
  }

  uint64_t max_id = 0;
  for (const auto& sn : parsed) max_id = std::max(max_id, id_number(sn.id));
  {
    std::lock_guard<std::mutex> lk(mu_);
    items_ = std::move(parsed);
    next_id_ = max_id;
  }
  ::chmod(path_.c_str(), 0600);
  return true;
}

bool SnippetStore::save_locked(std::string* err) {
  json root;
  root["version"] = 1;
  json arr = json::array();
  for (const auto& s : items_) {
    json o;
    o["id"] = s.id;
    o["name"] = s.name;
    o["kind"] = s.kind;
    o["label"] = s.label;
    o["remarks"] = s.remarks;
    o["code"] = s.code;
    o["placeholders"] = s.placeholders;
    arr.push_back(std::move(o));
  }
  root["snippets"] = std::move(arr);
  return write_atomic_0600(path_, root.dump(2) + "\n", err);
}

SnippetResult SnippetStore::add(const Snippet& s) {
  SnippetResult r;
  Snippet clean = s;
  clean.name = trim(clean.name);
  clean.kind = normalize_snippet_kind(clean.kind);
  clean.builtin = false;
  if (clean.kind.empty()) clean.kind = "all";
  if (clean.label.empty()) clean.label = "General";
  std::string verr;
  if (!validate_snippet(clean, &verr)) {
    r.code = "bad_request";
    r.error = verr;
    return r;
  }
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& e : items_) {
    if (e.kind == clean.kind && e.name == clean.name) {
      r.code = "duplicate";
      r.error = "同一数据库类型下已存在同名片段: " + clean.name;
      return r;
    }
  }
  clean.id = "s" + std::to_string(++next_id_);
  items_.push_back(clean);
  std::string werr;
  if (!save_locked(&werr)) {
    items_.pop_back();
    --next_id_;
    r.code = "failed";
    r.error = "保存失败: " + werr;
    return r;
  }
  r.ok = true;
  r.id = clean.id;
  return r;
}

SnippetResult SnippetStore::update(const Snippet& s) {
  SnippetResult r;
  if (s.id.empty()) {
    r.code = "bad_request";
    r.error = "缺少 id";
    return r;
  }
  Snippet clean = s;
  clean.name = trim(clean.name);
  clean.kind = normalize_snippet_kind(clean.kind);
  clean.builtin = false;
  std::string verr;
  if (!validate_snippet(clean, &verr)) {
    r.code = "bad_request";
    r.error = verr;
    return r;
  }
  std::lock_guard<std::mutex> lk(mu_);
  size_t idx = items_.size();
  for (size_t i = 0; i < items_.size(); ++i) {
    if (items_[i].id == clean.id) { idx = i; break; }
  }
  if (idx == items_.size()) {
    r.code = "not_found";
    r.error = "片段不存在: " + clean.id;
    return r;
  }
  for (size_t i = 0; i < items_.size(); ++i) {
    if (i != idx && items_[i].kind == clean.kind &&
        items_[i].name == clean.name) {
      r.code = "duplicate";
      r.error = "同一数据库类型下已存在同名片段: " + clean.name;
      return r;
    }
  }
  Snippet old = items_[idx];
  items_[idx] = clean;
  std::string werr;
  if (!save_locked(&werr)) {
    items_[idx] = old;
    r.code = "failed";
    r.error = "保存失败: " + werr;
    return r;
  }
  r.ok = true;
  r.id = clean.id;
  return r;
}

SnippetResult SnippetStore::remove(const std::string& id) {
  SnippetResult r;
  std::lock_guard<std::mutex> lk(mu_);
  size_t idx = items_.size();
  for (size_t i = 0; i < items_.size(); ++i) {
    if (items_[i].id == id) { idx = i; break; }
  }
  if (idx == items_.size()) {
    r.code = "not_found";
    r.error = "片段不存在: " + id;
    return r;
  }
  Snippet old = items_[idx];
  items_.erase(items_.begin() + static_cast<long>(idx));
  std::string werr;
  if (!save_locked(&werr)) {
    items_.push_back(old);
    r.code = "failed";
    r.error = "保存失败: " + werr;
    return r;
  }
  r.ok = true;
  r.id = id;
  return r;
}

std::vector<Snippet> SnippetStore::list() const {
  std::lock_guard<std::mutex> lk(mu_);
  return items_;
}

bool SnippetStore::find(const std::string& id, Snippet* out) const {
  std::lock_guard<std::mutex> lk(mu_);
  for (const auto& s : items_) {
    if (s.id == id) {
      if (out) *out = s;
      return true;
    }
  }
  return false;
}

}  // namespace uvcat
