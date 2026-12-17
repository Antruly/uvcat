/**
 * 确定性格式保持假名化（pseudonymize）+ 整库自动脱敏规则推断 + mask_database。
 *
 * 设计要点：
 *   - 同一 (salt, category, 原值) 永远得到同一个假名，因此跨表引用（号牌、
 *     VIN、流水号、身份证号、姓名/电话等）在整库脱敏后仍然一致，关联查询
 *     不会断。
 *   - 输出尽量保持原值的字符类/长度/格式（18 位身份证带合法校验位、VIN 17 位、
 *     手机号 11 位、IP/MAC/邮箱等合法格式），方便业务测试。
 *   - 时间列不自动脱敏（默认跳过 date/datetime/timestamp/time），避免破坏
 *     按时间过滤的业务 SQL。
 *   - text/json 列：能被 nlohmann::json 解析时按字段语义递归脱敏（号牌/VIN/
 *     流水号/身份证/电话/姓名/地址/密码/hex 等），否则按自由文本替换 IP、邮箱、
 *     手机号、身份证号、号牌等。
 */
#include "uvcat/db/pseudonymize.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace uvcat {
namespace {

// ---------------- SHA-256（与 masking.cpp 独立实现，避免暴露内部符号） ----
inline uint32_t rotr32p(uint32_t x, int c) { return (x >> c) | (x << (32 - c)); }

std::string sha256_hex_p(const std::string& msg) {
  static const uint32_t K[64] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
      0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
      0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
      0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
      0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
      0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
      0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
      0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
      0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
      0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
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
      const uint32_t s0 = rotr32p(w[i - 15], 7) ^ rotr32p(w[i - 15], 18) ^
                          (w[i - 15] >> 3);
      const uint32_t s1 = rotr32p(w[i - 2], 17) ^ rotr32p(w[i - 2], 19) ^
                          (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t S1 = rotr32p(e, 6) ^ rotr32p(e, 11) ^ rotr32p(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = hh + S1 + ch + K[i] + w[i];
      const uint32_t S0 = rotr32p(a, 2) ^ rotr32p(a, 13) ^ rotr32p(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = S0 + maj;
      hh = g; g = f; f = e; e = d + t1;
      d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  static const char* tab = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (int i = 0; i < 8; ++i) {
    for (int sh = 28; sh >= 0; sh -= 4) {
      out.push_back(tab[(h[i] >> sh) & 0xf]);
    }
  }
  return out;
}

// ---------------- 基础工具 ----------------
std::vector<std::string> utf8_chars_p(const std::string& s) {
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

bool has_non_ascii(const std::string& s) {
  for (size_t i = 0; i < s.size(); ++i) {
    if (static_cast<unsigned char>(s[i]) >= 0x80) return true;
  }
  return false;
}

std::string lower_ascii(std::string s) {
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] >= 'A' && s[i] <= 'Z') s[i] = static_cast<char>(s[i] - 'A' + 'a');
  }
  return s;
}

std::string trim_ws(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
    ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' ||
                   s[b - 1] == '\n'))
    --b;
  return s.substr(a, b - a);
}

bool is_placeholder(const std::string& s) {
  if (s.empty()) return true;
  static const char* ph[] = {"-", "--", "\xE2\x80\x94", "\xE2\x80\x93", "null",
                             "NULL", "None", "none", "\xE6\x97\xA0",
                             "\xE6\x9C\xAA\xE7\x9F\xA5", "N/A", "n/a", "/", 0};
  for (int i = 0; ph[i]; ++i) if (s == ph[i]) return true;
  return false;
}

bool all_hex(const std::string& s) {
  if (s.empty()) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                    (c >= 'A' && c <= 'F');
    if (!ok) return false;
  }
  return true;
}

// ---------------- 伪随机字节流 ----------------
std::string pseudo_hex(const std::string& cat, const std::string& salt,
                       const std::string& val, int attempt, size_t nhex) {
  const std::string eff_salt = salt.empty() ? std::string("uvcat-mask-v1") : salt;
  std::string out;
  out.reserve(nhex + 128);
  for (int block = 0; out.size() < nhex; ++block) {
    std::ostringstream seed;
    seed << "uvcat-pseudo|" << cat << "|" << eff_salt << "|" << attempt << "|"
         << val << "|" << block;
    out += sha256_hex_p(seed.str());
  }
  out.resize(nhex);
  return out;
}

std::vector<unsigned char> pseudo_bytes(const std::string& cat,
                                        const std::string& salt,
                                        const std::string& val, int attempt,
                                        size_t nbytes) {
  const std::string hx = pseudo_hex(cat, salt, val, attempt, nbytes * 2);
  std::vector<unsigned char> out;
  out.reserve(nbytes);
  for (size_t i = 0; i + 1 < hx.size(); i += 2) {
    auto hv = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      return c - 'A' + 10;
    };
    out.push_back(static_cast<unsigned char>((hv(hx[i]) << 4) | hv(hx[i + 1])));
  }
  return out;
}

// ---------------- 格式保持生成器 ----------------
const char* kPlateAlph = "ABCDEFGHJKLMNPQRSTUVWXYZ0123456789";
const char* kVinAlph = "ABCDEFGHJKLMNPRSTUVWXYZ0123456789";
const char* kSurnames =
    "王李张刘陈杨黄赵吴周徐孙马朱胡郭何高林罗郑梁谢宋唐许韩冯邓曹彭曾肖田董"
    "袁潘于蒋蔡余杜叶程苏魏吕丁任沈姚卢姜崔钟谭陆汪范金石廖贾夏韦付方白邹孟"
    "熊秦邱江尹薛闫段雷侯龙史陶黎贺顾毛郝龚邵万钱严覃武戴莫孔向汤";
const char* kGiven =
    "伟芳娜敏静丽强磊军洋勇艳杰娟涛明超秀霞平刚桂英华玉兰萍鹏辉建文峰慧玲红"
    "梅婷雪琴琳晨宇欣怡佳琪浩然子轩梓涵一诺思远志杰嘉豪小雨";

std::string gen_plate(const std::string& in, const std::string& salt, int att) {
  const std::vector<std::string> ch = utf8_chars_p(in);
  const size_t L = ch.size();
  const std::string pref = "\xE6\xB5\x99" "A";  // 浙A
  if (L <= 1) return L == 0 ? in : std::string("\xE6\xB5\x99");
  if (L == 2) return pref;
  std::vector<unsigned char> b = pseudo_bytes("plate", salt, in, att, L + 2);
  std::string out = pref;
  for (size_t i = 0; i < L - 2; ++i) {
    out.push_back(kPlateAlph[b[i] % 34]);
  }
  return out;
}

