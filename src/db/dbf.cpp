/**
 * DBF（dBase III）编码 / 解码实现 —— 见 include/uvcat/db/dbf.h。
 */
#include "uvcat/db/dbf.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>

namespace uvcat {

namespace {

void put_le16(std::string* s, size_t off, unsigned v) {
  (*s)[off] = static_cast<char>(v & 0xff);
  (*s)[off + 1] = static_cast<char>((v >> 8) & 0xff);
}
void put_le32(std::string* s, size_t off, unsigned v) {
  (*s)[off] = static_cast<char>(v & 0xff);
  (*s)[off + 1] = static_cast<char>((v >> 8) & 0xff);
  (*s)[off + 2] = static_cast<char>((v >> 16) & 0xff);
  (*s)[off + 3] = static_cast<char>((v >> 24) & 0xff);
}
unsigned get_le16(const std::string& s, size_t off) {
  return static_cast<unsigned char>(s[off]) |
         (static_cast<unsigned char>(s[off + 1]) << 8);
}
unsigned get_le32(const std::string& s, size_t off) {
  return static_cast<unsigned>(static_cast<unsigned char>(s[off])) |
         (static_cast<unsigned>(static_cast<unsigned char>(s[off + 1])) << 8) |
         (static_cast<unsigned>(static_cast<unsigned char>(s[off + 2])) << 16) |
         (static_cast<unsigned>(static_cast<unsigned char>(s[off + 3])) << 24);
}

std::string dbf_field_name(const std::string& raw) {
  std::string out;
  for (unsigned char c : raw) {
    if (std::isalnum(c) || c == '_') out.push_back(static_cast<char>(c));
    else out.push_back('_');
  }
  if (out.size() > 10) out.resize(10);
  if (out.empty()) out = "col";
  return out;
}

bool all_numeric(const std::vector<std::string>& vals, bool* has_any) {
  *has_any = false;
  for (const auto& v : vals) {
    if (v == "\\N") continue;
    *has_any = true;
    const std::string& t = v;
    if (t.empty()) return false;
    bool dot = false, digit = false;
    size_t i = 0;
    if (t[0] == '-' || t[0] == '+') i = 1;
    for (; i < t.size(); ++i) {
      if (t[i] == '.' && !dot) { dot = true; continue; }
      if (!std::isdigit(static_cast<unsigned char>(t[i]))) return false;
      digit = true;
    }
    if (!digit) return false;
  }
  return true;
}

std::string trim_right_spaces(const std::string& s) {
  size_t e = s.size();
  while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\0')) --e;
  return s.substr(0, e);
}

}  // namespace

std::string dbf_encode(const ResultSet& rs) {
  const size_t nf = rs.columns.size();
  struct FieldDef {
    std::string name;
    char type;
    unsigned length;
    unsigned decimals;
  };
  std::vector<FieldDef> fields;
  for (size_t c = 0; c < nf; ++c) {
    std::vector<std::string> vals;
    size_t maxlen = 1;
    for (const auto& row : rs.rows) {
      const std::string v = c < row.size() ? row[c] : std::string("\\N");
      if (v != "\\N") {
        vals.push_back(v);
        if (v.size() > maxlen) maxlen = v.size();
      }
    }
    bool numeric_type = false;
    const std::string t = rs.columns[c].type;
    for (const char* k : {"int", "decimal", "float", "double", "number"}) {
      if (t.find(k) != std::string::npos) { numeric_type = true; break; }
    }
    bool has_any = false;
    bool num_ok = all_numeric(vals, &has_any);
    FieldDef fd;
    fd.name = dbf_field_name(rs.columns[c].name);
    fd.decimals = 0;
    if (numeric_type && (num_ok || !has_any)) {
      fd.type = 'N';
      for (const auto& v : vals) {
        const size_t dot = v.find('.');
        if (dot != std::string::npos) {
          const unsigned d = static_cast<unsigned>(v.size() - dot - 1);
          if (d > fd.decimals) fd.decimals = d;
        }
      }
      unsigned len = static_cast<unsigned>(std::max<size_t>(1, maxlen));
      if (fd.decimals > 0 && len < fd.decimals + 2) len = fd.decimals + 2;
      if (len > 20) len = 20;
      if (fd.decimals >= len) fd.decimals = 0;
      fd.length = len;
    } else if (t.find("date") != std::string::npos && !vals.empty()) {
      bool date_ok = true;
      for (const auto& v : vals) {
        if (v.size() != 10 || v[4] != '-' || v[7] != '-' ||
            !std::isdigit(static_cast<unsigned char>(v[0])) ||
            !std::isdigit(static_cast<unsigned char>(v[1])) ||
            !std::isdigit(static_cast<unsigned char>(v[2])) ||
            !std::isdigit(static_cast<unsigned char>(v[3])) ||
            !std::isdigit(static_cast<unsigned char>(v[5])) ||
            !std::isdigit(static_cast<unsigned char>(v[6])) ||
            !std::isdigit(static_cast<unsigned char>(v[8])) ||
            !std::isdigit(static_cast<unsigned char>(v[9])))
          date_ok = false;
      }
      if (date_ok) {
        fd.type = 'D';
        fd.length = 8;
      } else {
        fd.type = 'C';
        fd.length = static_cast<unsigned>(std::min<size_t>(254, std::max<size_t>(1, maxlen)));
      }
    } else {
      fd.type = 'C';
      fd.length = static_cast<unsigned>(std::min<size_t>(254, std::max<size_t>(1, maxlen)));
    }
    fields.push_back(fd);
  }
  unsigned record_len = 1;
  for (const auto& f : fields) record_len += f.length;
  unsigned header_len = static_cast<unsigned>(32 + fields.size() * 32 + 1);
  std::string out;
  out.resize(32, '\0');
  out[0] = static_cast<char>(0x03);
  std::time_t now = std::time(nullptr);
  std::tm tm{};
  localtime_r(&now, &tm);
  out[1] = static_cast<char>(tm.tm_year);  // year since 1900
  out[2] = static_cast<char>(tm.tm_mon + 1);
  out[3] = static_cast<char>(tm.tm_mday);
  put_le32(&out, 4, static_cast<unsigned>(rs.rows.size()));
  put_le16(&out, 8, header_len);
  put_le16(&out, 10, record_len);
  for (const auto& f : fields) {
    std::string d(32, '\0');
    for (size_t i = 0; i < f.name.size() && i < 10; ++i) d[i] = f.name[i];
    d[11] = f.type;
    d[16] = static_cast<char>(f.length);
    d[17] = static_cast<char>(f.decimals);
    out += d;
  }
  out.push_back('\x0D');
  for (const auto& row : rs.rows) {
    out.push_back(' ');
    for (size_t c = 0; c < fields.size(); ++c) {
      const FieldDef& f = fields[c];
      const std::string v = c < row.size() ? row[c] : std::string("\\N");
      const bool is_null = (v == "\\N");
      if (f.type == 'N') {
        std::string val = is_null ? std::string() : v;
        if (val.size() > f.length) val.resize(f.length);
        std::string cell(f.length, ' ');
        if (val.size() < f.length)
          cell.replace(f.length - val.size(), val.size(), val);
        else
          cell = val;
        out += cell;
      } else if (f.type == 'D') {
        std::string val = is_null ? std::string() : v;
        std::string cell(8, ' ');
        if (val.size() == 10) {
          std::string d = val.substr(0, 4) + val.substr(5, 2) + val.substr(8, 2);
          if (d.size() == 8) cell = d;
        }
        out += cell;
      } else {
        std::string val = is_null ? std::string() : v;
        if (val.size() > f.length) val.resize(f.length);
        std::string cell = val;
        cell.append(f.length - val.size(), ' ');
        out += cell;
      }
    }
  }
  out.push_back('\x1A');
  return out;
}

bool dbf_decode(const std::string& bytes, DbfTable* out, std::string* err) {
  if (bytes.size() < 32) {
    if (err) *err = "DBF 文件过短";
    return false;
  }
  const unsigned rec_count = get_le32(bytes, 4);
  const unsigned header_len = get_le16(bytes, 8);
  unsigned rec_len = get_le16(bytes, 10);
  if (header_len < 33 || header_len > bytes.size()) {
    if (err) *err = "DBF 头长度非法";
    return false;
  }
  struct FieldDef {
    std::string name;
    char type = 'C';
    unsigned length = 0;
    unsigned decimals = 0;
  };
  std::vector<FieldDef> fields;
  size_t p = 32;
  while (p + 32 <= header_len) {
    if (static_cast<unsigned char>(bytes[p]) == 0x0D) break;
    FieldDef f;
    char name[12];
    for (int i = 0; i < 11; ++i) name[i] = bytes[p + i];
    name[11] = '\0';
    size_t nl = 0;
    while (nl < 11 && name[nl] != '\0' && name[nl] != ' ') ++nl;
    f.name.assign(name, nl);
    f.type = bytes[p + 11];
    f.length = static_cast<unsigned char>(bytes[p + 16]);
    f.decimals = static_cast<unsigned char>(bytes[p + 17]);
    if (f.length == 0) f.length = 1;
    fields.push_back(f);
    p += 32;
  }
  if (fields.empty()) {
    if (err) *err = "DBF 没有字段定义";
    return false;
  }
  unsigned calc_len = 1;
  for (const auto& f : fields) calc_len += f.length;
  if (rec_len != calc_len) {
    // 容错：以实际字段长度和为准（某些工具写出的 record length 含填充）
    if (rec_len < calc_len) rec_len = calc_len;
  }
  out->columns.clear();
  out->types.clear();
  out->rows.clear();
  for (const auto& f : fields) {
    out->columns.push_back(f.name);
    out->types.push_back(f.type);
  }
  size_t pos = header_len;
  for (unsigned r = 0; r < rec_count; ++r) {
    if (pos >= bytes.size()) break;
    if (static_cast<unsigned char>(bytes[pos]) == 0x1A) break;
    const char flag = bytes[pos];
    if (pos + rec_len > bytes.size()) break;
    if (flag != 0x2A) {
      std::vector<DbfValue> row;
      size_t fp = pos + 1;
      for (const auto& f : fields) {
        std::string raw = bytes.substr(fp, f.length);
        fp += f.length;
        DbfValue v;
        if (f.type == 'N') {
          std::string t = trim_right_spaces(raw);
          std::string left;
          for (char c : t) if (c != ' ' && c != '\0') left.push_back(c);
          if (left.empty() || left == "*") {
            v.is_null = true;
          } else {
            v.value = left;
          }
        } else if (f.type == 'D') {
          std::string t = trim_right_spaces(raw);
          bool digits = t.size() == 8;
          for (char c : t)
            if (!std::isdigit(static_cast<unsigned char>(c))) digits = false;
          if (!digits || t == "00000000") {
            v.is_null = true;
          } else {
            v.value = t.substr(0, 4) + "-" + t.substr(4, 2) + "-" + t.substr(6, 2);
          }
        } else if (f.type == 'L') {
          char c = raw.empty() ? '?' : static_cast<char>(std::toupper(static_cast<unsigned char>(raw[0])));
          if (c == 'T' || c == 'Y') v.value = "1";
          else if (c == 'F' || c == 'N') v.value = "0";
          else v.is_null = true;
        } else {
          std::string t = raw;
          while (!t.empty() && (t.back() == ' ' || t.back() == '\0')) t.pop_back();
          v.value = t;
        }
        row.push_back(std::move(v));
      }
      out->rows.push_back(std::move(row));
    }
    pos += rec_len;
  }
  return true;
}

}  // namespace uvcat
