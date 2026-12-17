/**
 * `.uvb` 读取实现 —— 纯自研 tar + gzip + JSON 解析，不依赖外部命令。
 *
 * `.uvb` 与 `.nb3` 同构：归档结构完全一致，`.nb3` 只是兼容的协议名。
 * 文件名保留 `nb3` 是内部实现名；对外可见文案一律用 `uvb`。
 */
#include "uvcat/db/nb3.h"
#include "uvcat/uvb_archive.h"

#include <zlib.h>

#include <cstdint>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace uvcat {

using uvb::TarEntry;
using uvb::gunzip;
using uvb::json_str;
using uvb::json_str_array;
using uvb::list_tar;
using uvb::read_file;
using uvb::sha1_hex;

bool Nb3Reader::read_metadata(const std::string& path, Nb3Backup* out,
                              std::string* err) {
  std::string data;
  if (!read_file(path, &data, err)) return false;
  if (data.empty()) {
    if (err) *err = "空文件: " + path;
    return false;
  }

  std::vector<TarEntry> entries;
  if (!list_tar(data, &entries, err)) return false;

  const TarEntry* root_meta = nullptr;
  for (const auto& e : entries) {
    if (e.name == "meta.json") { root_meta = &e; break; }
  }
  if (!root_meta) { if (err) *err = "不是 uvb 备份：缺少 meta.json"; return false; }

  const std::string meta(data.data() + root_meta->offset, root_meta->size);
  out->meta_version = json_str(meta, "MetaVersion");
  out->database_type = json_str(meta, "DatabaseType");
  out->schema = json_str(meta, "Schema");
  out->start_time = json_str(meta, "StartTime");
  out->end_time = json_str(meta, "EndTime");
  out->encryption = json_str(meta, "Encryption");
  out->comment = json_str(meta, "Comment");

  // 遍历 Objects 数组：每个对象有 UUID / Type / Name / Metadata.Filename
  out->objects.clear();
  size_t pos = meta.find("\"Objects\"");
  if (pos == std::string::npos) { if (err) *err = "meta.json 缺 Objects"; return false; }
  pos = meta.find('[', pos);
  if (pos == std::string::npos) return false;

  size_t cursor = pos + 1;
  while ((cursor = meta.find('{', cursor)) != std::string::npos) {
    // 找到匹配的 }
    int depth = 0;
    size_t e = cursor;
    for (; e < meta.size(); ++e) {
      if (meta[e] == '{') ++depth;
      else if (meta[e] == '}') { if (--depth == 0) break; }
      else if (meta[e] == '[') ++depth;
      else if (meta[e] == ']') --depth;
    }
    if (e >= meta.size()) break;
    std::string obj = meta.substr(cursor, e - cursor + 1);

    Nb3Object o;
    o.uuid = json_str(obj, "UUID");
    o.type = json_str(obj, "Type");
    o.name = json_str(obj, "Name");
    o.rows = json_str(obj, "Rows");

    const std::string meta_file = json_str(obj, "Filename");
    if (!meta_file.empty()) {
      for (const auto& me : entries) {
        if (me.name == meta_file) {
          std::string gz;
          if (gunzip(data.data() + me.offset, me.size, &gz, err)) {
            o.ddl = json_str(gz, "DDL");
            o.fields = json_str_array(gz, "Fields");
            o.trigger_ddl = json_str_array(gz, "TriggerDDL");
            o.index_ddl = json_str_array(gz, "IndexDDL");
            // Data 数组里的每个 filename
            size_t dp = gz.find("\"Data\"");
            if (dp != std::string::npos) {
              size_t c2 = gz.find('[', dp);
              if (c2 != std::string::npos) {
                size_t cc = c2 + 1;
                while ((cc = gz.find('{', cc)) != std::string::npos) {
                  int d2 = 0; size_t e2 = cc;
                  for (; e2 < gz.size(); ++e2) {
                    if (gz[e2] == '{') ++d2;
                    else if (gz[e2] == '}') { if (--d2 == 0) break; }
                  }
                  if (e2 >= gz.size()) break;
                  std::string dobj = gz.substr(cc, e2 - cc + 1);
                  Nb3DataFile df;
                  df.filename = json_str(dobj, "Filename");
                  df.checksum = json_str(dobj, "Checksum");
                  if (!df.filename.empty()) o.data_files.push_back(df);
                  cc = e2 + 1;
                }
              }
            }
          }
          break;
        }
      }
    }
    out->objects.push_back(std::move(o));
    cursor = e + 1;
    // 跳出 Objects 数组
    if (cursor < meta.size() && meta[cursor] == ']') break;
  }
  return true;
}