std::string gen_vin(const std::string& in, const std::string& salt, int att) {
  const size_t L = (in.size() == 17) ? 17 : (in.size() >= 8 ? in.size() : 17);
  std::vector<unsigned char> b = pseudo_bytes("vin", salt, in, att, L + 2);
  std::string out;
  out.reserve(L);
  bool has_digit = false, has_alpha = false;
  for (size_t i = 0; i < L; ++i) {
    char c = kVinAlph[b[i] % 33];
    if (c >= '0' && c <= '9') has_digit = true;
    else has_alpha = true;
    out.push_back(c);
  }
  if (!has_digit && L > 0) out[L - 1] = '0';
  if (!has_alpha && L > 0) out[0] = 'L';
  return out;
}

std::string id_checksum(const std::string& body17) {
  static const int w[17] = {7, 9, 10, 5, 8, 4, 2, 1, 6, 3,
                            7, 9, 10, 5, 8, 4, 2};
  static const char* m = "10X98765432";
  int s = 0;
  for (int i = 0; i < 17; ++i) s += (body17[i] - '0') * w[i];
  return std::string(1, m[s % 11]);
}

std::string gen_id18(const std::string& in, const std::string& salt, int att) {
  std::vector<unsigned char> b = pseudo_bytes("idcard", salt, in, att, 32);
  const int year = 1960 + (b[0] % 45);
  const int mon = 1 + (b[1] % 12);
  const int day = 1 + (b[2] % 28);
  const int seq = (b[3] * 65536 + b[4] * 256 + b[5]) % 1000;
  char buf[64];
  std::snprintf(buf, sizeof(buf), "330101%04d%02d%02d%03d", year, mon, day, seq);
  std::string body(buf, 17);
  return body + id_checksum(body);
}

std::string gen_id15(const std::string& in, const std::string& salt, int att) {
  std::vector<unsigned char> b = pseudo_bytes("idcard", salt, in, att, 16);
  const int year = 1960 + (b[0] % 40);
  const int mon = 1 + (b[1] % 12);
  const int day = 1 + (b[2] % 28);
  const int seq = (b[3] * 256 + b[4]) % 1000;
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%02d%02d%02d%03d", year % 100, mon, day, seq);
  return buf;
}

std::string gen_format_preserve(const std::string& cat, const std::string& in,
                                const std::string& salt, int att) {
  std::vector<unsigned char> b = pseudo_bytes(cat, salt, in, att, in.size() + 4);
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    const char c = in[i];
    const unsigned char r = b[i];
    if (c >= '0' && c <= '9') out.push_back(static_cast<char>('0' + (r % 10)));
    else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>('A' + (r % 26)));
    else if (c >= 'a' && c <= 'z') out.push_back(static_cast<char>('a' + (r % 26)));
    else out.push_back(c);
  }
  return out;
}

std::string gen_phone(const std::string& in, const std::string& salt, int att) {
  static const char* prefixes[] = {"138", "139", "150", "151", "152", "155",
                                   "158", "159", "186", "187", "188", "189",
                                   "177", "133", "135", "136", "137"};
  std::vector<unsigned char> b = pseudo_bytes("phone", salt, in, att, 20);
  if (in.size() == 11) {
    const char* pref = prefixes[b[0] % 17];
    std::string out(pref, 3);
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>('0' + (b[1 + i] % 10)));
    return out;
  }
  std::string out;
  for (size_t i = 0; i < in.size(); ++i) {
    int d = b[i % b.size()] % 10;
    if (i == 0 && d == 0) d = 1;
    out.push_back(static_cast<char>('0' + d));
  }
  return out;
}

std::string gen_org(const std::string& in, const std::string& salt, int att) {
  std::vector<unsigned char> b = pseudo_bytes("org", salt, in, att, 16);
  const unsigned n = (static_cast<unsigned>(b[0]) * 65536u +
                      static_cast<unsigned>(b[1]) * 256u +
                      static_cast<unsigned>(b[2])) % 100000u;
  char buf[64];
  std::snprintf(buf, sizeof(buf), "\xE6\xB5\x8B\xE8\xAF\x95\xE5\x8D\x95\xE4\xBD\x8D%05u", n);
  return buf;
}

std::string gen_address(const std::string& in, const std::string& salt, int att) {
  std::vector<unsigned char> b = pseudo_bytes("address", salt, in, att, 16);
  const unsigned n = 100u + (static_cast<unsigned>(b[0]) * 256u +
                             static_cast<unsigned>(b[1])) % 900u;
  char buf[160];
  std::snprintf(buf, sizeof(buf),
                "\xE6\xB5\x99\xE6\xB1\x9F\xE7\x9C\x81\xE6\x9D\xAD\xE5\xB7\x9E\xE5\xB8\x82"
                "\xE8\xA5\xBF\xE6\xB9\x96\xE5\x8C\xBA\xE6\xB5\x8B\xE8\xAF\x95\xE8\xB7\xAF%u\xE5\x8F\xB7",
                n);
  return buf;
}

bool looks_company(const std::string& v) {
  static const char* kws[] = {
      "\xE5\x85\xAC\xE5\x8F\xB8",           // 公司
      "\xE9\x9B\x86\xE5\x9B\xA2",           // 集团
      "\xE5\x8E\x82",                       // 厂
      "\xE4\xB8\xAD\xE5\xBF\x83",           // 中心
      "\xE5\x90\x88\xE4\xBD\x9C\xE7\xA4\xBE", // 合作社
      "\xE6\x9C\x89\xE9\x99\x90",           // 有限
      "\xE6\xA3\x80\xE6\xB5\x8B\xE7\xAB\x99", // 检测站
      "\xE7\xBB\xB4\xE4\xBF\xAE",           // 维修
      "\xE8\xBD\xA6\xE7\xAE\xA1\xE6\x89\x80", // 车管所
      "\xE5\x8D\x95\xE4\xBD\x8D",           // 单位
      "\xE5\xAD\xA6\xE6\xA0\xA1",           // 学校
      "\xE5\x8C\xBB\xE9\x99\xA2",           // 医院
      0};
  for (int i = 0; kws[i]; ++i) {
    if (v.find(kws[i]) != std::string::npos) return true;
  }
  return false;
}

std::string gen_name(const std::string& in, const std::string& salt, int att) {
  if (looks_company(in)) return gen_org(in, salt, att);
  if (has_non_ascii(in)) {
    const std::vector<std::string> ch = utf8_chars_p(in);
    const std::vector<std::string> sn = utf8_chars_p(kSurnames);
    const std::vector<std::string> gv = utf8_chars_p(kGiven);
    size_t L = ch.size();
    if (L < 2) L = 2;
    if (L > 6) L = 3;
    std::vector<unsigned char> b = pseudo_bytes("name", salt, in, att, L + 4);
    std::string out = sn[b[0] % sn.size()];
    for (size_t i = 1; i < L; ++i) out += gv[b[i] % gv.size()];
    return out;
  }
  std::string hx = pseudo_hex("name", salt, in, att, 6);
  return "u" + hx;
}

