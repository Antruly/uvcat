/**
 * 二进制单元格实现 —— 见 include/uvcat/db/binary_cell.h。
 */
#include "uvcat/db/binary_cell.h"

#include <cctype>
#include <sstream>

#include "uvcat/db/row_editor.h"

namespace uvcat {

namespace {

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

}  // namespace

std::string base64_encode(const std::string& bytes) {
  static const char* tab =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i < bytes.size()) {
    const unsigned char a =
        i < bytes.size() ? static_cast<unsigned char>(bytes[i]) : 0;
    const unsigned char b =
        i + 1 < bytes.size() ? static_cast<unsigned char>(bytes[i + 1]) : 0;
    const unsigned char c =
        i + 2 < bytes.size() ? static_cast<unsigned char>(bytes[i + 2]) : 0;
    out.push_back(tab[a >> 2]);
    out.push_back(tab[((a & 0x03) << 4) | (b >> 4)]);
    out.push_back(i + 1 < bytes.size()
                      ? tab[((b & 0x0f) << 2) | (c >> 6)]
                      : '=');
    out.push_back(i + 2 < bytes.size() ? tab[c & 0x3f] : '=');
    i += 3;
  }
  return out;
}

bool base64_decode(const std::string& text, std::string* out, std::string* err) {
  auto fail = [err](const std::string& msg) {
    if (err) *err = msg;
    return false;
  };
  out->clear();
  const size_t n = text.size();
  if (n % 4 != 0) return fail("base64 长度必须是 4 的倍数");
  int val = 0, bits = 0;
  bool padding = false;
  for (size_t i = 0; i < n; ++i) {
    const unsigned char ch = static_cast<unsigned char>(text[i]);
    if (ch == '=') {
      padding = true;
      continue;
    }
    if (padding) return fail("base64 填充符之后还有字符");
    int d = -1;
    if (ch >= 'A' && ch <= 'Z') d = ch - 'A';
    else if (ch >= 'a' && ch <= 'z') d = ch - 'a' + 26;
    else if (ch >= '0' && ch <= '9') d = ch - '0' + 52;
    else if (ch == '+') d = 62;
    else if (ch == '/') d = 63;
    else if (ch == '\r' || ch == '\n' || ch == ' ' || ch == '\t') continue;
    else return fail("base64 含非法字符");
    val = (val << 6) | d;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out->push_back(static_cast<char>((val >> bits) & 0xff));
      val &= (1 << bits) - 1;
    }
  }
  if (bits == 6) return fail("base64 尾部长度非法");
  return true;
}

std::string hex_encode(const std::string& bytes) {
  static const char* tab = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (unsigned char c : bytes) {
    out.push_back(tab[c >> 4]);
    out.push_back(tab[c & 0x0f]);
  }
  return out;
}

bool sql_binary_literal(DbKind kind, const std::string& bytes,
                        std::string* out, std::string* err) {
  const std::string hx = hex_encode(bytes);
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
    case DbKind::SQLite:
      *out = "X'" + hx + "'";
      return true;
    case DbKind::PostgreSQL:
      *out = "decode('" + hx + "','hex')";
      return true;
    case DbKind::SQLServer:
      *out = "CONVERT(VARBINARY(MAX), '" + hx + "', 2)";
      return true;
    case DbKind::Oracle:
      if (bytes.size() > 2000) {
        if (err) *err = "Oracle HEXTORAW 字面量上限 2000 字节";
        return false;
      }
      *out = "HEXTORAW('" + hx + "')";
      return true;
    default:
      if (err) *err = "该后端没有 SQL 二进制字面量";
      return false;
  }
}

BlobUpdateResult update_blob_cell(DbKind kind, DbSession& sess,
                                  MetadataProvider& meta,
                                  const BlobUpdateOptions& opt) {
  BlobUpdateResult r;
  if (opt.schema.empty() || opt.table.empty() || opt.column.empty()) {
    r.error = "缺少 schema/table/column";
    return r;
  }
  if (opt.key_columns.size() != opt.key_values.size()) {
    r.error = "key_columns 与 key_values 数量不一致";
    return r;
  }
  if (opt.key_columns.empty() && !opt.force) {
    r.error = "缺少定位键（key_columns/key_values）；确认全表该列更新请传 force=true";
    return r;
  }
  // 列名大小写不敏感匹配（Oracle 对象大写），并校验列存在
  std::vector<ColumnInfo> cols;
  std::string err;
  if (!meta.list_columns(opt.schema, opt.table, &cols, &err)) {
    r.error = "读取列信息失败: " + err;
    return r;
  }
  std::string col_name;
  for (const auto& c : cols) {
    if (c.name == opt.column) { col_name = c.name; break; }
  }
  if (col_name.empty()) {
    const std::string want = lower_ascii(opt.column);
    for (const auto& c : cols) {
      if (lower_ascii(c.name) == want) { col_name = c.name; break; }
    }
  }
  if (col_name.empty()) {
    r.error = "列不存在: " + opt.column;
    return r;
  }
  // 定位键列同样做大小写不敏感匹配并校验存在（Oracle 对象名大写）。
  std::vector<std::string> key_cols;
  for (const auto& kc : opt.key_columns) {
    std::string actual;
    for (const auto& c : cols) {
      if (c.name == kc) { actual = c.name; break; }
    }
    if (actual.empty()) {
      const std::string want = lower_ascii(kc);
      for (const auto& c : cols) {
        if (lower_ascii(c.name) == want) { actual = c.name; break; }
      }
    }
    if (actual.empty()) {
      r.error = "定位列不存在: " + kc;
      return r;
    }
    key_cols.push_back(actual);
  }
  std::string value_expr;
  if (opt.is_null) {
    value_expr = "NULL";
  } else {
    if (!sql_binary_literal(kind, opt.bytes, &value_expr, &err)) {
      r.error = err;
      return r;
    }
  }
  std::vector<std::string> params;
  std::ostringstream where;
  for (size_t i = 0; i < key_cols.size(); ++i) {
    if (i) where << " AND ";
    where << meta.quote_ident(key_cols[i]) << " = "
          << meta.placeholder(i + 1);
    params.push_back(opt.key_values[i]);
  }
  std::ostringstream sql;
  sql << "UPDATE " << meta.table_ref(opt.schema, opt.table)
      << " SET " << meta.quote_ident(col_name)
      << " = " << value_expr;
  if (!opt.key_columns.empty()) sql << " WHERE " << where.str();
  // SQLite 与 PG / SQL Server / Oracle 一样不支持 UPDATE ... LIMIT；
  // WHERE 已按定位键唯一确定一行，由下面的 affected>1 检查兜底。
  const bool limit_ok = kind == DbKind::MySQL || kind == DbKind::MariaDB;
  if (limit_ok && !opt.key_columns.empty()) sql << " LIMIT 1";
  r.sql = sql.str();
  if (opt.preview) {
    r.ok = true;
    r.affected = 0;
    return r;
  }
  ResultSet rs = sess.query(r.sql, params);
  if (!rs.ok) {
    r.error = rs.error;
    return r;
  }
  r.ok = true;
  r.affected = rs.affected_rows;
  if (!opt.key_columns.empty() && r.affected > 1) {
    r.ok = false;
    r.error = "更新影响了多行（应为 1），已停止但无法回滚单条语句";
    return r;
  }
  return r;
}

}  // namespace uvcat
