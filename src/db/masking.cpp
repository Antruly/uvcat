/**
 * 数据脱敏实现 —— 见 include/uvcat/db/masking.h。
 *
 * 流程：
 *   1. 校验选项（列是否存在、技术参数、空值约束、正则能编译）。
 *   2. 用 RowEditor::resolve_locator 找主键/唯一索引（没有就拒绝，防止一条
 *      UPDATE 改多行）。
 *   3. 一次把「定位键列 + 目标列」读进来（带行数上限），在内存里算好新值。
 *   4. dry_run 只返回样本；否则按行参数化 UPDATE（按主键定位），可包事务。
 *
 * 脱敏在 C++ 侧做而不是 SQL 表达式，是因为：
 *   - 同一套行为在 5 个 SQL 后端上完全一致（不依赖各家的 MD5/正则/随机函数）；
 *   - 哈希/正则/唯一性等逻辑可控且可测试；
 *   - 值的绑定继续走参数化，不拼字符串。
 */
#include "uvcat/db/masking.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <random>
#include <regex>
#include <set>
#include <sstream>

#include "uvcat/db/row_editor.h"
#include "uvcat/db/pseudonymize.h"
#include "uvcat/uvb_archive.h"

namespace uvcat {

namespace {

// ---------------- 哈希（自带实现，不引 OpenSSL） ----------------

std::string to_hex(const unsigned char* p, size_t n) {
  static const char* tab = "0123456789abcdef";
  std::string out;
  out.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    out.push_back(tab[p[i] >> 4]);
    out.push_back(tab[p[i] & 0x0f]);
  }
  return out;
}

inline uint32_t rotl32(uint32_t x, int c) {
  return (x << c) | (x >> (32 - c));
}
inline uint32_t rotr32(uint32_t x, int c) {
  return (x >> c) | (x << (32 - c));
}

std::string md5_hex(const std::string& msg) {
  static const uint32_t K[64] = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
      0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
      0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
      0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
      0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
      0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
      0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
      0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
      0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
      0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
      0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
      0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
      0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
      0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
      0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
      0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
  static const int S[64] = {
      7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
      5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
      4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
      6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

  uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe,
           h3 = 0x10325476;
  std::string m = msg;
  const uint64_t bitlen = static_cast<uint64_t>(msg.size()) * 8;
  m.push_back(static_cast<char>(0x80));
  while (m.size() % 64 != 56) m.push_back('\0');
  for (int i = 0; i < 8; ++i) {
    m.push_back(static_cast<char>((bitlen >> (8 * i)) & 0xff));
  }
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[16];
    for (int i = 0; i < 16; ++i) {
      const unsigned char* p =
          reinterpret_cast<const unsigned char*>(m.data() + off + i * 4);
      w[i] = static_cast<uint32_t>(p[0]) |
             (static_cast<uint32_t>(p[1]) << 8) |
             (static_cast<uint32_t>(p[2]) << 16) |
             (static_cast<uint32_t>(p[3]) << 24);
    }
    uint32_t a = h0, b = h1, c = h2, d = h3;
    for (int i = 0; i < 64; ++i) {
      uint32_t f = 0, g = 0;
      if (i < 16) {
        f = (b & c) | (~b & d);
        g = static_cast<uint32_t>(i);
      } else if (i < 32) {
        f = (d & b) | (~d & c);
        g = static_cast<uint32_t>((5 * i + 1) % 16);
      } else if (i < 48) {
        f = b ^ c ^ d;
        g = static_cast<uint32_t>((3 * i + 5) % 16);
      } else {
        f = c ^ (b | ~d);
        g = static_cast<uint32_t>((7 * i) % 16);
      }
      const uint32_t tmp = d;
      d = c;
      c = b;
      b = b + rotl32(a + f + K[i] + w[g], S[i]);
      a = tmp;
    }
    h0 += a; h1 += b; h2 += c; h3 += d;
  }
  unsigned char out[16];
  const uint32_t hs[4] = {h0, h1, h2, h3};
  for (int i = 0; i < 4; ++i) {
    out[i * 4 + 0] = static_cast<unsigned char>(hs[i] & 0xff);
    out[i * 4 + 1] = static_cast<unsigned char>((hs[i] >> 8) & 0xff);
    out[i * 4 + 2] = static_cast<unsigned char>((hs[i] >> 16) & 0xff);
    out[i * 4 + 3] = static_cast<unsigned char>((hs[i] >> 24) & 0xff);
  }
  return to_hex(out, 16);
}

std::string sha256_hex(const std::string& msg) {
  static const uint32_t K[64] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
      0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
      0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
      0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
      0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
      0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
      0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
      0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
      0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
      0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
      0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
      0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
      0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
      0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
      0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
      0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::string m = msg;
  const uint64_t bitlen = static_cast<uint64_t>(msg.size()) * 8;
  m.push_back(static_cast<char>(0x80));
  while (m.size() % 64 != 56) m.push_back('\0');
  for (int i = 7; i >= 0; --i) {
    m.push_back(static_cast<char>((bitlen >> (8 * i)) & 0xff));
  }
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      const unsigned char* p =
          reinterpret_cast<const unsigned char*>(m.data() + off + i * 4);
      w[i] = (static_cast<uint32_t>(p[0]) << 24) |
             (static_cast<uint32_t>(p[1]) << 16) |
             (static_cast<uint32_t>(p[2]) << 8) |
             static_cast<uint32_t>(p[3]);
    }
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^
                          (w[i - 15] >> 3);
      const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^
                          (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = hh + S1 + ch + K[i] + w[i];
      const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = S0 + maj;
      hh = g; g = f; f = e; e = d + t1;
      d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  unsigned char out[32];
  for (int i = 0; i < 8; ++i) {
    out[i * 4 + 0] = static_cast<unsigned char>((h[i] >> 24) & 0xff);
    out[i * 4 + 1] = static_cast<unsigned char>((h[i] >> 16) & 0xff);
    out[i * 4 + 2] = static_cast<unsigned char>((h[i] >> 8) & 0xff);
    out[i * 4 + 3] = static_cast<unsigned char>(h[i] & 0xff);
  }
  return to_hex(out, 32);
}

std::string hash_hex(const std::string& alg, const std::string& data) {
  if (alg == "md5") return md5_hex(data);
  if (alg == "sha1") {
    std::string h = uvb::sha1_hex(data.data(), data.size());
    for (char& c : h) {
      if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
    }
    return h;
  }
  return sha256_hex(data);
}

// ---------------- UTF-8 与字符串 ----------------

std::vector<std::string> utf8_chars(const std::string& s) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + len > s.size()) len = s.size() - i;
    out.push_back(s.substr(i, len));
    i += len;
  }
  return out;
}