std::string gen_secret(const std::string& in, const std::string& salt, int att) {
  if (in.size() >= 16 && all_hex(in)) return pseudo_hex("hex", salt, in, att, in.size());
  return "pwd_" + pseudo_hex("secret", salt, in, att, 10);
}

std::string gen_email(const std::string& in, const std::string& salt, int att) {
  return "user" + pseudo_hex("email", salt, in, att, 8) + "@example.com";
}

bool is_ipv4(const std::string& s) {
  std::smatch m;
  static const std::regex re(
      R"(^((25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])\.){3}(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])$)");
  return std::regex_match(s, m, re);
}

std::string gen_ip(const std::string& in, const std::string& salt, int att) {
  std::vector<unsigned char> b = pseudo_bytes("ip", salt, in, att, 8);
  char buf[64];
  std::snprintf(buf, sizeof(buf), "10.%d.%d.%d", 1 + b[0] % 254,
                1 + b[1] % 254, 1 + b[2] % 254);
  return buf;
}

std::string gen_mac(const std::string& in, const std::string& salt, int att) {
  std::vector<unsigned char> b = pseudo_bytes("mac", salt, in, att, 8);
  char buf[64];
  std::snprintf(buf, sizeof(buf), "02:00:%02X:%02X:%02X", b[0], b[1], b[2]);
  return buf;
}

std::string gen_number(const std::string& in, const std::string& salt, int att) {
  bool numeric = !in.empty();
  for (size_t i = 0; i < in.size(); ++i) {
    const char c = in[i];
    if (!((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+')) {
      numeric = false;
      break;
    }
  }
  if (!numeric) return gen_format_preserve("number", in, salt, att);
  return gen_format_preserve("number", in, salt, att);
}

long long days_from_civil(int y, unsigned m, unsigned d) {
  y -= (m <= 2) ? 1 : 0;
  const long long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<long long>(doe) - 719468;
}
void civil_from_days(long long z, int* y, unsigned* m, unsigned* d) {
  z += 719468;
  const long long era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const long long yy = static_cast<long long>(yoe) + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  *d = doy - (153 * mp + 2) / 5 + 1;
  *m = mp + (mp < 10 ? 3 : -9);
  *y = static_cast<int>(yy + (*m <= 2 ? 1 : 0));
}

std::string gen_date(const std::string& in, const std::string& salt, int att) {
  if (in.size() >= 10 && in[4] == in[7] &&
      (in[4] == '-' || in[4] == '/')) {
    bool ok = true;
    for (size_t i = 0; i < 10; ++i) {
      if (i == 4 || i == 7) continue;
      if (in[i] < '0' || in[i] > '9') { ok = false; break; }
    }
    if (ok) {
      int y = std::atoi(in.substr(0, 4).c_str());
      unsigned m = static_cast<unsigned>(std::atoi(in.substr(5, 2).c_str()));
      unsigned d = static_cast<unsigned>(std::atoi(in.substr(8, 2).c_str()));
      if (y >= 1900 && y <= 2100 && m >= 1 && m <= 12 && d >= 1 && d <= 31) {
        std::vector<unsigned char> b = pseudo_bytes("date", salt, in, att, 8);
        long long off = static_cast<long long>((b[0] << 8) | b[1]) % 7301 - 3650;
        if (off == 0) off = 1;
        long long days = days_from_civil(y, m, d) + off;
        int ny = y; unsigned nm = m, nd = d;
        civil_from_days(days, &ny, &nm, &nd);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%04d%c%02u%c%02u", ny, in[4], nm, in[4], nd);
        return std::string(buf) + in.substr(10);
      }
    }
  }
  return gen_format_preserve("date", in, salt, att);
}

std::string gen_hex(const std::string& in, const std::string& salt, int att) {
  const std::string hx = pseudo_hex("hex", salt, in, att, in.size());
  bool has_upper = false, has_lower = false;
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] >= 'A' && in[i] <= 'F') has_upper = true;
    if (in[i] >= 'a' && in[i] <= 'f') has_lower = true;
  }
  if (has_upper && !has_lower) {
    std::string out = hx;
    for (size_t i = 0; i < out.size(); ++i) {
      if (out[i] >= 'a' && out[i] <= 'f') out[i] = static_cast<char>(out[i] - 'a' + 'A');
    }
    return out;
  }
  return hx;
}

// ---------------- JSON / 文本脱敏 ----------------
std::string norm_key(const std::string& k) {
  std::string out;
  for (size_t i = 0; i < k.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(k[i]);
    if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
    else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
  }
  return out;
}

bool key_in(const std::string& nk, const std::set<std::string>& s) {
  return s.find(nk) != s.end();
}

std::string percent_decode(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      auto hv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
      };
      const int a = hv(s[i + 1]), b = hv(s[i + 2]);
      if (a >= 0 && b >= 0) {
        out.push_back(static_cast<char>((a << 4) | b));
        i += 2;
        continue;
      }
    }
    out.push_back(s[i]);
  }
  return out;
}

