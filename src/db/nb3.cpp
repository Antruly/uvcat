/**
 * `.uvb` 读取实现 —— 纯自研 tar + gzip + JSON 解析，不依赖外部命令。
 *
 * `.uvb` 与 `.nb3` 同构：归档结构完全一致，`.nb3` 只是兼容的协议名。
 * 文件名保留 `nb3` 是内部实现名；对外可见文案一律用 `uvb`。
 */
#include "uvcat/db/nb3.h"

#include <zlib.h>

#include <cstdint>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace uvcat {

namespace {

struct TarEntry {
  std::string name;
  size_t offset = 0;     ///< 数据起始偏移
  size_t size = 0;
  bool is_file = false;
};

/// 解析 tar 的八进制字段
size_t parse_octal(const char* p, size_t n) {
  size_t v = 0;
  size_t i = 0;
  while (i < n && (p[i] == ' ' || p[i] == '\0')) ++i;
  for (; i < n && p[i] >= '0' && p[i] <= '7'; ++i) v = v * 8 + (p[i] - '0');
  return v;
}

std::string read_file(const std::string& path, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (err) *err = "无法打开 " + path; return {}; }
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

bool list_tar(const std::string& data, std::vector<TarEntry>* out,
              std::string* err) {
  size_t off = 0;
  while (off + 512 <= data.size()) {
    const char* h = data.data() + off;
    // 全零块 = 结束
    bool all_zero = true;
    for (int i = 0; i < 512; ++i) {
      if (h[i] != 0) { all_zero = false; break; }
    }
    if (all_zero) break;

    char name[101] = {};
    std::memcpy(name, h, 100);

    const size_t size = parse_octal(h + 124, 12);
    const char typeflag = h[156];

    TarEntry e;
    e.name = name;
    e.offset = off + 512;
    e.size = size;
    e.is_file = (typeflag == '0' || typeflag == '\0');
    if (e.offset + size > data.size()) {
      if (err) *err = "tar 成员超出文件范围: " + e.name;
      return false;
    }
    out->push_back(e);
    off = e.offset + ((size + 511) / 512) * 512;
  }
  return true;
}

std::string gunzip(const char* p, size_t n, bool* ok, std::string* err) {
  z_stream zs{};
  if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
    *ok = false; if (err) *err = "inflateInit2 失败"; return {};
  }
  std::string out;
  char buf[16384];
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(p));
  zs.avail_in = static_cast<uInt>(n);
  int rc = Z_OK;
  do {
    zs.next_out = reinterpret_cast<Bytef*>(buf);
    zs.avail_out = sizeof buf;
    rc = inflate(&zs, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) break;
    out.append(buf, sizeof buf - zs.avail_out);
  } while (rc != Z_STREAM_END && zs.avail_in > 0);
  inflateEnd(&zs);
  *ok = (rc == Z_STREAM_END);
  if (!*ok && err) *err = "gzip 解压失败 rc=" + std::to_string(rc);
  return out;
}

std::string sha1_hex(const char* p, size_t n) {
  // 用 zlib 自带的 crc32 不够；这里用 OpenSSL 风格的简易实现
  // 为避免额外依赖，用 zlib 的 gz 头部无法算 SHA1 —— 用内联实现。
  // （SHA1 只有 ~60 行，放这里比引入 OpenSSL 轻）
  struct Sha1 {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    uint64_t len = 0;
    unsigned char buf[64];
    size_t buflen = 0;

    static uint32_t rol(uint32_t v, int b) { return (v << b) | (v >> (32 - b)); }

    void block(const unsigned char* p) {
      uint32_t w[80];
      for (int i = 0; i < 16; ++i)
        w[i] = (uint32_t)p[i*4] << 24 | (uint32_t)p[i*4+1] << 16 |
               (uint32_t)p[i*4+2] << 8 | p[i*4+3];
      for (int i = 16; i < 80; ++i)
        w[i] = rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
      uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
      for (int i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | (~b & d);           k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d;                    k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d);  k = 0x8F1BBCDC; }
        else             { f = b ^ c ^ d;                    k = 0xCA62C1D6; }
        uint32_t t = rol(a,5) + f + e + k + w[i];
        e = d; d = c; c = rol(b,30); b = a; a = t;
      }
      h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e;
    }

    void update(const unsigned char* p, size_t n) {
      len += n;
      while (n--) {
        buf[buflen++] = *p++;
        if (buflen == 64) { block(buf); buflen = 0; }
      }
    }

    std::string final_hex() {
      uint64_t bits = len * 8;
      unsigned char pad = 0x80;
      update(&pad, 1);
      unsigned char zero = 0;
      while (buflen != 56) update(&zero, 1);
      unsigned char lenb[8];
      for (int i = 0; i < 8; ++i) lenb[i] = (unsigned char)(bits >> (56 - i*8));
      update(lenb, 8);
      char out[41];
      for (int i = 0; i < 5; ++i)
        std::snprintf(out + i*8, 9, "%08X", h[i]);
      return std::string(out, 40);
    }
  } s;
  s.update(reinterpret_cast<const unsigned char*>(p), n);
  return s.final_hex();
}

