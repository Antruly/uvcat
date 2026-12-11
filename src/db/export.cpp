#include "uvcat/db/export.h"
#include <sstream>

namespace uvcat {

namespace {

std::string csv_cell(const std::string& v, char delim) {
  if (v == "\\N") return std::string();          // NULL 输出为空
  bool need_quote = false;
  for (char c : v) {
    if (c == delim || c == '"' || c == '\n' || c == '\r') { need_quote = true; break; }
  }
  if (!need_quote) return v;
  std::string out = "\"";
  for (char c : v) {
    if (c == '"') out += "\"\"";
    else out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::string json_escape_str(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string sql_quote_val(const std::string& v) {
  std::string out = "'";
  for (unsigned char c : v) {
    switch (c) {
      case '\'': out += "''"; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      default: out.push_back(static_cast<char>(c));
    }
  }
  out.push_back('\'');
  return out;
}

std::string quote_ident(const std::string& id) {
  std::string out = "`";
  for (char c : id) { if (c == '`') out.push_back('`'); out.push_back(c); }
  out.push_back('`');
  return out;
}

}  // namespace

std::string ResultExporter::to_csv(const ResultSet& rs, const ExportOptions& opt) {
  std::string out;
  if (opt.csv_bom) out += "\xEF\xBB\xBF";          // UTF-8 BOM
  for (size_t i = 0; i < rs.columns.size(); ++i) {
    if (i) out.push_back(opt.csv_delimiter);
    out += csv_cell(rs.columns[i].name, opt.csv_delimiter);
  }
  out += opt.csv_newline;
  for (const auto& row : rs.rows) {
    for (size_t i = 0; i < row.size(); ++i) {
      if (i) out.push_back(opt.csv_delimiter);
      out += csv_cell(row[i], opt.csv_delimiter);
    }
    out += opt.csv_newline;
  }
  return out;
}

std::string ResultExporter::to_json(const ResultSet& rs) {
  std::ostringstream o;
  o << "[";
  for (size_t r = 0; r < rs.rows.size(); ++r) {
    if (r) o << ",";
    o << "{";
    for (size_t c = 0; c < rs.columns.size(); ++c) {
      if (c) o << ",";
      o << "\"" << json_escape_str(rs.columns[c].name) << "\":";
      const std::string& v = (c < rs.rows[r].size()) ? rs.rows[r][c] : std::string("\\N");
      if (v == "\\N") o << "null";
      else o << "\"" << json_escape_str(v) << "\"";
    }
    o << "}";
  }
  o << "]";
  return o.str();
}

std::string ResultExporter::to_sql_inserts(const ResultSet& rs,
                                           const std::string& schema,
                                           const std::string& table) {
  std::ostringstream o;
  for (const auto& row : rs.rows) {
    o << "INSERT INTO " << quote_ident(schema) << "." << quote_ident(table) << " (";
    for (size_t i = 0; i < rs.columns.size(); ++i) {
      if (i) o << ", ";
      o << quote_ident(rs.columns[i].name);
    }
    o << ") VALUES (";
    for (size_t i = 0; i < row.size(); ++i) {
      if (i) o << ", ";
      if (row[i] == "\\N") o << "NULL";
      else o << sql_quote_val(row[i]);
    }
    o << ");\n";
  }
  return o.str();
}

}  // namespace uvcat