std::string percent_encode_nonascii(const std::string& s) {
  static const char* tab = "0123456789ABCDEF";
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c >= 0x80 || c == ' ') {
      out.push_back('%');
      out.push_back(tab[c >> 4]);
      out.push_back(tab[c & 0xf]);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string mask_free_text(const std::string& s, const std::string& salt);
std::string mask_text_value(const std::string& v, const std::string& salt);

std::string mask_config_value(const std::string& key, const std::string& name,
                              const std::string& v, const std::string& salt) {
  if (v.empty()) return v;
  const std::string k = lower_ascii(key);
  auto has = [&](const char* sub) {
    return (k.find(sub) != std::string::npos) ||
           (name.find(sub) != std::string::npos);
  };
  if (has("password") || has("passwd") || has("pwd") ||
      has("\xE5\xAF\x86\xE7\xA0\x81") || has("\xE5\x8F\xA3\xE4\xBB\xA4"))
    return pseudonymize_value("secret", salt, v);
  if (k == "organizationname" || has("\xE5\x8D\x95\xE4\xBD\x8D\xE6\x9C\xBA\xE6\x9E\x84\xE5\x90\x8D\xE7\xA7\xB0"))
    return pseudonymize_value("org", salt, v);
  if (k == "organizationcode" || k == "institutionscodesf" || k == "jgbh" ||
      k == "czrglbm" || k == "institutionscodeep" || k == "fwxlh" ||
      has("\xE6\x9C\xBA\xE6\x9E\x84\xE4\xBB\xA3\xE7\xA0\x81") ||
      has("\xE6\x9C\xBA\xE6\x9E\x84\xE7\xBC\x96\xE5\x8F\xB7"))
    return pseudonymize_value("code", salt, v);
  if (k == "transitionhp" || k == "freecheckplateheads") return "\xE6\xB5\x99" "A";
  if (k == "citycode") return "TESTAN";
  if (k == "regioncode") return "A";
  if (has("username") || has("\xE7\x94\xA8\xE6\x88\xB7\xE5\x90\x8D\xE6\x88\xB7") ||
      has("\xE8\xB4\xA6\xE5\x8F\xB7") || has("\xE7\x94\xA8\xE6\x88\xB7\xE6\xA0\x87\xE8\xAF\x86")) {
    if (has_non_ascii(v)) return pseudonymize_value("name", salt, v);
    return pseudonymize_value("secret", salt, v);
  }
  if (k == "accreditcode" || k == "businessserialno" || k == "terminalserialno" ||
      k == "videoserialno" || k == "pubhex" || k == "prihex" ||
      k == "wgrjszzs" || k == "checkrandom")
    return pseudonymize_value("secret", salt, v);
  if (k == "ftpserveip" || k == "zdsjip" || k == "terminalid") {
    if (is_ipv4(v)) return pseudonymize_value("ip", salt, v);
  }
  return mask_text_value(v, salt);
}

std::string mask_leaf_by_key(const std::string& key, const std::string& v,
                             const std::string& salt) {
  if (v.empty()) return v;
  const std::string nk = norm_key(key);
  static const std::set<std::string> kHex = {"verify", "decverify", "sign", "signature"};
  static const std::set<std::string> kSecret = {"password", "passwd", "pwd", "secret",
      "apikey", "accesskey", "privatekey", "token"};
  static const std::set<std::string> kId = {"idcard", "idcardnumber", "drivermemberidcard",
      "personinspectidcard", "loginmemberidcard", "outsidememberidcard",
      "chassismemberidcard", "dynamicmemberidcard", "outsideinspectionworkerno",
      "czrsfzmhm", "sfzmhm", "sfzh", "zjhm", "idcardno", "idno"};
  static const std::set<std::string> kPlate = {"platenumber", "hphm", "licenseplate",
      "plateno", "plate", "zchphm", "tractorplatenumber", "trailerplatenumber",
      "platenumberint"};
  static const std::set<std::string> kVin = {"vin", "vinno", "clsbdh", "vehiclevin",
      "tractorvin", "trailervin", "rvin", "frameno"};
  static const std::set<std::string> kSerial = {"serialnumber", "lsh", "jylsh", "extsn",
      "vehiclenumber", "drivingpermitcorenumber", "qualifiedmark", "roadtransportnumber",
      "xszbh", "sn", "snep", "snsf", "snint", "maintenancenumber",
      "vehicleinventorynumber", "czrglbm", "jgbh", "jyjgbh", "fwxlh",
      "institutionscode", "institutionscodeep", "institutionscodesf", "organizationcode"};
  static const std::set<std::string> kPhone = {"phone", "mobile", "telephone", "ownerphone",
      "personinspectphone", "directorphone", "legalrepresentativephone",
      "dailycontactphone", "contactphone", "sjhm", "lxdh", "dhhm", "tel",
      "cellphone", "phonenumber"};
  static const std::set<std::string> kAddr = {"address", "owneraddress", "contactaddress",
      "unitaddress", "homeaddress", "registeraddress", "residenceaddress",
      "mailaddress", "addr"};
  static const std::set<std::string> kName = {"owner", "personinspect", "loginmember",
      "drivermember", "drivermemberep", "drivermemberc1", "drivermemberdc",
      "drivermemberonline", "outsidemember", "dynamicmember", "chassismember",
      "ucmember", "authorizedsignatory", "outsideinspectionworker",
      "roadtestmembername", "applicant", "czrxm", "dly", "sjr", "ycy", "ycy2",
      "legalrepresentative", "director", "dailycontact", "drivername", "ownername",
      "username", "account", "operatorname", "outsiderinspectionworker"};

  if (key_in(nk, kHex)) {
    if (all_hex(v) && v.size() >= 8) return pseudonymize_value("hex", salt, v);
    return mask_free_text(v, salt);
  }
  if (key_in(nk, kSecret)) return pseudonymize_value("secret", salt, v);
  if (key_in(nk, kId) || (nk.size() >= 6 && nk.rfind("idcard", 0) == 0 &&
                          nk != "idcardname"))
    return pseudonymize_value("idcard", salt, v);
  if (key_in(nk, kPlate)) {
    if (has_non_ascii(v) || v.size() > 8) return pseudonymize_value("plate", salt, v);
    return pseudonymize_value("serial", salt, "\xE6\xB5\x99" + v);
  }
  if (key_in(nk, kVin) || (nk.size() >= 3 && nk.compare(nk.size() - 3, 3, "vin") == 0))
    return pseudonymize_value("vin", salt, v);
  if (key_in(nk, kSerial)) return pseudonymize_value("serial", salt, v);
  if ((nk.find("engine") != std::string::npos &&
       nk.size() >= 6 && nk.compare(nk.size() - 6, 6, "number") == 0) ||
      nk == "fdjh" || nk == "engineno")
    return pseudonymize_value("engine", salt, v);
  if (key_in(nk, kPhone) || (nk.size() >= 5 && nk.compare(nk.size() - 5, 5, "phone") == 0))
    return pseudonymize_value("phone", salt, v);
  if (key_in(nk, kAddr) || (nk.size() >= 7 && nk.compare(nk.size() - 7, 7, "address") == 0))
    return pseudonymize_value("address", salt, v);
  if (key_in(nk, kName)) {
    if (v.find('%') != std::string::npos) {
      const std::string dec = percent_decode(v);
      const std::string masked = pseudonymize_value("name", salt, dec);
      if (masked != dec) return percent_encode_nonascii(masked);
      return v;
    }
    return pseudonymize_value("name", salt, v);
  }
  if (nk == "institutionsname" || nk == "maintenancecompany")
    return pseudonymize_value("org", salt, v);
  if (nk == "ip" || nk == "ipaddress" || nk == "serverip" ||
      nk == "terminalip" || nk == "hostip" || nk == "siteip")
    return pseudonymize_value("ip", salt, v);
  if (nk == "mac" || nk == "macaddress")
    return pseudonymize_value("mac", salt, v);
  if (nk == "email" || nk == "mail")
    return pseudonymize_value("email", salt, v);
  return mask_free_text(v, salt);
}

nlohmann::json mask_json_node(const nlohmann::json& j, const std::string& key,
                              const std::string& salt, int depth);

std::string mask_json_string_value(const std::string& v, const std::string& key,
                                   const std::string& salt, int depth) {
  if (v.empty()) return v;
  const std::string t = trim_ws(v);
  if (!t.empty() && (t[0] == '{' || t[0] == '[') && depth < 12) {
    try {
      nlohmann::json parsed = nlohmann::json::parse(t);
      if (parsed.is_object() || parsed.is_array()) {
        nlohmann::json masked = mask_json_node(parsed, key, salt, depth + 1);
        return masked.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
      }
    } catch (...) {
    }
  }
  return mask_leaf_by_key(key, v, salt);
}

nlohmann::json mask_json_node(const nlohmann::json& j, const std::string& key,
                              const std::string& salt, int depth) {
  if (j.is_object()) {
    std::string ck, cn;
    bool has_cfg = false;
    for (auto it = j.begin(); it != j.end(); ++it) {
      const std::string nk = norm_key(it.key());
      if (nk == "configkey" || nk == "config_key") {
        if (it.value().is_string()) ck = it.value().get<std::string>();
        has_cfg = true;
      } else if (nk == "configname" || nk == "config_name") {
        if (it.value().is_string()) cn = it.value().get<std::string>();
      }
    }
    nlohmann::json out = nlohmann::json::object();
    for (auto it = j.begin(); it != j.end(); ++it) {
      const std::string k = it.key();
      const std::string nk = norm_key(k);
      if (has_cfg && (nk == "configvalue" || nk == "config_value") &&
          it.value().is_string()) {
        out[k] = mask_config_value(ck, cn, it.value().get<std::string>(), salt);
      } else if (it.value().is_string()) {
        out[k] = mask_json_string_value(it.value().get<std::string>(), k, salt, depth);
      } else if (it.value().is_object() || it.value().is_array()) {
        out[k] = mask_json_node(it.value(), k, salt, depth + 1);
      } else {
        out[k] = it.value();
      }
    }
    return out;
  }
  if (j.is_array()) {
    nlohmann::json out = nlohmann::json::array();
    for (auto it = j.begin(); it != j.end(); ++it) {
      if (it->is_string())
        out.push_back(mask_json_string_value(it->get<std::string>(), key, salt, depth));
      else if (it->is_object() || it->is_array())
        out.push_back(mask_json_node(*it, key, salt, depth + 1));
      else
        out.push_back(*it);
    }
    return out;
  }
  return j;
}

std::string mask_text_value(const std::string& v, const std::string& salt) {
  if (v.empty()) return v;
  const std::string t = trim_ws(v);
  if (!t.empty() && (t[0] == '{' || t[0] == '[')) {
    try {
      nlohmann::json parsed = nlohmann::json::parse(t);
      if (parsed.is_object() || parsed.is_array()) {
        nlohmann::json masked = mask_json_node(parsed, "", salt, 0);
        if (masked == parsed) return v;
        return masked.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
      }
    } catch (...) {
    }
  }
  return mask_free_text(v, salt);
}

// 自由文本：IP / 邮箱 / 手机号 / 身份证号 / 号牌 / password=xxx
std::string mask_free_text(const std::string& s, const std::string& salt) {
  if (s.empty()) return s;
  std::string cur = s;

  // password=xxx（DSN / URL）
  {
    static const std::regex re(R"((password|passwd|pwd)=([^&;\s"']+))",
                               std::regex_constants::icase);
    std::string out;
    auto begin = std::sregex_iterator(cur.begin(), cur.end(), re);
    auto end = std::sregex_iterator();
    size_t last = 0;
    for (auto it = begin; it != end; ++it) {
      out.append(cur, last, static_cast<size_t>(it->position() - last));
      out += (*it)[1].str();
      out += "=***";
      last = static_cast<size_t>(it->position() + it->length());
    }
    out.append(cur, last, std::string::npos);
    cur.swap(out);
  }

  // 邮箱
  {
    static const std::regex re(R"([A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,})");
    std::string out;
    auto begin = std::sregex_iterator(cur.begin(), cur.end(), re);
    auto end = std::sregex_iterator();
    size_t last = 0;
    for (auto it = begin; it != end; ++it) {
      out.append(cur, last, static_cast<size_t>(it->position() - last));
      out += pseudonymize_value("email", salt, it->str());
      last = static_cast<size_t>(it->position() + it->length());
    }
    out.append(cur, last, std::string::npos);
    cur.swap(out);
  }

  // IPv4
  {
    static const std::regex re(
        R"((25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])\.((25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])\.){2}(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9]))");
    std::string out;
    auto begin = std::sregex_iterator(cur.begin(), cur.end(), re);
    auto end = std::sregex_iterator();
    size_t last = 0;
    for (auto it = begin; it != end; ++it) {
      const size_t pos = static_cast<size_t>(it->position());
      const size_t epos = pos + static_cast<size_t>(it->length());
      const bool pre_ok = pos == 0 || !(std::isalnum(static_cast<unsigned char>(cur[pos - 1])) || cur[pos - 1] == '.');
      const bool post_ok = epos >= cur.size() || !(std::isalnum(static_cast<unsigned char>(cur[epos])) || cur[epos] == '.');
      out.append(cur, last, pos - last);
      if (pre_ok && post_ok) out += pseudonymize_value("ip", salt, it->str());
      else out += it->str();
      last = epos;
    }
    out.append(cur, last, std::string::npos);
    cur.swap(out);
  }

  // 连续数字串：11 位手机号 / 15·18 位身份证号（两端需为非字母数字）
  {
    std::string out;
    size_t i = 0;
    while (i < cur.size()) {
      if (cur[i] >= '0' && cur[i] <= '9') {
        size_t j = i;
        while (j < cur.size() && cur[j] >= '0' && cur[j] <= '9') ++j;
        const std::string run = cur.substr(i, j - i);
        const bool pre_ok = i == 0 || !std::isalnum(static_cast<unsigned char>(cur[i - 1]));
        const bool post_ok = j >= cur.size() || !std::isalnum(static_cast<unsigned char>(cur[j]));
        std::string repl = run;
        if (pre_ok && post_ok) {
          if (run.size() == 11 && run[0] == '1' && run[1] >= '3' && run[1] <= '9')
            repl = pseudonymize_value("phone", salt, run);
          else if (run.size() == 18 || run.size() == 15)
            repl = pseudonymize_value("idcard", salt, run);
        }
        out += repl;
        i = j;
      } else {
        out.push_back(cur[i++]);
      }
    }
    cur.swap(out);
  }

  // 百分号编码的 UTF-8 + 紧随的 ASCII 字母数字（日志 URL 里的中文号牌/姓名）
  {
    std::string out;
    size_t i = 0;
    while (i < cur.size()) {
      if (cur[i] == '%' && i + 2 < cur.size()) {
        auto hv = [](char c) -> int {
          if (c >= '0' && c <= '9') return c - '0';
          if (c >= 'a' && c <= 'f') return c - 'a' + 10;
          if (c >= 'A' && c <= 'F') return c - 'A' + 10;
          return -1;
        };
        size_t j = i;
        while (j + 2 < cur.size() && cur[j] == '%' && hv(cur[j + 1]) >= 0 && hv(cur[j + 2]) >= 0)
          j += 3;
        size_t k = j;
        while (k < cur.size() && ((cur[k] >= '0' && cur[k] <= '9') ||
                                  (cur[k] >= 'A' && cur[k] <= 'Z') ||
                                  (cur[k] >= 'a' && cur[k] <= 'z')))
          ++k;
        if (j > i) {
          const std::string raw = cur.substr(i, k - i);
          const std::string dec = percent_decode(raw);
          bool has_nonascii = false;
          for (size_t z = 0; z < dec.size(); ++z)
            if (static_cast<unsigned char>(dec[z]) >= 0x80) has_nonascii = true;
          if (has_nonascii) {
            const std::string masked = mask_free_text(dec, salt);
            if (masked != dec) out += percent_encode_nonascii(masked);
            else out += raw;
            i = k;
            continue;
          }
        }
      }
      out.push_back(cur[i++]);
    }
    cur.swap(out);
  }

  // 号牌：UTF-8 中文省字 + ASCII 字母 + 4~6 位字母数字
  {
    static const std::vector<std::string> provs = utf8_chars_p(
        "\xE4\xBA\xAC\xE6\xB4\xA5\xE6\xB2\xAA\xE6\xB8\x9D\xE5\x86\x80\xE8\xB1\xAB\xE8\xB1\xAB"
        "\xE4\xBA\x91\xE8\xBE\xBD\xE9\xBB\x91\xE6\xB9\x98\xE7\x9A\x96\xE9\xB2\x81\xE6\x96\xB0"
        "\xE8\x8B\x8F\xE6\xB5\x99\xE8\xB5\xA3\xE9\x84\x82\xE6\xA1\x82\xE7\x94\x98\xE6\x99\x8B"
        "\xE8\x92\x99\xE9\x99\x95\xE5\x90\x89\xE9\x97\xBD\xE8\xB4\xB5\xE7\xB2\xA4\xE9\x9D\x92"
        "\xE8\x97\x8F\xE5\xB7\x9D\xE5\xAE\x81\xE7\x90\xBC");
    std::string out;
    size_t i = 0;
    while (i < cur.size()) {
      bool consumed = false;
      for (size_t pi = 0; pi < provs.size() && !consumed; ++pi) {
        if (cur.compare(i, provs[pi].size(), provs[pi]) == 0) {
          const size_t after_prov = i + provs[pi].size();
          if (after_prov + 5 <= cur.size()) {
            const unsigned char c2 = static_cast<unsigned char>(cur[after_prov]);
            if ((c2 >= 'A' && c2 <= 'Z') || (c2 >= 'a' && c2 <= 'z') || c2 >= 0x80) {
              size_t second_len = 1;
              if (c2 >= 0xF0) second_len = 4;
              else if (c2 >= 0xE0) second_len = 3;
              else if (c2 >= 0xC0) second_len = 2;
              const size_t j = after_prov + second_len;
              size_t k = j;
              while (k < cur.size() && ((cur[k] >= '0' && cur[k] <= '9') ||
                                        (cur[k] >= 'A' && cur[k] <= 'Z') ||
                                        (cur[k] >= 'a' && cur[k] <= 'z')))
                ++k;
              const size_t suf = k - j;
              if (suf >= 4 && suf <= 8) {
                const bool pre_ok = i == 0 || !std::isalnum(static_cast<unsigned char>(cur[i - 1]));
                const bool post_ok = k >= cur.size() || !std::isalnum(static_cast<unsigned char>(cur[k]));
                if (pre_ok && post_ok) {
                  out += pseudonymize_value("plate", salt, cur.substr(i, k - i));
                  i = k;
                  consumed = true;
                }
              }
            }
          }
        }
      }
      if (!consumed) {
        out.push_back(cur[i]);
        ++i;
      }
    }
    cur.swap(out);
  }

  // 流水号 token：TCJCAN... / 12 位数字+字母+数字
  {
    std::string out;
    size_t i = 0;
    while (i < cur.size()) {
      const unsigned char c = static_cast<unsigned char>(cur[i]);
      if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
        size_t j = i;
        while (j < cur.size()) {
          const unsigned char d = static_cast<unsigned char>(cur[j]);
          if (!((d >= '0' && d <= '9') || (d >= 'A' && d <= 'Z') ||
                (d >= 'a' && d <= 'z')))
            break;
          ++j;
        }
        const std::string tok = cur.substr(i, j - i);
        bool serial = false;
        if (tok.size() >= 10 && tok.compare(0, 6, "TCJCAN") == 0) serial = true;
        else if (tok.size() >= 14) {
          bool pat = true;
          for (size_t z = 0; z < 12; ++z)
            if (!(tok[z] >= '0' && tok[z] <= '9')) pat = false;
          if (pat && tok[12] >= 'A' && tok[12] <= 'Z') {
            for (size_t z = 13; z < tok.size(); ++z) {
              const char q = tok[z];
              if (!((q >= '0' && q <= '9') || (q >= 'A' && q <= 'Z'))) pat = false;
            }
            if (pat) serial = true;
          }
        }
        if (serial) out += pseudonymize_value("serial", salt, tok);
        else out += tok;
        i = j;
      } else {
        out.push_back(cur[i++]);
      }
    }
    cur.swap(out);
  }
  return cur;
}

