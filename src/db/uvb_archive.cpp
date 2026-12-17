/**
 * `.uvb` / `.nb3` 归档底层读取件：tar + gzip + SHA1 + 极简 JSON。
 *
 * `.uvb` 与 `.nb3` 同构：归档结构完全一致，`.nb3` 只是兼容的协议名。
 * 这一层只认内容，不认扩展名；上层（`nb3.cpp`、`uvcat-verify`）共用。
 */
#include "uvcat/uvb_archive.h"

#include <zlib.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace uvcat {
namespace uvb {

namespace {

/// 解析 tar 的八进制字段
size_t parse_octal(const char* p, size_t n) {
  size_t v = 0;
  size_t i = 0;
  while (i < n && (p[i] == ' ' || p[i] == '\0')) ++i;
  for (; i < n && p[i] >= '0' && p[i] <= '7'; ++i) v = v * 8 + (p[i] - '0');
  return v;
}

/// tar 头校验和：字段本身按空格计。返回 false 表示头损坏。
bool check_tar_header(const char* h) {
  const size_t stored = parse_octal(h + 148, 8);
  if (stored == 0) return true;  // 有些旧实现不填校验和，按无校验处理
  unsigned sum = 0;
  for (int i = 0; i < 512; ++i) {
    const unsigned char c =
        (i >= 148 && i < 156) ? static_cast<unsigned char>(' ')
                              : static_cast<unsigned char>(h[i]);
    sum += c;
  }
  return sum == stored;
}

}  // namespace

bool read_file(const std::string& path, std::string* data, std::string* err) {
  std::ifstream f(path.c_str(), std::ios::binary);
  if (!f) {
    if (err) *err = "无法打开 " + path;
    return false;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  *data = ss.str();
  return true;
}

bool list_tar(const std::string& data, std::vector<TarEntry>* out,
              std::string* err, size_t* end_off) {
  size_t off = 0;
  while (off + 512 <= data.size()) {
    const char* h = data.data() + off;
    // 全零块 = 结束
    bool all_zero = true;
    for (int i = 0; i < 512; ++i) {
      if (h[i] != 0) { all_zero = false; break; }
    }
    if (all_zero) {
      if (end_off) *end_off = off;
      return true;
    }

    char name_buf[101] = {};
    std::memcpy(name_buf, h, 100);
    const std::string name(name_buf);

    if (!check_tar_header(h)) {
      if (err) *err = "tar 头校验和不符: " + name;
      return false;
    }

    const size_t size = parse_octal(h + 124, 12);
    const char typeflag = h[156];

    TarEntry e;
    e.name = name;
    e.offset = off + 512;
    e.size = size;
    e.is_file = (typeflag == '0' || typeflag == '\0');
    if (e.offset + size > data.size()) {
      if (err) *err = "tar 成员超出文件范围: " + name;
      return false;
    }
    out->push_back(e);
    off = e.offset + ((size + 511) / 512) * 512;
  }
  // 没有结尾零块：旧样本（如参考实现生成的 .nb3）就可能是这样。
  // 只要成员都完整且偏移正好落在末尾，就当作正常归档。
  if (off == data.size()) {
    if (end_off) *end_off = off;
    return true;
  }
  if (err) *err = "tar 结构不完整：末尾有残余字节";
  return false;
}

bool gunzip(const char* p, size_t n, std::string* out, std::string* err) {
  z_stream zs{};
  if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
    if (err) *err = "inflateInit2 失败";
    return false;
  }
  out->clear();
  char buf[16384];
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(p));
  zs.avail_in = static_cast<uInt>(n);
  int rc = Z_OK;
  do {
    zs.next_out = reinterpret_cast<Bytef*>(buf);
    zs.avail_out = sizeof buf;
    rc = inflate(&zs, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) break;
    out->append(buf, sizeof buf - zs.avail_out);
  } while (rc != Z_STREAM_END && zs.avail_in > 0);
  inflateEnd(&zs);
  if (rc != Z_STREAM_END) {
    if (err) *err = "gzip 解压失败 rc=" + std::to_string(rc);
    return false;
  }
  return true;
}

std::string sha1_hex(const char* p, size_t n) {
  // 不引入 OpenSSL：SHA1 只有几十行，内联实现比多一条链接依赖轻。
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

std::string json_str(const std::string& j, const std::string& key,
                     size_t from) {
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

}  // namespace uvb
}  // namespace uvcat