std::string ascii_lower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

std::string replace_all(std::string s, const std::string& from,
                        const std::string& to) {
  if (from.empty()) return s;
  size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
  return s;
}

std::string replace_all_nocase(const std::string& s, const std::string& from,
                               const std::string& to) {
  if (from.empty()) return s;
  const std::string low_s = ascii_lower(s);
  const std::string low_f = ascii_lower(from);
  std::string out;
  size_t pos = 0;
  while (true) {
    const size_t hit = low_s.find(low_f, pos);
    if (hit == std::string::npos) {
      out.append(s, pos, std::string::npos);
      break;
    }
    out.append(s, pos, hit - pos);
    out += to;
    pos = hit + from.size();
  }
  return out;
}

// ---------------- 日期 / 数字 ----------------

bool parse_datetime_text(const std::string& s, int64_t* epoch) {
  std::string t = s;
  if (t.size() >= 11 && (t[10] == ' ' || t[10] == 'T')) t[10] = ' ';
  int y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
  int n = std::sscanf(t.c_str(), "%d-%d-%d %d:%d:%d", &y, &mo, &d, &hh, &mi,
                      &ss);
  if (n == 3) {
    if (t.size() != 10) return false;
    hh = mi = ss = 0;
  } else if (n != 6) {
    return false;
  }
  if (y < 1970 || y > 9999 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
      hh < 0 || hh > 23 || mi < 0 || mi > 59 || ss < 0 || ss > 59) {
    return false;
  }
  std::tm tm{};
  tm.tm_year = y - 1900;
  tm.tm_mon = mo - 1;
  tm.tm_mday = d;
  tm.tm_hour = hh;
  tm.tm_min = mi;
  tm.tm_sec = ss;
  *epoch = static_cast<int64_t>(timegm(&tm));
  return true;
}

std::string format_datetime(int64_t epoch, bool with_time) {
  std::time_t t = static_cast<std::time_t>(epoch);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof(buf),
                with_time ? "%Y-%m-%d %H:%M:%S" : "%Y-%m-%d", &tm);
  return buf;
}

bool parse_number(const std::string& s, double* out) {
  if (s.empty()) return false;
  char* end = nullptr;
  const double v = std::strtod(s.c_str(), &end);
  if (end != s.c_str() + s.size()) return false;
  if (!std::isfinite(v)) return false;
  *out = v;
  return true;
}

std::string format_decimal(double v, int decimals) {
  char buf[64];
  if (decimals <= 0) {
    std::snprintf(buf, sizeof(buf), "%.0f", std::round(v));
  } else {
    if (decimals > 10) decimals = 10;
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
  }
  return buf;
}

// ---------------- 校验 ----------------

bool validate_technique(const std::string& t) {
  return t == "substitution" || t == "variance" || t == "hashing" ||
         t == "nulling" || t == "shuffling" || t == "lookup" ||
         t == "pseudonymize";
}

struct PreparedColumn {
  MaskColumnOptions opt;
  std::vector<std::regex> regexes;
  std::set<std::string> used_unique;
  int64_t start_epoch = 0;
  int64_t end_epoch = 0;
};