// ---------------- 对外：pseudonymize_value ----------------
std::string pseudonymize_once(const std::string& category,
                              const std::string& salt, const std::string& in) {
  if (category == "plate") return gen_plate(in, salt, 0);
  if (category == "vin") return gen_vin(in, salt, 0);
  if (category == "idcard") {
    static const std::regex partial(R"(^([0-9]{6})(\*+)([0-9A-Za-z]{4})$)");
    std::smatch m;
    if (std::regex_match(in, m, partial)) {
      std::vector<unsigned char> b = pseudo_bytes("idcard", salt, in, 0, 8);
      std::string out = "330101" + m[2].str();
      for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>('0' + (b[i] % 10)));
      return out;
    }
    bool all18 = in.size() == 18;
    if (all18) {
      for (size_t i = 0; i < 17; ++i) if (!(in[i] >= '0' && in[i] <= '9')) all18 = false;
      if (!(in[17] >= '0' && in[17] <= '9') && in[17] != 'X' && in[17] != 'x') all18 = false;
    }
    if (all18) return gen_id18(in, salt, 0);
    bool all15 = in.size() == 15;
    if (all15) for (size_t i = 0; i < 15; ++i) if (!(in[i] >= '0' && in[i] <= '9')) all15 = false;
    if (all15) return gen_id15(in, salt, 0);
    return gen_format_preserve("idcard", in, salt, 0);
  }
  if (category == "phone") {
    bool digits = !in.empty();
    for (size_t i = 0; i < in.size(); ++i) if (!(in[i] >= '0' && in[i] <= '9')) digits = false;
    if (digits && in.size() >= 7 && in.size() <= 15) return gen_phone(in, salt, 0);
    if (in.size() >= 16 && all_hex(in)) return gen_hex(in, salt, 0);
    return gen_secret(in, salt, 0);
  }
  if (category == "name") return gen_name(in, salt, 0);
  if (category == "org") return gen_org(in, salt, 0);
  if (category == "address") return gen_address(in, salt, 0);
  if (category == "engine") return gen_format_preserve("engine", in, salt, 0);
  if (category == "code") return gen_format_preserve("code", in, salt, 0);
  if (category == "serial") {
    if (has_non_ascii(in)) return gen_plate(in, salt, 0);
    return gen_format_preserve("code", in, salt, 0);
  }
  if (category == "ip") {
    if (is_ipv4(in)) return gen_ip(in, salt, 0);
    return mask_free_text(in, salt);
  }
  if (category == "mac") return gen_mac(in, salt, 0);
  if (category == "email") return gen_email(in, salt, 0);
  if (category == "secret") return gen_secret(in, salt, 0);
  if (category == "hex") return gen_hex(in, salt, 0);
  if (category == "number") return gen_number(in, salt, 0);
  if (category == "date") return gen_date(in, salt, 0);
  if (category == "text" || category == "json") return mask_text_value(in, salt);
  return in;
}