/// 极简 JSON 解析（够用即可）：按 key 提取字符串
std::string json_str(const std::string& j, const std::string& key,
                     size_t from = 0) {
  const std::string pat = "\"" + key + "\"";
  size_t p = j.find(pat, from);
  if (p == std::string::npos) return {};
  p = j.find(':', p + pat.size());
  if (p == std::string::npos) return {};
  ++p;
  while (p < j.size() && std::isspace((unsigned char)j[p])) ++p;
  if (p >= j.size() || j[p] != '"') return {};
  ++p;
  std::string out;
  while (p < j.size() && j[p] != '"') {
    if (j[p] == '\\' && p + 1 < j.size()) {
      char n = j[++p];
      switch (n) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'u': {
          if (p + 4 < j.size()) {
            unsigned cp = std::stoul(j.substr(p+1, 4), nullptr, 16);
            p += 4;
            if (cp < 0x80) out += (char)cp;
            else if (cp < 0x800) {
              out += (char)(0xC0 | (cp >> 6));
              out += (char)(0x80 | (cp & 0x3F));
            } else {
              out += (char)(0xE0 | (cp >> 12));
              out += (char)(0x80 | ((cp >> 6) & 0x3F));
              out += (char)(0x80 | (cp & 0x3F));
            }
          }
          break;
        }
        default: out += n;
      }
    } else {
      out += j[p];
    }
    ++p;
  }
  return out;
}

std::vector<std::string> json_str_array(const std::string& j, const std::string& key) {
  std::vector<std::string> out;
  const std::string pat = "\"" + key + "\"";
  size_t p = j.find(pat);
  if (p == std::string::npos) return out;
  p = j.find('[', p);
  if (p == std::string::npos) return out;
  ++p;
  while (p < j.size()) {
    while (p < j.size() && std::isspace((unsigned char)j[p])) ++p;
    if (p >= j.size() || j[p] == ']') break;
    if (j[p] == ',') { ++p; continue; }
    if (j[p] != '"') {
      // 跳过非字符串元素
      while (p < j.size() && j[p] != ',' && j[p] != ']') ++p;
      continue;
    }
    size_t e = j.find('"', p + 1);
    if (e == std::string::npos) break;
    out.push_back(j.substr(p + 1, e - p - 1));
    p = e + 1;
  }
  return out;
}

}  // namespace

bool Nb3Reader::read_metadata(const std::string& path, Nb3Backup* out,
                              std::string* err) {
  const std::string data = read_file(path, err);
  if (data.empty()) return false;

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
          bool ok = false;
          std::string gz = gunzip(data.data() + me.offset, me.size, &ok, err);
          if (ok) {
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
  const std::string data = read_file(path, err);
  if (data.empty()) return false;
  std::vector<TarEntry> entries;
  if (!list_tar(data, &entries, err)) return false;

  for (const auto& df : obj.data_files) {
    const TarEntry* e = nullptr;
    for (const auto& t : entries) {
      if (t.name == df.filename) { e = &t; break; }
    }
    if (!e) { if (err) *err = "找不到 " + df.filename; return false; }

    bool ok = false;
    std::string text = gunzip(data.data() + e->offset, e->size, &ok, err);
    if (!ok) return false;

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
  const std::string data = read_file(path, err);
  if (data.empty()) return false;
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