/// 校验单个列的选项（列存在性由调用方先查好）。
bool validate_column(const MaskColumnOptions& c, const ColumnInfo& col,
                     PreparedColumn* prep, std::string* err) {
  if (c.name.empty()) { *err = "列名不能为空"; return false; }
  if (!validate_technique(c.technique)) {
    *err = "未知 technique: " + c.technique +
           "（支持 substitution/variance/hashing/nulling/shuffling/lookup）";
    return false;
  }
  if (c.technique == "substitution") {
    const std::string cat = c.category.empty() ? "string" : c.category;
    if (cat != "string" && cat != "number" && cat != "datetime" &&
        cat != "enum") {
      *err = "未知 substitution category: " + c.category +
             "（支持 string/number/datetime/enum）";
      return false;
    }
    if (cat == "string") {
      if (c.preserve_first_chars < 0 || c.preserve_last_chars < 0) {
        *err = "preserve_first_chars / preserve_last_chars 不能为负数";
        return false;
      }
      if (c.mask_char.empty()) { *err = "mask_char 不能为空"; return false; }
      if (c.mask_length < 0) { *err = "mask_length 不能为负数"; return false; }
    } else if (cat == "number") {
      if (!(c.min <= c.max)) {
        *err = "number substitution 要求 min <= max";
        return false;
      }
      if (c.decimals < 0 || c.decimals > 10) {
        *err = "decimals 必须在 0..10 之间";
        return false;
      }
    } else if (cat == "datetime") {
      if (!parse_datetime_text(c.start, &prep->start_epoch) ||
          !parse_datetime_text(c.end, &prep->end_epoch)) {
        *err = "datetime substitution 的 start/end 格式应为 YYYY-MM-DD 或 "
               "YYYY-MM-DD HH:MM:SS";
        return false;
      }
      if (prep->start_epoch > prep->end_epoch) {
        *err = "datetime substitution 要求 start <= end";
        return false;
      }
    } else if (cat == "enum") {
      if (c.values.empty()) {
        *err = "enum substitution 的 values 不能为空";
        return false;
      }
    }
  } else if (c.technique == "variance") {
    if (!(c.percent >= 0) || c.percent > 1000) {
      *err = "variance 的 percent 必须在 0..1000 之间";
      return false;
    }
  } else if (c.technique == "hashing") {
    if (c.algorithm != "md5" && c.algorithm != "sha1" &&
        c.algorithm != "sha256") {
      *err = "hashing algorithm 支持 md5/sha1/sha256";
      return false;
    }
    if (c.length < 0 || c.length > 128) {
      *err = "hashing length 必须在 0..128 之间";
      return false;
    }
  } else if (c.technique == "nulling") {
    if (c.null_value != "null" && c.null_value != "empty") {
      *err = "nulling value 只支持 null 或 empty";
      return false;
    }
    if (c.null_value == "null" && col.is_nullable == "NO") {
      *err = "列 " + c.name + " 不允许 NULL，nulling 请改用 value:\"empty\"";
      return false;
    }
  } else if (c.technique == "pseudonymize") {
    static const char* cats[] = {"plate", "vin", "idcard", "phone", "name",
                                 "org", "address", "engine", "code", "serial",
                                 "ip", "mac", "email", "secret", "hex", "text",
                                 "json", "number", "date", 0};
    bool ok = false;
    for (int i = 0; cats[i]; ++i) if (c.category == cats[i]) ok = true;
    if (!ok) {
      *err = "pseudonymize category 支持 plate/vin/idcard/phone/name/org/"
             "address/engine/code/serial/ip/mac/email/secret/hex/text/json/"
             "number/date";
      return false;
    }
  } else if (c.technique == "lookup") {
    if (c.mapping.empty()) {
      *err = "lookup 需要非空的 mapping";
      return false;
    }
    if (c.regex) {
      for (const auto& r : c.mapping) {
        try {
          std::regex::flag_type flags = std::regex_constants::ECMAScript;
          if (!c.case_sensitive) flags |= std::regex_constants::icase;
          prep->regexes.push_back(std::regex(r.from, flags));
        } catch (const std::regex_error& e) {
          *err = "lookup 正则无效 (" + r.from + "): " + e.what();
          return false;
        }
      }
    }
  }
  return true;
}

// ---------------- 逐值变换 ----------------

std::string do_string_mask(const MaskColumnOptions& c, const std::string& in) {
  const std::vector<std::string> chars = utf8_chars(in);
  const size_t total = chars.size();
  size_t first = c.preserve_first_chars > 0
                     ? std::min(static_cast<size_t>(c.preserve_first_chars), total)
                     : 0;
  const size_t after_first = total - first;
  size_t last = c.preserve_last_chars > 0
                    ? std::min(static_cast<size_t>(c.preserve_last_chars),
                               after_first)
                    : 0;
  const size_t mid = after_first - last;
  const size_t masked_len =
      c.mask_length > 0 ? static_cast<size_t>(c.mask_length) : mid;
  std::string out;
  for (size_t i = 0; i < first; ++i) out += chars[i];
  for (size_t i = 0; i < masked_len; ++i) out += c.mask_char;
  for (size_t i = total - last; i < total; ++i) out += chars[i];
  return out;
}