bool valid_category(const std::string& cat) {
  static const char* cats[] = {"plate", "vin", "idcard", "phone", "name",
                               "org", "address", "engine", "code", "serial",
                               "ip", "mac", "email", "secret", "hex", "text",
                               "json", "number", "date", 0};
  for (int i = 0; cats[i]; ++i) if (cat == cats[i]) return true;
  return false;
}

}  // namespace

bool pseudonymize_category_valid(const std::string& category) {
  return valid_category(category);
}

std::string pseudonymize_value(const std::string& category,
                               const std::string& salt,
                               const std::string& value) {
  if (value.empty() || !valid_category(category)) return value;
  if (is_placeholder(value)) return value;
  for (int attempt = 0; attempt < 8; ++attempt) {
    const std::string out = pseudonymize_once(category, salt, value);
    if (out != value) return out;
  }
  // 极低概率自撞：对自由文本直接返回原值（已尝试 8 次）
  return pseudonymize_once(category, salt, value);
}

// ---------------- 自动规则推断 ----------------
std::vector<MaskColumnOptions> infer_mask_columns(
    const std::string& table, const std::vector<ColumnInfo>& cols,
    const std::string& salt) {
  (void)table;
  static const std::set<std::string> serial_names = {"serial_number", "first_serial_number",
      "re_serial_number", "sn_sf", "sn_ep", "sn_int", "report_number_sf",
      "report_number_ep", "report_number_int"};
  static const std::set<std::string> plate_names = {"plate_number", "plate_number_int",
      "tractor_plate_number", "trailer_plate_number", "plate", "plate_no",
      "license_plate"};
  static const std::set<std::string> vin_names = {"vin", "tractor_vin", "trailer_vin"};
  static const std::set<std::string> engine_names = {"engine_number", "electromotor_number",
      "after_engine_number"};
  static const std::set<std::string> name_names = {"owner", "login_member", "person_inspect",
      "outside_member", "dynamic_member", "chassis_member", "driver_member",
      "driver_member_ep", "driver_member_c1", "driver_member_dc", "driver_member_online",
      "uc_member", "authorized_signatory", "outside_inspection_worker",
      "road_test_member_name", "applicant", "verifier", "legal_representative",
      "director", "daily_contact", "operator_name", "user_name", "account",
      "rcczry", "djczry", "jyczry", "name", "full_name", "real_name",
      "customer_name", "contact_name"};
  static const std::set<std::string> text_names = {"request", "response", "report_data_sf",
      "report_data_number", "json_data", "vehicle_data", "content", "detail",
      "ep_json", "ux_json", "other_info_json", "check_data", "items", "items_ep",
      "setting_json", "ori_setting_json", "config_value", "default_value",
      "net_query_result_description", "remarks", "reason", "suggestion",
      "description", "cause_of_failure", "exception_info", "photo_path",
      "video_path", "file_name", "video_name", "file_path", "profile_photo",
      "signature", "driver_licence_photo", "photo_odometer", "photo_nameplate",
      "photo_plate_number", "unqualified_photo", "unqualified_photo_outside",
      "unqualified_work_photo", "template_url", "interface_url",
      "note", "notes", "message", "msg", "remark", "payload", "log", "body",
      "profile"};

  std::vector<MaskColumnOptions> out;
  for (size_t i = 0; i < cols.size(); ++i) {
    const ColumnInfo& c = cols[i];
    const std::string n = lower_ascii(c.name);
    const std::string cmt = c.comment;
    const std::string dt = lower_ascii(c.data_type.empty() ? c.column_type : c.data_type);
    if (dt.find("date") != std::string::npos || dt.find("time") != std::string::npos)
      continue;  // 时间列默认保持原值
    const bool numeric = dt.find("int") != std::string::npos ||
                         dt.find("decimal") != std::string::npos ||
                         dt.find("numeric") != std::string::npos ||
                         dt.find("float") != std::string::npos ||
                         dt.find("double") != std::string::npos ||
                         dt.find("real") != std::string::npos;
    std::string cat;
    if (serial_names.count(n)) cat = "serial";
    else if (plate_names.count(n)) cat = "plate";
    else if (vin_names.count(n)) cat = "vin";
    else if (engine_names.count(n)) cat = "engine";
    else if (n == "idcard" || n == "id_card" || n == "idcard_number" ||
             n == "outside_inspection_worker_no" ||
             (n.size() > 7 && n.compare(n.size() - 7, 7, "_idcard") == 0))
      cat = "idcard";
    else if (n == "phone" || n == "mobile" || n == "tel" || n == "telephone" ||
             (n.size() > 6 && n.compare(n.size() - 6, 6, "_phone") == 0))
      cat = "phone";
    else if (n == "password") cat = "secret";
    else if (n == "verify") cat = "hex";
    else if (n == "ip" || (n.size() > 3 && n.compare(n.size() - 3, 3, "_ip") == 0))
      cat = "ip";
    else if (n == "mac" || (n.size() > 4 && n.compare(n.size() - 4, 4, "_mac") == 0))
      cat = "mac";
    else if (name_names.count(n)) cat = "name";
    else if (n == "institutions_name" || n == "maintenance_company") cat = "org";
    else if (n == "owner_address" || n == "contact_address" || n == "unit_address" ||
             n == "address" || n == "addr" || n == "home_address" ||
             n == "detail_address")
      cat = "address";
    else if (n == "institutions_code") cat = "code";
    else if (n == "email" || n == "mail" || n == "owner_email" || n == "user_email" ||
             cmt.find("\xE9\x82\xAE\xE7\xAE\xB1") != std::string::npos) cat = "email";
    else if (text_names.count(n)) cat = "text";
    else if (dt.find("json") != std::string::npos) cat = "json";
    // 中文注释兜底（列名不标准时也能识别）
    if (cat.empty() && !cmt.empty()) {
      if (cmt.find("\xE8\xBA\xAB\xE4\xBB\xBD\xE8\xAF\x81") != std::string::npos) cat = "idcard";
      else if (cmt.find("\xE8\x81\x94\xE7\xB3\xBB\xE6\x96\xB9\xE5\xBC\x8F") != std::string::npos ||
               cmt.find("\xE6\x89\x8B\xE6\x9C\xBA") != std::string::npos ||
               cmt.find("\xE7\x94\xB5\xE8\xAF\x9D") != std::string::npos) cat = "phone";
      else if (cmt.find("\xE5\x8F\xB7\xE7\x89\x8C\xE5\x8F\xB7\xE7\xA0\x81") != std::string::npos) cat = "plate";
      else if (cmt.find("\xE8\xBD\xA6\xE8\xBE\x86\xE8\xAF\x86\xE5\x88\xAB\xE4\xBB\xA3\xE5\x8F\xB7") != std::string::npos ||
               cmt.find("\xE8\xBD\xA6\xE6\x9E\xB6") != std::string::npos) cat = "vin";
      else if (cmt.find("\xE5\x8F\x91\xE5\x8A\xA8\xE6\x9C\xBA\xE5\x8F\xB7") != std::string::npos) cat = "engine";
      else if (cmt.find("\xE5\xA7\x93\xE5\x90\x8D") != std::string::npos ||
               cmt.find("\xE8\x81\x94\xE7\xB3\xBB\xE4\xBA\xBA") != std::string::npos ||
               cmt.find("\xE6\x89\x80\xE6\x9C\x89\xE4\xBA\xBA") != std::string::npos ||
               cmt.find("\xE6\x93\x8D\xE4\xBD\x9C\xE4\xBA\xBA") != std::string::npos) cat = "name";
      else if (cmt.find("\xE5\x9C\xB0\xE5\x9D\x80") != std::string::npos ||
               cmt.find("\xE4\xBD\x8F\xE5\x9D\x80") != std::string::npos) cat = "address";
      else if (cmt.find("\xE5\xAF\x86\xE7\xA0\x81") != std::string::npos) cat = "secret";
      else if (cmt.find("\xE6\xB5\x81\xE6\xB0\xB4\xE5\x8F\xB7") != std::string::npos) cat = "serial";
      else if (cmt.find("IP\xE5\x9C\xB0\xE5\x9D\x80") != std::string::npos) cat = "ip";
      else if (cmt.find("\xE7\x85\xA7\xE7\x89\x87") != std::string::npos ||
               cmt.find("\xE8\xA7\x86\xE9\xA2\x91") != std::string::npos) cat = "text";
    }
    if (cat.empty()) continue;
    if (numeric && cat != "secret" && cat != "hex") continue;
    if (cat == "text" && numeric) continue;
    MaskColumnOptions mc;
    mc.name = c.name;
    mc.technique = "pseudonymize";
    mc.category = cat;
    mc.salt = salt;
    out.push_back(mc);
  }
  return out;
}