bool Nb3Reader::read_object_data(const std::string& path, const Nb3Object& obj,
                                 std::vector<std::string>* rows,
                                 std::string* err) {
  std::string data;
  if (!read_file(path, &data, err)) return false;
  if (data.empty()) {
    if (err) *err = "空文件: " + path;
    return false;
  }
  std::vector<TarEntry> entries;
  if (!list_tar(data, &entries, err)) return false;

  for (const auto& df : obj.data_files) {
    const TarEntry* e = nullptr;
    for (const auto& t : entries) {
      if (t.name == df.filename) { e = &t; break; }
    }
    if (!e) { if (err) *err = "找不到 " + df.filename; return false; }

    std::string text;
    if (!gunzip(data.data() + e->offset, e->size, &text, err)) return false;

    // 参考实现 用 RS(0x1e) + LF 作为记录分隔符；兼容纯 LF 的老格式
    std::string cur;
    for (char c : text) {
      if (c == '\x1e') {
        if (!cur.empty()) { rows->push_back(cur); cur.clear(); }
      } else if (c == '\n') {
        // 0x1e 之后的换行跳过；若无 RS 则按 LF 分段
        if (!cur.empty()) { if (!cur.empty() && cur.back()=='\r') cur.pop_back();
                            rows->push_back(cur); cur.clear(); }
      } else {
        cur.push_back(c);
      }
    }
    if (!cur.empty()) rows->push_back(cur);
  }
  return true;
}

bool Nb3Reader::verify_checksums(const std::string& path,
                                 std::vector<std::string>* failures,
                                 std::string* err) {
  std::string data;
  if (!read_file(path, &data, err)) return false;
  if (data.empty()) {
    if (err) *err = "空文件: " + path;
    return false;
  }
  std::vector<TarEntry> entries;
  if (!list_tar(data, &entries, err)) return false;

  Nb3Backup bk;
  if (!read_metadata(path, &bk, err)) return false;

  auto check = [&](const std::string& filename, const std::string& expect,
                   const std::vector<TarEntry>& es) {
    for (const auto& e : es) {
      if (e.name != filename) continue;
      const std::string got = sha1_hex(data.data() + e.offset, e.size);
      if (!expect.empty() && got != expect) {
        failures->push_back(filename + ": 期望 " + expect + " 实得 " + got);
      }
      return;
    }
    failures->push_back(filename + ": 归档里不存在");
  };

  // 根 meta 里每个对象的 metadata 文件、以及对象 meta 里记录的数据文件
  // （根 meta 的 Checksum 在 json_str 里没取，这里直接从原始文本抽）
  const TarEntry* root = nullptr;
  for (const auto& e : entries) if (e.name == "meta.json") root = &e;
  if (!root) { if (err) *err = "缺 meta.json"; return false; }
  const std::string meta(data.data() + root->offset, root->size);

  // 扫描所有 "Filename": "...", 紧跟 "Checksum": "..."
  size_t p = 0;
  while ((p = meta.find("\"Filename\"", p)) != std::string::npos) {
    const std::string fn = json_str(meta.substr(p, 300), "Filename");
    const std::string cs = json_str(meta.substr(p, 300), "Checksum");
    if (!fn.empty() && !cs.empty()) check(fn, cs, entries);
    p += 10;
  }
  return true;
}

bool Nb3Reader::to_inserts(const Nb3Object& obj,
                           const std::string& target_schema,
                           const std::vector<std::string>& value_rows,
                           std::vector<std::string>* inserts,
                           std::string* err) {
  if (obj.fields.empty()) { if (err) *err = "对象没有字段列表"; return false; }
  if (!obj.index_ddl.empty()) { /* 索引单独处理 */ }

  std::ostringstream head;
  head << "INSERT INTO `" << target_schema << "`.`" << obj.name << "` (";
  for (size_t i = 0; i < obj.fields.size(); ++i) {
    if (i) head << ", ";
    head << "`" << obj.fields[i] << "`";
  }
  head << ") VALUES ";

  for (const auto& row : value_rows) {
    inserts->push_back(head.str() + row + ";");
  }
  return true;
}

}  // namespace uvcat