bool apply_value(PreparedColumn& pc, std::mt19937_64& rng, bool in_null,
                 const std::string& in, bool* out_null, std::string* out,
                 std::string* err) {
  const MaskColumnOptions& c = pc.opt;
  if (c.technique == "nulling") {
    if (c.null_value == "null") {
      *out_null = true;
      out->clear();
    } else {
      *out_null = false;
      out->clear();
    }
    return true;
  }
  if (in_null) {
    // 除 nulling 外，NULL 一律保持 NULL（不把空值变成 UUID/0 之类的假值）
    *out_null = true;
    out->clear();
    return true;
  }
  *out_null = false;
  if (c.technique == "substitution") {
    const std::string cat = c.category.empty() ? "string" : c.category;
    if (cat == "string") {
      *out = do_string_mask(c, in);
    } else if (cat == "number") {
      std::uniform_real_distribution<double> dist(c.min, c.max);
      for (int attempt = 0; attempt < 1000; ++attempt) {
        const std::string s =
            format_decimal(dist(rng), c.decimals);
        if (!c.unique) { *out = s; return true; }
        if (pc.used_unique.insert(s).second) { *out = s; return true; }
      }
      *err = "number substitution 的 unique 取值空间不足";
      return false;
    } else if (cat == "datetime") {
      std::uniform_int_distribution<int64_t> dist(pc.start_epoch,
                                                  pc.end_epoch);
      *out = format_datetime(dist(rng), c.with_time);
    } else {  // enum
      std::uniform_int_distribution<size_t> dist(0, c.values.size() - 1);
      *out = c.values[dist(rng)];
    }
    return true;
  }
  if (c.technique == "variance") {
    double v = 0;
    if (!parse_number(in, &v)) {
      *err = "variance 需要数值，实际是: " + in.substr(0, 40);
      return false;
    }
    std::uniform_real_distribution<double> dist(-1.0, 1.0);
    const double factor = 1.0 + dist(rng) * c.percent / 100.0;
    int decimals = 0;
    const size_t dot = in.find('.');
    if (dot != std::string::npos) {
      decimals = static_cast<int>(std::min<size_t>(6, in.size() - dot - 1));
    }
    *out = format_decimal(v * factor, decimals);
    return true;
  }
  if (c.technique == "hashing") {
    std::string h = hash_hex(c.algorithm, in + c.salt);
    if (c.length > 0 && static_cast<size_t>(c.length) < h.size()) {
      h.resize(static_cast<size_t>(c.length));
    }
    *out = h;
    return true;
  }
  if (c.technique == "pseudonymize") {
    *out = pseudonymize_value(c.category, c.salt, in);
    return true;
  }
  if (c.technique == "lookup") {
    if (c.regex) {
      std::string cur = in;
      for (size_t i = 0; i < c.mapping.size() && i < pc.regexes.size(); ++i) {
        try {
          cur = std::regex_replace(cur, pc.regexes[i], c.mapping[i].to);
        } catch (const std::regex_error& e) {
          *err = std::string("regex replace failed: ") + e.what();
          return false;
        }
      }
      *out = cur;
      return true;
    }
    if (c.exact) {
      for (const auto& r : c.mapping) {
        const bool hit = c.case_sensitive
                             ? (in == r.from)
                             : (ascii_lower(in) == ascii_lower(r.from));
        if (hit) { *out = r.to; return true; }
      }
      *out = in;
      return true;
    }
    std::string cur = in;
    for (const auto& r : c.mapping) {
      cur = c.case_sensitive ? replace_all(cur, r.from, r.to)
                             : replace_all_nocase(cur, r.from, r.to);
    }
    *out = cur;
    return true;
  }
  // shuffling 在表级处理，这里不该走到
  *out = in;
  return true;
}

std::string quote_value_for_log(const MaskCell& c) {
  return c.is_null ? std::string("NULL") : c.value;
}

std::string select_sql_for(DbKind kind, MetadataProvider& meta,
                           const std::string& schema, const std::string& table,
                           const std::vector<std::string>& cols,
                           const std::string& where, uint64_t limit) {
  std::string collist;
  for (size_t i = 0; i < cols.size(); ++i) {
    if (i) collist += ", ";
    collist += meta.quote_ident(cols[i]);
  }
  const std::string qtable =
      meta.quote_ident(schema) + "." + meta.quote_ident(table);
  std::string where_sql = where.empty() ? "" : " WHERE (" + where + ")";
  if (kind == DbKind::SQLServer) {
    return "SELECT TOP " + std::to_string(limit) + " " + collist +
           " FROM " + qtable + where_sql;
  }
  const std::string base =
      "SELECT " + collist + " FROM " + qtable + where_sql;
  if (kind == DbKind::Oracle) {
    return "SELECT * FROM (" + base + ") uv_mask WHERE ROWNUM <= " +
           std::to_string(limit);
  }
  return base + " LIMIT " + std::to_string(limit);
}

}  // namespace

