/**
 * 数据生成实现 —— 见 include/uvcat/db/generator.h。
 *
 * 生成在 C++ 侧完成，插入用 execute_batch 参数化批写。随机源用
 * std::mt19937_64；`seed != 0` 时可复现（测试里用来断言相同 seed 两次生成
 * 完全一致）。
 */
#include "uvcat/db/generator.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <set>
#include <sstream>

namespace uvcat {

namespace {

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

bool parse_datetime_text(const std::string& s, int64_t* epoch,
                         bool* had_time = nullptr) {
  std::string t = s;
  if (t.size() >= 11 && (t[10] == ' ' || t[10] == 'T')) t[10] = ' ';
  int y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
  int n = std::sscanf(t.c_str(), "%d-%d-%d %d:%d:%d", &y, &mo, &d, &hh, &mi,
                      &ss);
  if (n == 3) {
    if (t.size() != 10) return false;
    hh = mi = ss = 0;
    if (had_time) *had_time = false;
  } else if (n == 6) {
    if (had_time) *had_time = true;
  } else {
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

std::string format_datetime(int64_t epoch, const char* fmt) {
  std::time_t t = static_cast<std::time_t>(epoch);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof(buf), fmt, &tm);
  return buf;
}

bool valid_generator(const std::string& g) {
  static const char* kAll[] = {
      "sequence", "number", "decimal", "string", "uuid",
      "name", "full_name", "first_name", "last_name", "email", "phone",
      "city", "country", "company", "date", "time", "datetime",
      "boolean", "enum", "ip", "mac", "credit_card", "constant"};
  for (const char* x : kAll) {
    if (g == x) return true;
  }
  return false;
}

/// 从 "varchar(64)" / "NUMERIC(10,2)" 里拆出长度/小数位。
int width_from_type(const std::string& t) {
  const size_t l = t.find('(');
  if (l == std::string::npos) return 0;
  int n = 0;
  size_t i = l + 1;
  while (i < t.size() && t[i] >= '0' && t[i] <= '9') {
    n = n * 10 + (t[i] - '0');
    if (n > 100000) break;
    ++i;
  }
  return n;
}

bool truthy_type(const std::string& t) {
  const std::string lo = lower_ascii(t);
  return lo.find("bool") != std::string::npos || lo == "bit";
}

struct GenRuntime {
  GenColumnOptions opt;
  std::string gen;           ///< 解析后的生成器名（auto 已展开）
  int string_len = 12;
  int64_t start_epoch = 0;
  int64_t end_epoch = 0;
  bool end_has_time = false;
  std::set<std::string> used;  ///< unique 去重用
};

bool resolve_auto(const ColumnInfo& col, GenRuntime* rt) {
  const std::string dt = lower_ascii(col.data_type);
  const std::string ct = lower_ascii(col.column_type);
  const std::string name = lower_ascii(col.name);
  if (truthy_type(dt) || ct.find("tinyint(1)") == 0 ||
      name.find("is_") == 0 || name.find("has_") == 0) {
    rt->gen = "boolean";
    rt->opt.style = "int";
    return true;
  }
  const bool is_int = dt.find("int") != std::string::npos ||
                      dt.find("serial") != std::string::npos ||
                      dt == "number";
  if (is_int || dt.find("decimal") != std::string::npos ||
      dt.find("numeric") != std::string::npos ||
      dt.find("float") != std::string::npos ||
      dt.find("double") != std::string::npos ||
      dt.find("real") != std::string::npos ||
      dt.find("money") != std::string::npos) {
    if (is_int) {
      if (col.column_key == "PRI") {
        rt->gen = "sequence";
        rt->opt.start = 1;
        rt->opt.step = 1;
      } else {
        rt->gen = "number";
        rt->opt.min = 1;
        rt->opt.max = 10000;
        rt->opt.decimals = 0;
      }
    } else {
      rt->gen = "decimal";
      rt->opt.min = 1;
      rt->opt.max = 1000;
      rt->opt.decimals = 2;
      const int w = width_from_type(ct);
      (void)w;
    }
    return true;
  }
  if (dt == "date") {
    rt->gen = "date";
    return true;
  }
  if (dt == "time") {
    rt->gen = "time";
    return true;
  }
  if (dt.find("timestamp") != std::string::npos ||
      dt.find("datetime") != std::string::npos) {
    rt->gen = "datetime";
    return true;
  }
  // 文本类再按列名给语义化生成器；对不上就用定长随机串。
  if (name == "email" || name.find("email") != std::string::npos) {
    rt->gen = "email";
    return true;
  }
  if (name.find("phone") != std::string::npos ||
      name.find("mobile") != std::string::npos) {
    rt->gen = "phone";
    return true;
  }
  if (name == "first_name" || name == "firstname") {
    rt->gen = "first_name";
    return true;
  }
  if (name == "last_name" || name == "lastname") {
    rt->gen = "last_name";
    return true;
  }
  if (name == "name" || name == "full_name" || name == "fullname") {
    rt->gen = "full_name";
    return true;
  }
  if (name == "city") { rt->gen = "city"; return true; }
  if (name == "country") { rt->gen = "country"; return true; }
  if (name == "company") { rt->gen = "company"; return true; }
  if (name == "ip" || name == "ip_addr" || name == "ipv4") {
    rt->gen = "ip";
    return true;
  }
  if (name == "mac" || name == "mac_addr") { rt->gen = "mac"; return true; }
  if (name == "uuid") { rt->gen = "uuid"; return true; }
  if (name == "status" || name == "state") {
    rt->gen = "string";
    rt->string_len = 8;
    rt->opt.length = 8;
    rt->opt.charset = "lower";
    return true;
  }
  // 文本 / 其它：定长随机串，长度取列宽（上限 16）或默认 12
  rt->gen = "string";
  const int w = width_from_type(ct);
  rt->string_len = (w > 0 && w <= 64) ? std::min(w, 16) : 12;
  rt->opt.length = rt->string_len;
  rt->opt.charset = "alnum";
  return true;
}

bool validate_gen(GenRuntime* rt, const ColumnInfo& col, std::string* err) {
  std::string g = trim(rt->opt.generator);
  if (g.empty() || g == "auto") {
    resolve_auto(col, rt);
    g = rt->gen;
  } else {
    g = lower_ascii(g);
    if (!valid_generator(g)) {
      *err = "未知 generator: " + rt->opt.generator;
      return false;
    }
    rt->gen = g;
  }
  if (g == "string") {
    if (rt->opt.length < 0 || rt->opt.length > 1000) {
      *err = "string.length 必须在 0..1000 之间";
      return false;
    }
    if (rt->opt.length == 0) {
      const int w = width_from_type(lower_ascii(col.column_type));
      rt->string_len = (w > 0 && w <= 64) ? std::min(w, 16) : 12;
    } else {
      rt->string_len = rt->opt.length;
    }
    const std::string cs = rt->opt.charset.empty() ? "alnum" : rt->opt.charset;
    if (cs != "alnum" && cs != "alpha" && cs != "digits" && cs != "hex" &&
        cs != "lower" && cs != "ascii") {
      *err = "未知 string.charset: " + rt->opt.charset;
      return false;
    }
  } else if (g == "number" || g == "decimal") {
    if (!(rt->opt.min <= rt->opt.max)) {
      *err = g + " 要求 min <= max";
      return false;
    }
    if (rt->opt.decimals < 0 || rt->opt.decimals > 10) {
      *err = "decimals 必须在 0..10 之间";
      return false;
    }
    if (g == "decimal" && rt->opt.decimals == 0) rt->opt.decimals = 2;
  } else if (g == "date" || g == "time" || g == "datetime") {
    if (g == "time") {
      // time 用 start_date/end_date 里的 HH:MM:SS；不合法时退回整天
    } else {
      bool st_time = false, en_time = false;
      if (!parse_datetime_text(rt->opt.start_date, &rt->start_epoch,
                               &st_time) ||
          !parse_datetime_text(rt->opt.end_date, &rt->end_epoch, &en_time)) {
        *err = g + " 的 start/end 格式应为 YYYY-MM-DD 或 YYYY-MM-DD HH:MM:SS";
        return false;
      }
      if (!en_time && g == "datetime") rt->end_epoch += 86399;
      rt->end_has_time = en_time;
      if (rt->start_epoch > rt->end_epoch) {
        *err = g + " 要求 start <= end";
        return false;
      }
    }
  } else if (g == "enum") {
    if (rt->opt.values.empty()) {
      *err = "enum 需要非空的 values";
      return false;
    }
  } else if (g == "boolean") {
    if (!rt->opt.style.empty() && rt->opt.style != "int" &&
        rt->opt.style != "bool") {
      *err = "boolean.style 只支持 int 或 bool";
      return false;
    }
    if (rt->opt.style.empty()) rt->opt.style = "int";
  }
  if (!(rt->opt.null_percent >= 0) || rt->opt.null_percent > 100) {
    *err = "null_percent 必须在 0..100 之间";
    return false;
  }
  if (!rt->opt.case_convert.empty()) {
    const std::string cc = lower_ascii(rt->opt.case_convert);
    if (cc != "lower" && cc != "upper" && cc != "proper") {
      *err = "case_convert 只支持 lower / upper / proper";
      return false;
    }
  }
  return true;
}

const char* const kFirstNames[] = {
    "James", "Mary", "John", "Patricia", "Robert", "Jennifer", "Michael",
    "Linda", "William", "Elizabeth", "David", "Barbara", "Richard", "Susan",
    "Joseph", "Jessica", "Thomas", "Sarah", "Charles", "Karen"};
const char* const kLastNames[] = {
    "Smith", "Johnson", "Williams", "Brown", "Jones", "Garcia", "Miller",
    "Davis", "Rodriguez", "Martinez", "Hernandez", "Lopez", "Gonzalez",
    "Wilson", "Anderson", "Thomas", "Taylor", "Moore", "Jackson", "Martin"};
const char* const kDomains[] = {
    "example.com", "example.org", "example.net", "mail.test", "inbox.test"};
const char* const kCities[] = {
    "Beijing", "Shanghai", "New York", "London", "Tokyo", "Paris", "Berlin",
    "Sydney", "Toronto", "Singapore", "Seoul", "Madrid"};
const char* const kCountries[] = {
    "China", "United States", "United Kingdom", "Japan", "France", "Germany",
    "Canada", "Australia", "Singapore", "South Korea", "Spain"};
const char* const kCompanies[] = {
    "Acme Corp", "Globex", "Initech", "Umbrella Labs", "Soylent", "Hooli",
    "Stark Industries", "Wayne Enterprises", "Wonka Industries", "Tyrell"};

std::string pick(const std::vector<std::string>& v, std::mt19937_64& rng) {
  std::uniform_int_distribution<size_t> d(0, v.size() - 1);
  return v[d(rng)];
}
std::vector<std::string> to_vec(const char* const* arr, size_t n) {
  return std::vector<std::string>(arr, arr + n);
}

std::string rand_chars(std::mt19937_64& rng, int len, const std::string& pool) {
  std::uniform_int_distribution<size_t> d(0, pool.size() - 1);
  std::string out;
  out.reserve(static_cast<size_t>(len));
  for (int i = 0; i < len; ++i) out.push_back(pool[d(rng)]);
  return out;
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

std::string apply_case(const std::string& s, const std::string& mode) {
  if (mode.empty()) return s;
  const std::string m = lower_ascii(mode);
  std::string out = s;
  if (m == "lower") {
    for (char& c : out) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
  } else if (m == "upper") {
    for (char& c : out) {
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
  } else if (m == "proper") {
    bool start_of_word = true;
    for (char& c : out) {
      if (c >= 'A' && c <= 'Z' && !start_of_word) {
        c = static_cast<char>(c - 'A' + 'a');
      } else if (c >= 'a' && c <= 'z' && start_of_word) {
        c = static_cast<char>(c - 'a' + 'A');
      }
      start_of_word = (c == ' ' || c == '_' || c == '-' || c == '.');
    }
  }
  return out;
}

/// 生成一个原始值（不含 null_percent / unique 处理）。
bool generate_value(GenRuntime& rt, uint64_t row_index, std::mt19937_64& rng,
                    std::string* out, std::string* err) {
  const GenColumnOptions& o = rt.opt;
  const std::string& g = rt.gen;
  if (g == "sequence") {
    const long long v =
        o.start + o.step * static_cast<long long>(row_index);
    *out = std::to_string(v);
    return true;
  }
  if (g == "number") {
    if (o.decimals > 0) {
      std::uniform_real_distribution<double> d(o.min, o.max);
      *out = format_decimal(d(rng), o.decimals);
    } else {
      const long long lo = static_cast<long long>(std::ceil(o.min));
      const long long hi = static_cast<long long>(std::floor(o.max));
      if (lo > hi) {
        *err = "number 的 min..max 之间没有整数";
        return false;
      }
      std::uniform_int_distribution<long long> d(lo, hi);
      *out = std::to_string(d(rng));
    }
    return true;
  }
  if (g == "decimal") {
    std::uniform_real_distribution<double> d(o.min, o.max);
    *out = format_decimal(d(rng), o.decimals > 0 ? o.decimals : 2);
    return true;
  }
  if (g == "string") {
    const std::string cs = o.charset.empty() ? "alnum" : o.charset;
    std::string pool;
    if (cs == "alpha") pool = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    else if (cs == "alnum") pool = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    else if (cs == "digits") pool = "0123456789";
    else if (cs == "hex") pool = "0123456789abcdef";
    else if (cs == "lower") pool = "abcdefghijklmnopqrstuvwxyz";
    else pool = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.";
    *out = rand_chars(rng, rt.string_len, pool);
    return true;
  }
  if (g == "uuid") {
    const std::string hex = "0123456789abcdef";
    std::uniform_int_distribution<size_t> d(0, hex.size() - 1);
    std::string h;
    for (int i = 0; i < 32; ++i) h.push_back(hex[d(rng)]);
    // 固定版本 4 / variant 位置
    h[12] = '4';
    h[16] = "89ab"[d(rng) % 4];
    *out = h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) +
           "-" + h.substr(16, 4) + "-" + h.substr(20, 12);
    return true;
  }
  if (g == "first_name") {
    *out = pick(to_vec(kFirstNames, sizeof(kFirstNames) / sizeof(*kFirstNames)), rng);
    return true;
  }
  if (g == "last_name") {
    *out = pick(to_vec(kLastNames, sizeof(kLastNames) / sizeof(*kLastNames)), rng);
    return true;
  }
  if (g == "name" || g == "full_name") {
    const std::string f = pick(to_vec(kFirstNames, sizeof(kFirstNames) / sizeof(*kFirstNames)), rng);
    const std::string l = pick(to_vec(kLastNames, sizeof(kLastNames) / sizeof(*kLastNames)), rng);
    *out = f + " " + l;
    return true;
  }
  if (g == "email") {
    const std::string f = lower_ascii(pick(
        to_vec(kFirstNames, sizeof(kFirstNames) / sizeof(*kFirstNames)), rng));
    const std::string l = lower_ascii(pick(
        to_vec(kLastNames, sizeof(kLastNames) / sizeof(*kLastNames)), rng));
    std::uniform_int_distribution<int> dd(1, 999);
    *out = f + "." + l + std::to_string(dd(rng)) + "@" +
           pick(to_vec(kDomains, sizeof(kDomains) / sizeof(*kDomains)), rng);
    return true;
  }
  if (g == "phone") {
    std::uniform_int_distribution<int> d1(100, 999);
    std::uniform_int_distribution<int> d2(1000, 9999);
    *out = "(555) " + std::to_string(d1(rng)) + "-" + std::to_string(d2(rng));
    return true;
  }
  if (g == "city") {
    *out = pick(to_vec(kCities, sizeof(kCities) / sizeof(*kCities)), rng);
    return true;
  }
  if (g == "country") {
    *out = pick(to_vec(kCountries, sizeof(kCountries) / sizeof(*kCountries)), rng);
    return true;
  }
  if (g == "company") {
    *out = pick(to_vec(kCompanies, sizeof(kCompanies) / sizeof(*kCompanies)), rng);
    return true;
  }
  if (g == "date") {
    std::uniform_int_distribution<int64_t> d(rt.start_epoch, rt.end_epoch);
    *out = format_datetime(d(rng), "%Y-%m-%d");
    return true;
  }
  if (g == "time") {
    std::uniform_int_distribution<int> hh(0, 23), mm(0, 59), ss(0, 59);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hh(rng), mm(rng), ss(rng));
    *out = buf;
    return true;
  }
  if (g == "datetime") {
    std::uniform_int_distribution<int64_t> d(rt.start_epoch, rt.end_epoch);
    *out = format_datetime(d(rng), "%Y-%m-%d %H:%M:%S");
    return true;
  }
  if (g == "boolean") {
    std::uniform_int_distribution<int> d(0, 1);
    const int b = d(rng);
    if (o.style == "bool") *out = b ? "true" : "false";
    else *out = b ? "1" : "0";
    return true;
  }
  if (g == "enum") {
    *out = o.values[std::uniform_int_distribution<size_t>(0, o.values.size() - 1)(rng)];
    return true;
  }
  if (g == "ip") {
    std::uniform_int_distribution<int> d(1, 254);
    *out = std::to_string(d(rng)) + "." + std::to_string(d(rng)) + "." +
           std::to_string(d(rng)) + "." + std::to_string(d(rng));
    return true;
  }
  if (g == "mac") {
    const std::string hex = "0123456789ABCDEF";
    std::uniform_int_distribution<size_t> d(0, 15);
    std::string out2;
    for (int i = 0; i < 6; ++i) {
      if (i) out2.push_back(':');
      out2.push_back(hex[d(rng)]);
      out2.push_back(hex[d(rng)]);
    }
    *out = out2;
    return true;
  }
  if (g == "credit_card") {
    // Visa 16 位：4 + 14 位随机 + Luhn 校验位
    std::mt19937_64& r = rng;
    std::uniform_int_distribution<int> d(0, 9);
    std::string digits = "4";
    for (int i = 0; i < 14; ++i) digits.push_back(static_cast<char>('0' + d(r)));
    int sum = 0;
    for (int i = 0; i < 15; ++i) {
      int v = digits[14 - i] - '0';
      if (i % 2 == 0) {
        v *= 2;
        if (v > 9) v -= 9;
      }
      sum += v;
    }
    const int check = (10 - (sum % 10)) % 10;
    digits.push_back(static_cast<char>('0' + check));
    *out = digits;
    return true;
  }
  if (g == "constant") {
    *out = o.value;
    return true;
  }
  *err = "内部错误：未处理的生成器 " + g;
  return false;
}

}  // namespace

GenResult generate_rows(DbKind kind, DbSession& sess, MetadataProvider& meta,
                        const GenOptions& opt) {
  (void)kind;
  const auto t0 = std::chrono::steady_clock::now();
  GenResult res;
  res.schema = opt.schema;
  res.table = opt.table;
  res.dry_run = opt.dry_run;
  res.rows_requested = opt.rows;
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

  if (opt.schema.empty() || opt.table.empty()) {
    return fail("bad_request", "缺少 schema 或 table");
  }
  if (opt.rows == 0 || opt.rows > 100000) {
    return fail("bad_request", "rows 必须在 1..100000 之间");
  }
  if (opt.batch_size == 0 || opt.batch_size > 5000) {
    return fail("bad_request", "batch_size 必须在 1..5000 之间");
  }
  if (opt.sample_limit > 100) {
    return fail("bad_request", "sample_limit 必须在 0..100 之间");
  }

  std::vector<ColumnInfo> cols;
  std::string err;
  if (!meta.list_columns(opt.schema, opt.table, &cols, &err)) {
    return fail("failed", "读取列信息失败: " + err);
  }
  if (cols.empty()) {
    return fail("bad_request", "表没有列: " + opt.table);
  }

  // 选择目标列：指定则按指定顺序校验，省略则全部列（按 ordinal）
  std::vector<ColumnInfo> target_cols;
  if (opt.columns.empty()) {
    target_cols = cols;
    std::sort(target_cols.begin(), target_cols.end(),
              [](const ColumnInfo& a, const ColumnInfo& b) {
                return a.ordinal < b.ordinal;
              });
  } else {
    std::set<std::string> seen;
    for (const auto& oc : opt.columns) {
      if (oc.name.empty()) return fail("bad_request", "columns 里有空的列名");
      if (!seen.insert(oc.name).second) {
        return fail("bad_request", "columns 里有重复列名: " + oc.name);
      }
      const ColumnInfo* found = nullptr;
      for (const auto& c : cols) {
        if (c.name == oc.name) { found = &c; break; }
      }
      if (!found) return fail("bad_request", "列不存在: " + oc.name);
      target_cols.push_back(*found);
    }
  }

  // 逐列解析生成器并校验
  std::vector<GenRuntime> rts(opt.columns.empty() ? cols.size()
                                                  : opt.columns.size());
  for (size_t i = 0; i < target_cols.size(); ++i) {
    if (!opt.columns.empty()) rts[i].opt = opt.columns[i];
    rts[i].opt.name = target_cols[i].name;
    if (rts[i].opt.null_percent > 0 && target_cols[i].column_key == "PRI") {
      return fail("bad_request",
                  "主键列 " + target_cols[i].name + " 不能设置 null_percent");
    }
    std::string verr;
    if (!validate_gen(&rts[i], target_cols[i], &verr)) {
      return fail("bad_request", "列 " + target_cols[i].name + ": " + verr);
    }
    res.column_names.push_back(target_cols[i].name);
  }
  res.columns = res.column_names.size();

  uint64_t seed = opt.seed;
  if (seed == 0) {
    std::random_device rd;
    seed = (static_cast<uint64_t>(rd()) << 32) ^
           static_cast<uint64_t>(
               std::chrono::high_resolution_clock::now().time_since_epoch().count());
  }
  std::mt19937_64 rng(seed);

  auto gen_cell = [&](size_t ci, uint64_t row_index, GenCell* out) -> bool {
    GenRuntime& rt = rts[ci];
    if (rt.opt.null_percent > 0) {
      std::uniform_real_distribution<double> d(0.0, 100.0);
      if (d(rng) < rt.opt.null_percent) {
        out->is_null = true;
        out->value.clear();
        return true;
      }
    }
    for (int attempt = 0; attempt < 10000; ++attempt) {
      std::string v;
      std::string gerr;
      if (!generate_value(rt, row_index, rng, &v, &gerr)) return false;
      if (!rt.opt.case_convert.empty()) v = apply_case(v, rt.opt.case_convert);
      if (!rt.opt.unique) {
        out->is_null = false;
        out->value = std::move(v);
        return true;
      }
      if (rt.used.insert(v).second) {
        out->is_null = false;
        out->value = std::move(v);
        return true;
      }
    }
    return false;
  };

  const uint64_t gen_rows_n =
      opt.dry_run ? std::min<uint64_t>(opt.rows, opt.sample_limit) : opt.rows;
  std::string insert_sql;
  {
    std::ostringstream o;
    o << "INSERT INTO " << meta.quote_ident(opt.schema) << "."
      << meta.quote_ident(opt.table) << " (";
    for (size_t i = 0; i < res.column_names.size(); ++i) {
      if (i) o << ", ";
      o << meta.quote_ident(res.column_names[i]);
    }
    o << ") VALUES (";
    for (size_t i = 0; i < res.column_names.size(); ++i) {
      if (i) o << ", ";
      o << meta.placeholder(i + 1);
    }
    o << ")";
    insert_sql = o.str();
  }

  if (opt.dry_run) {
    for (uint64_t r = 0; r < gen_rows_n; ++r) {
      std::vector<GenCell> row(res.column_names.size());
      for (size_t ci = 0; ci < res.column_names.size(); ++ci) {
        std::string cell_err;
        if (!gen_cell(ci, r, &row[ci])) {
          return fail("bad_request",
                      "列 " + res.column_names[ci] + " 第 " +
                          std::to_string(r + 1) + " 行无法生成唯一值或参数无效");
        }
      }
      res.sample.push_back(std::move(row));
    }
    res.ok = true;
    finish_elapsed();
    return res;
  }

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
  auto rollback_if_tx = [&]() {
    if (use_tx) {
      std::string rerr;
      sess.rollback(&rerr);
    }
  };

  if (opt.truncate) {
    ResultSet del = sess.query("DELETE FROM " + meta.quote_ident(opt.schema) +
                               "." + meta.quote_ident(opt.table));
    if (!del.ok) {
      rollback_if_tx();
      return fail("failed", "清空表失败: " + del.error);
    }
  }

  uint64_t inserted = 0;
  const size_t ncols = res.column_names.size();
  const size_t batch = opt.batch_size;
  std::string row_err;
  for (uint64_t base = 0; base < opt.rows && row_err.empty(); base += batch) {
    const size_t n = static_cast<size_t>(
        std::min<uint64_t>(batch, opt.rows - base));
    std::vector<std::vector<DbSession::BatchValue>> params;
    params.reserve(n);
    for (size_t k = 0; k < n; ++k) {
      std::vector<DbSession::BatchValue> row;
      row.reserve(ncols);
      for (size_t ci = 0; ci < ncols; ++ci) {
        GenCell cell;
        if (!gen_cell(ci, base + k, &cell)) {
          rollback_if_tx();
          return fail("bad_request",
                      "列 " + res.column_names[ci] + " 第 " +
                          std::to_string(base + k + 1) +
                          " 行无法生成唯一值或参数无效");
        }
        DbSession::BatchValue bv;
        if (cell.is_null) bv.is_null = true;
        else { bv.is_null = false; bv.text = std::move(cell.value); }
        row.push_back(std::move(bv));
      }
      if (base == 0 && res.sample.size() < opt.sample_limit) {
        std::vector<GenCell> cells;
        cells.reserve(ncols);
        for (const auto& bv : row) {
          GenCell c;
          c.is_null = bv.is_null;
          c.value = bv.text;
          cells.push_back(std::move(c));
        }
        res.sample.push_back(std::move(cells));
      }
      params.push_back(std::move(row));
    }
    DbSession::BatchWriteResult wr =
        sess.execute_batch(insert_sql, params, !use_tx && !opt.continue_on_error);
    if (wr.ok) {
      inserted += n;
      continue;
    }
    if (!opt.continue_on_error) {
      rollback_if_tx();
      return fail("insert_failed",
                  "第 " + std::to_string(base + wr.failed_index + 1) +
                      " 行插入失败: " + wr.error);
    }
    // continue_on_error：atomic=false 的批在失败行前已自动提交，把前面成功
    // 的行计入；记录失败行；后面的行再逐行执行，坏的跳过、好的继续。
    const size_t fail_idx =
        wr.failed_index < params.size() ? wr.failed_index : params.size();
    inserted += fail_idx;
    if (fail_idx < params.size() && res.errors.size() < 100) {
      res.errors.push_back("第 " + std::to_string(base + fail_idx + 1) +
                           " 行插入失败: " + wr.error);
    }
    for (size_t k = fail_idx + 1; k < params.size(); ++k) {
      std::vector<std::vector<DbSession::BatchValue>> single;
      single.push_back(params[k]);
      DbSession::BatchWriteResult one =
          sess.execute_batch(insert_sql, single, false);
      if (one.ok) {
        ++inserted;
      } else if (res.errors.size() < 100) {
        res.errors.push_back("第 " + std::to_string(base + k + 1) +
                             " 行插入失败: " + one.error);
      }
    }
  }
  if (!row_err.empty()) {
    rollback_if_tx();
    return fail("insert_failed", row_err);
  }
  if (use_tx) {
    std::string cerr;
    TxStatus cs = sess.commit(&cerr);
    if (cs != TxStatus::Ok) {
      rollback_if_tx();
      return fail("commit_failed",
                  "提交事务失败: " +
                      (cerr.empty() ? std::string("后端不支持事务") : cerr));
    }
  }
  res.ok = true;
  res.rows_inserted = inserted;
  finish_elapsed();
  return res;
}

}  // namespace uvcat