// ---------------- 整库脱敏 ----------------
MaskDatabaseResult mask_database(DbKind kind, DbSession& sess,
                                 MetadataProvider& meta,
                                 const MaskDatabaseOptions& opt) {
  MaskDatabaseResult res;
  res.schema = opt.schema;
  res.dry_run = opt.dry_run;
  const auto t0 = std::chrono::steady_clock::now();
  auto finish = [&]() {
    const auto t1 = std::chrono::steady_clock::now();
    res.elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());
  };
  if (opt.schema.empty()) {
    res.ok = false;
    res.code = "bad_request";
    res.error = "缺少 schema";
    finish();
    return res;
  }
  std::vector<TableInfo> tables;
  std::string err;
  if (!meta.list_tables(opt.schema, &tables, &err)) {
    res.ok = false;
    res.code = "failed";
    res.error = "读取表列表失败: " + err;
    finish();
    return res;
  }
  std::map<std::string, const TableInfo*> byname;
  for (size_t i = 0; i < tables.size(); ++i) byname[tables[i].name] = &tables[i];
  std::vector<std::string> selected;
  if (!opt.tables.empty()) {
    for (size_t i = 0; i < opt.tables.size(); ++i) {
      if (!byname.count(opt.tables[i])) {
        res.ok = false;
        res.code = "bad_request";
        res.error = "表不存在: " + opt.tables[i];
        finish();
        return res;
      }
      selected.push_back(opt.tables[i]);
    }
  } else {
    for (size_t i = 0; i < tables.size(); ++i) {
      const std::string typ = lower_ascii(tables[i].type);
      const std::string nm = lower_ascii(tables[i].name);
      if (typ.find("view") != std::string::npos || nm.find("sqlite_") == 0) continue;
      selected.push_back(tables[i].name);
    }
  }
  std::sort(selected.begin(), selected.end());
  res.tables_total = selected.size();
  bool any_failed = false;
  for (size_t ti = 0; ti < selected.size(); ++ti) {
    const std::string& tname = selected[ti];
    MaskDatabaseTableResult tr;
    tr.table = tname;
    const auto tt0 = std::chrono::steady_clock::now();
    std::vector<ColumnInfo> cols;
    std::string cerr;
    if (!meta.list_columns(opt.schema, tname, &cols, &cerr)) {
      tr.ok = false;
      tr.code = "failed";
      tr.error = "读取列失败: " + cerr;
      any_failed = true;
      res.tables.push_back(tr);
      if (!opt.continue_on_error) break;
      continue;
    }
    std::vector<MaskColumnOptions> rules;
    if (opt.auto_rules) rules = infer_mask_columns(tname, cols, opt.salt);
    if (rules.empty()) {
      ++res.tables_skipped;
      continue;
    }
    tr.columns = rules;
    MaskOptions mo;
    mo.schema = opt.schema;
    mo.table = tname;
    mo.columns = rules;
    mo.dry_run = opt.dry_run;
    mo.use_transaction = opt.use_transaction;
    mo.continue_on_error = opt.continue_on_error;
    mo.max_rows = opt.max_rows;
    mo.sample_limit = opt.sample_limit;
    MaskResult mr = mask_table(kind, sess, meta, mo);
    tr.ok = mr.ok;
    tr.code = mr.code;
    tr.error = mr.error;
    tr.rows_scanned = mr.rows_scanned;
    tr.rows_updated = mr.rows_updated;
    tr.errors = mr.errors;
    tr.sample = mr.sample;
    const auto tt1 = std::chrono::steady_clock::now();
    tr.elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(tt1 - tt0).count());
    res.rows_scanned += tr.rows_scanned;
    res.rows_updated += tr.rows_updated;
    ++res.tables_masked;
    if (!tr.ok) any_failed = true;
    res.tables.push_back(tr);
    if (!tr.ok && !opt.continue_on_error) break;
  }
  res.ok = !any_failed;
  if (any_failed) {
    res.code = "failed";
    res.error = "部分表脱敏失败";
  }
  finish();
  return res;
}

}  // namespace uvcat