MaskResult mask_table(DbKind kind, DbSession& sess, MetadataProvider& meta,
                      const MaskOptions& opt) {
  const auto t0 = std::chrono::steady_clock::now();
  MaskResult res;
  res.schema = opt.schema;
  res.table = opt.table;
  res.dry_run = opt.dry_run;
  auto finish_elapsed = [&]() {
    const auto t1 = std::chrono::steady_clock::now();
    res.elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());
  };
  auto fail = [&](const std::string& code, const std::string& msg) {
    res.ok = false;
    res.code = code;
    res.error = msg;
    finish_elapsed();
    return res;
  };

  if (opt.columns.empty()) {
    return fail("bad_request", "columns 不能为空");
  }

  // 1) 列表结构 / 列是否存在 / 选项校验
  std::vector<ColumnInfo> tcols;
  std::string err;
  if (!meta.list_columns(opt.schema, opt.table, &tcols, &err)) {
    return fail("failed", "读取列信息失败: " + err);
  }
  std::map<std::string, const ColumnInfo*> byname;
  for (const auto& c : tcols) byname[c.name] = &c;

  std::vector<PreparedColumn> prepped(opt.columns.size());
  std::set<std::string> seen;
  for (size_t i = 0; i < opt.columns.size(); ++i) {
    const MaskColumnOptions& c = opt.columns[i];
    if (c.name.empty()) return fail("bad_request", "脱敏列缺少 name");
    if (!seen.insert(c.name).second) {
      return fail("bad_request", "列的 columns 里有重复列名: " + c.name);
    }
    auto it = byname.find(c.name);
    if (it == byname.end()) {
      return fail("bad_request", "列不存在: " + c.name);
    }
    prepped[i].opt = c;
    std::string verr;
    if (!validate_column(c, *it->second, &prepped[i], &verr)) {
      return fail("bad_request", verr);
    }
    res.column_names.push_back(c.name);
  }

  // 2) 定位键（主键 / 唯一索引）
  RowEditor re(sess, meta);
  std::vector<std::string> keys;
  if (!re.resolve_locator(opt.schema, opt.table, &keys, &err)) {
    return fail("failed", "解析主键失败: " + err);
  }
  if (keys.empty()) {
    return fail("no_primary_key",
                "该表没有主键或唯一索引，无法安全脱敏（避免一条 UPDATE 改多行）");
  }

  // 3) 选列：定位键列在前，目标列去重追加
  std::vector<std::string> sel = keys;
  std::vector<size_t> target_sel(opt.columns.size());
  for (size_t i = 0; i < opt.columns.size(); ++i) {
    const std::string& name = opt.columns[i].name;
    size_t idx = sel.size();
    for (size_t j = 0; j < sel.size(); ++j) {
      if (sel[j] == name) { idx = j; break; }
    }
    if (idx == sel.size()) sel.push_back(name);
    target_sel[i] = idx;
  }

  // 4) 读数据（多取 1 行判断是否超 max_rows）
  const uint64_t cap =
      opt.max_rows >= 0xffffffffULL ? 0xffffffffULL : opt.max_rows + 1;
  ResultSet rs = sess.query(
      select_sql_for(kind, meta, opt.schema, opt.table, sel, opt.where, cap));
  if (!rs.ok) return fail("failed", "读取表数据失败: " + rs.error);
  if (rs.rows.size() > opt.max_rows) {
    return fail("max_rows",
                "匹配行数超过 max_rows=" + std::to_string(opt.max_rows) +
                    "，请缩小 where 范围或调大 max_rows");
  }

  const size_t n = rs.rows.size();
  std::vector<std::vector<MaskCell>> data(n);
  for (size_t r = 0; r < n; ++r) {
    data[r].resize(sel.size());
    for (size_t c = 0; c < sel.size(); ++c) {
      if (c < rs.rows[r].size() && rs.rows[r][c] != "\\N") {
        data[r][c].is_null = false;
        data[r][c].value = rs.rows[r][c];
      } else {
        data[r][c].is_null = true;
      }
    }
  }

  // 5) 逐列计算新值
  std::random_device rd;
  const uint64_t seed = (static_cast<uint64_t>(rd()) << 32) ^
                        static_cast<uint64_t>(std::chrono::high_resolution_clock::now()
                                                  .time_since_epoch().count());
  std::mt19937_64 rng(seed);
  std::vector<std::vector<MaskCell>> newvals(opt.columns.size(),
                                             std::vector<MaskCell>(n));

  for (size_t ci = 0; ci < opt.columns.size(); ++ci) {
    PreparedColumn& pc = prepped[ci];
    const size_t si = target_sel[ci];
    if (pc.opt.technique == "shuffling") {
      std::vector<size_t> idxs;
      std::vector<std::string> vals;
      for (size_t r = 0; r < n; ++r) {
        if (!data[r][si].is_null) {
          idxs.push_back(r);
          vals.push_back(data[r][si].value);
        }
      }
      std::shuffle(vals.begin(), vals.end(), rng);
      for (size_t k = 0; k < idxs.size(); ++k) {
        newvals[ci][idxs[k]].is_null = false;
        newvals[ci][idxs[k]].value = vals[k];
      }
      for (size_t r = 0; r < n; ++r) {
        if (data[r][si].is_null) newvals[ci][r].is_null = true;
      }
      continue;
    }
    for (size_t r = 0; r < n; ++r) {
      bool onull = false;
      std::string oval;
      std::string verr;
      if (!apply_value(pc, rng, data[r][si].is_null, data[r][si].value,
                       &onull, &oval, &verr)) {
        return fail("transform_failed", "列 " + pc.opt.name + " 第 " +
                                            std::to_string(r + 1) +
                                            " 行: " + verr);
      }
      newvals[ci][r].is_null = onull;
      newvals[ci][r].value = oval;
    }
  }

  // 6) 样本
  for (size_t r = 0; r < n && res.sample.size() < opt.sample_limit; ++r) {
    bool changed = false;
    for (size_t ci = 0; ci < opt.columns.size(); ++ci) {
      const MaskCell& a = data[r][target_sel[ci]];
      const MaskCell& b = newvals[ci][r];
      if (a.is_null != b.is_null || a.value != b.value) { changed = true; break; }
    }
    if (!changed) continue;
    MaskSampleRow sr;
    sr.key_columns = keys;
    for (size_t k = 0; k < keys.size(); ++k) sr.key_values.push_back(data[r][k]);
    for (size_t ci = 0; ci < opt.columns.size(); ++ci) {
      sr.columns.push_back(opt.columns[ci].name);
      sr.before.push_back(data[r][target_sel[ci]]);
      sr.after.push_back(newvals[ci][r]);
    }
    res.sample.push_back(std::move(sr));
  }

  res.rows_scanned = n;
  if (opt.dry_run) {
    res.ok = true;
    res.rows_updated = 0;
    finish_elapsed();
    return res;
  }

  // 7) 写回：按行参数化 UPDATE，按定位键列 WHERE
  // continue_on_error=true 时逐行自动提交（避免某行报错把整个事务置为
  // aborted，比如 PG）；否则按 use_transaction 包一个事务。
  const bool use_tx = opt.use_transaction && !opt.continue_on_error;
  std::string terr;
  if (use_tx) {
    TxStatus ts = sess.begin(&terr);
    if (ts != TxStatus::Ok) {
      return fail("tx_failed", "开启事务失败: " +
                                   (terr.empty() ? std::string("后端不支持事务")
                                                 : terr));
    }
  }

  const std::string qtable =
      meta.quote_ident(opt.schema) + "." + meta.quote_ident(opt.table);
  uint64_t updated = 0;
  bool fatal = false;
  std::string fatal_msg;
  for (size_t r = 0; r < n && !fatal; ++r) {
    std::vector<size_t> changed;
    for (size_t ci = 0; ci < opt.columns.size(); ++ci) {
      const MaskCell& a = data[r][target_sel[ci]];
      const MaskCell& b = newvals[ci][r];
      if (a.is_null != b.is_null || a.value != b.value) changed.push_back(ci);
    }
    if (changed.empty()) continue;

    std::vector<std::string> params;
    std::ostringstream sql;
    sql << "UPDATE " << qtable << " SET ";
    for (size_t k = 0; k < changed.size(); ++k) {
      if (k) sql << ", ";
      const size_t ci = changed[k];
      sql << meta.quote_ident(opt.columns[ci].name) << " = ";
      const MaskCell& nv = newvals[ci][r];
      if (nv.is_null) {
        sql << "NULL";
      } else {
        sql << meta.placeholder(params.size() + 1);
        params.push_back(nv.value);
      }
    }
    sql << " WHERE ";
    for (size_t k = 0; k < keys.size(); ++k) {
      if (k) sql << " AND ";
      const MaskCell& kv = data[r][k];
      sql << meta.quote_ident(keys[k]);
      if (kv.is_null) {
        sql << " IS NULL";
      } else {
        sql << " = " << meta.placeholder(params.size() + 1);
        params.push_back(kv.value);
      }
    }
    ResultSet up = sess.query(sql.str(), params);
    bool row_ok = up.ok;
    std::string row_err = up.error;
    if (row_ok && up.affected_rows > 1) {
      row_ok = false;
      row_err = "更新影响了多行（定位键不唯一）";
    }
    if (!row_ok) {
      std::string kdesc;
      for (size_t k = 0; k < keys.size(); ++k) {
        if (k) kdesc += ",";
        kdesc += keys[k] + "=" + quote_value_for_log(data[r][k]);
      }
      const std::string msg =
          "第 " + std::to_string(r + 1) + " 行(" + kdesc + ")更新失败: " +
          row_err;
      if (opt.continue_on_error) {
        if (res.errors.size() < 100) res.errors.push_back(msg);
        continue;
      }
      fatal = true;
      fatal_msg = msg;
      break;
    }
    ++updated;
  }

  if (use_tx) {
    if (fatal) {
      std::string rerr;
      sess.rollback(&rerr);
      return fail("update_failed", fatal_msg);
    }
    std::string cerr;
    TxStatus cs = sess.commit(&cerr);
    if (cs != TxStatus::Ok) {
      std::string rerr;
      sess.rollback(&rerr);
      return fail("commit_failed",
                  "提交事务失败: " +
                      (cerr.empty() ? std::string("后端不支持事务") : cerr));
    }
  }
  if (fatal) return fail("update_failed", fatal_msg);

  res.ok = true;
  res.rows_updated = updated;
  finish_elapsed();
  return res;
}


MaskTransferResult mask_transfer(DbKind src_kind, DbSession& src_sess,
                                 MetadataProvider& src_meta, DbKind dst_kind,
                                 DbSession& dst_sess, MetadataProvider& dst_meta,
                                 const MaskTransferOptions& opt) {
  const auto t0 = std::chrono::steady_clock::now();
  MaskTransferResult res;
  res.source_schema = opt.source_schema;
  res.source_table = opt.source_table;
  res.target_schema = opt.target_schema;
  res.target_table = opt.target_table;
  res.dry_run = opt.dry_run;
  auto finish_elapsed = [&]() {
    const auto t1 = std::chrono::steady_clock::now();
    res.elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());
  };
  auto fail = [&](const std::string& code, const std::string& msg) {
    res.ok = false;
    res.code = code;
    res.error = msg;
    finish_elapsed();
    return res;
  };

  if (opt.source_schema.empty() || opt.source_table.empty() ||
      opt.target_schema.empty() || opt.target_table.empty()) {
    return fail("bad_request", "缺少 source/target 的 schema 或 table");
  }
  if (opt.batch_size == 0 || opt.batch_size > 5000) {
    return fail("bad_request", "batch_size 必须在 1..5000 之间");
  }
  if (opt.sample_limit > 100) {
    return fail("bad_request", "sample_limit 必须在 0..100 之间");
  }

  std::vector<ColumnInfo> src_cols, dst_cols;
  std::string err;
  if (!src_meta.list_columns(opt.source_schema, opt.source_table, &src_cols,
                             &err)) {
    return fail("failed", "读取源表列信息失败: " + err);
  }
  if (src_cols.empty()) {
    return fail("bad_request", "源表没有列: " + opt.source_table);
  }
  if (!dst_meta.list_columns(opt.target_schema, opt.target_table, &dst_cols,
                             &err)) {
    return fail("failed", "读取目标表列信息失败: " + err);
  }
  std::sort(src_cols.begin(), src_cols.end(),
            [](const ColumnInfo& a, const ColumnInfo& b) {
              return a.ordinal < b.ordinal;
            });
  std::map<std::string, const ColumnInfo*> src_map, dst_map;
  for (const auto& c : src_cols) src_map[c.name] = &c;
  for (const auto& c : dst_cols) dst_map[c.name] = &c;

  // 目标表必须包含源表的全部列名（按列名搬运）
  for (const auto& c : src_cols) {
    if (dst_map.find(c.name) == dst_map.end()) {
      return fail("bad_request", "目标表缺少列: " + c.name);
    }
  }

  // 校验要脱敏的列
  std::vector<PreparedColumn> prepped(opt.columns.size());
  std::vector<size_t> mask_pos(opt.columns.size(), 0);
  std::set<std::string> seen;
  for (size_t i = 0; i < opt.columns.size(); ++i) {
    const MaskColumnOptions& c = opt.columns[i];
    if (c.name.empty()) return fail("bad_request", "脱敏列缺少 name");
    if (!seen.insert(c.name).second) {
      return fail("bad_request", "列的 columns 里有重复列名: " + c.name);
    }
    auto sit = src_map.find(c.name);
    if (sit == src_map.end()) {
      return fail("bad_request", "源表不含列: " + c.name);
    }
    auto dit = dst_map.find(c.name);
    if (dit == dst_map.end()) {
      return fail("bad_request", "目标表不含列: " + c.name);
    }
    prepped[i].opt = c;
    std::string verr;
    if (!validate_column(c, *dit->second, &prepped[i], &verr)) {
      return fail("bad_request", verr);
    }
    for (size_t p = 0; p < src_cols.size(); ++p) {
      if (src_cols[p].name == c.name) { mask_pos[i] = p; break; }
    }
  }

  // 读源表（多取 1 行判断是否超 max_rows）
  std::vector<std::string> src_names;
  for (const auto& c : src_cols) src_names.push_back(c.name);
  const uint64_t cap =
      opt.max_rows >= 0xffffffffULL ? 0xffffffffULL : opt.max_rows + 1;
  ResultSet rs = src_sess.query(select_sql_for(src_kind, src_meta,
                                               opt.source_schema,
                                               opt.source_table, src_names,
                                               opt.where, cap));
  if (!rs.ok) return fail("failed", "读取源表失败: " + rs.error);
  if (rs.rows.size() > opt.max_rows) {
    return fail("max_rows",
                "匹配行数超过 max_rows=" + std::to_string(opt.max_rows) +
                    "，请缩小 where 范围或调大 max_rows");
  }

  const size_t n = rs.rows.size();
  const size_t ncols = src_names.size();
  std::vector<std::vector<MaskCell>> data(n);
  for (size_t r = 0; r < n; ++r) {
    data[r].resize(ncols);
    for (size_t c = 0; c < ncols; ++c) {
      if (c < rs.rows[r].size() && rs.rows[r][c] != "\\N") {
        data[r][c].is_null = false;
        data[r][c].value = rs.rows[r][c];
      } else {
        data[r][c].is_null = true;
      }
    }
  }

  std::vector<std::vector<MaskCell>> vals = data;

  uint64_t seed = opt.seed;
  if (seed == 0) {
    std::random_device rd;
    seed = (static_cast<uint64_t>(rd()) << 32) ^
           static_cast<uint64_t>(
               std::chrono::high_resolution_clock::now().time_since_epoch().count());
  }
  std::mt19937_64 rng(seed);

  for (size_t ci = 0; ci < opt.columns.size(); ++ci) {
    PreparedColumn& pc = prepped[ci];
    const size_t p = mask_pos[ci];
    if (pc.opt.technique == "shuffling") {
      std::vector<size_t> idxs;
      std::vector<std::string> svals;
      for (size_t r = 0; r < n; ++r) {
        if (!data[r][p].is_null) {
          idxs.push_back(r);
          svals.push_back(data[r][p].value);
        }
      }
      std::shuffle(svals.begin(), svals.end(), rng);
      for (size_t k = 0; k < idxs.size(); ++k) {
        vals[idxs[k]][p].is_null = false;
        vals[idxs[k]][p].value = svals[k];
      }
      continue;
    }
    for (size_t r = 0; r < n; ++r) {
      bool onull = false;
      std::string oval;
      std::string verr;
      if (!apply_value(pc, rng, data[r][p].is_null, data[r][p].value, &onull,
                       &oval, &verr)) {
        return fail("bad_request", "列 " + pc.opt.name + " 第 " +
                                       std::to_string(r + 1) + " 行: " + verr);
      }
      vals[r][p].is_null = onull;
      vals[r][p].value = oval;
    }
  }

  // 样本：前 sample_limit 行（before / after 都包含源表全部列，便于核对）
  for (size_t r = 0; r < n && res.sample.size() < opt.sample_limit; ++r) {
    MaskTransferSampleRow sr;
    sr.columns = src_names;
    for (size_t c = 0; c < ncols; ++c) {
      sr.before.push_back(data[r][c]);
      sr.after.push_back(vals[r][c]);
    }
    res.sample.push_back(std::move(sr));
  }

  res.rows_read = n;
  res.columns = ncols;
  res.column_names = src_names;
  if (opt.dry_run) {
    res.ok = true;
    res.rows_written = 0;
    finish_elapsed();
    return res;
  }

  const bool use_tx = opt.use_transaction && !opt.continue_on_error;
  std::string terr;
  if (use_tx) {
    TxStatus ts = dst_sess.begin(&terr);
    if (ts != TxStatus::Ok) {
      return fail("tx_failed", "开启目标事务失败: " +
                                   (terr.empty() ? std::string("后端不支持事务")
                                                 : terr));
    }
  }
  auto rollback_if_tx = [&]() {
    if (use_tx) {
      std::string rerr;
      dst_sess.rollback(&rerr);
    }
  };

  const std::string qdst = dst_meta.quote_ident(opt.target_schema) + "." +
                           dst_meta.quote_ident(opt.target_table);
  if (opt.truncate) {
    ResultSet del = dst_sess.query("DELETE FROM " + qdst);
    if (!del.ok) {
      rollback_if_tx();
      return fail("failed", "清空目标表失败: " + del.error);
    }
  }

  std::ostringstream ins;
  ins << "INSERT INTO " << qdst << " (";
  for (size_t c = 0; c < ncols; ++c) {
    if (c) ins << ", ";
    ins << dst_meta.quote_ident(src_names[c]);
  }
  ins << ") VALUES (";
  for (size_t c = 0; c < ncols; ++c) {
    if (c) ins << ", ";
    ins << dst_meta.placeholder(c + 1);
  }
  ins << ")";
  const std::string insert_sql = ins.str();

  uint64_t written = 0;
  size_t start = 0;
  while (start < n) {
    const size_t cnt = std::min<size_t>(opt.batch_size, n - start);
    std::vector<std::vector<DbSession::BatchValue>> params;
    params.reserve(cnt);
    for (size_t k = 0; k < cnt; ++k) {
      std::vector<DbSession::BatchValue> row;
      row.reserve(ncols);
      for (size_t c = 0; c < ncols; ++c) {
        DbSession::BatchValue bv;
        const MaskCell& cell = vals[start + k][c];
        if (cell.is_null) {
          bv.is_null = true;
        } else {
          bv.is_null = false;
          bv.text = cell.value;
        }
        row.push_back(std::move(bv));
      }
      params.push_back(std::move(row));
    }
    DbSession::BatchWriteResult wr = dst_sess.execute_batch(
        insert_sql, params, !use_tx && !opt.continue_on_error);
    if (wr.ok) {
      written += cnt;
      start += cnt;
      continue;
    }
    if (!opt.continue_on_error) {
      rollback_if_tx();
      return fail("insert_failed",
                  "第 " + std::to_string(start + wr.failed_index + 1) +
                      " 行写入目标表失败: " + wr.error);
    }
    const size_t fail_idx =
        wr.failed_index < params.size() ? wr.failed_index : params.size();
    written += fail_idx;
    if (fail_idx < params.size() && res.errors.size() < 100) {
      res.errors.push_back("第 " + std::to_string(start + fail_idx + 1) +
                           " 行写入目标表失败: " + wr.error);
    }
    for (size_t k = fail_idx + 1; k < params.size(); ++k) {
      std::vector<std::vector<DbSession::BatchValue>> single;
      single.push_back(params[k]);
      DbSession::BatchWriteResult one =
          dst_sess.execute_batch(insert_sql, single, false);
      if (one.ok) {
        ++written;
      } else if (res.errors.size() < 100) {
        res.errors.push_back("第 " + std::to_string(start + k + 1) +
                             " 行写入目标表失败: " + one.error);
      }
    }
    start += cnt;
  }
  if (use_tx) {
    std::string cerr;
    TxStatus cs = dst_sess.commit(&cerr);
    if (cs != TxStatus::Ok) {
      rollback_if_tx();
      return fail("commit_failed",
                  "提交目标事务失败: " +
                      (cerr.empty() ? std::string("后端不支持事务") : cerr));
    }
  }
  res.ok = true;
  res.rows_written = written;
  finish_elapsed();
  return res;
}

}  // namespace uvcat
