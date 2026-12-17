#include "uvcat/db/type_map.h"

#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

namespace uvcat {
namespace {

std::string lower_trim(std::string s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.erase(s.begin());
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.pop_back();
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string collapse_spaces(const std::string& s) {
  std::string out;
  bool prev_sp = true;
  for (char c : s) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!prev_sp) out.push_back(' ');
      prev_sp = true;
    } else {
      out.push_back(c);
      prev_sp = false;
    }
  }
  if (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::vector<long long> parse_ints(const std::string& args) {
  std::vector<long long> out;
  std::string cur;
  for (char c : args) {
    if (std::isdigit(static_cast<unsigned char>(c))) {
      cur.push_back(c);
    } else if (!cur.empty()) {
      out.push_back(std::strtoll(cur.c_str(), nullptr, 10));
      cur.clear();
    }
  }
  if (!cur.empty()) out.push_back(std::strtoll(cur.c_str(), nullptr, 10));
  return out;
}

std::string fmt_num(long long v) { return std::to_string(v); }

}  // namespace

std::string translate_column_type(DbKind dst_kind, const std::string& src_type) {
  std::string raw = lower_trim(src_type);
  if (raw.empty()) return src_type;

  // 提取括号参数（如 (10,2)）；同时剥掉 MySQL 的 unsigned/zerofill 等修饰。
  std::string args;
  {
    const size_t lp = raw.find('(');
    if (lp != std::string::npos) {
      const size_t rp = raw.find(')', lp);
      if (rp != std::string::npos)
        args = raw.substr(lp + 1, rp - lp - 1);
    }
  }
  std::string base = raw;
  const size_t lp = base.find('(');
  if (lp != std::string::npos) {
    const size_t rp = base.find(')', lp);
    if (rp != std::string::npos)
      base = base.substr(0, lp) + " " + base.substr(rp + 1);
    else
      base = base.substr(0, lp);
  }
  // 去掉 charset/collate 尾巴
  for (const char* tail : {"character set", "charset", "collate"}) {
    const size_t p = base.find(tail);
    if (p != std::string::npos) base = base.substr(0, p);
  }
  for (const char* mod : {"unsigned", "zerofill", "signed"}) {
    size_t p;
    while ((p = base.find(mod)) != std::string::npos) {
      base.replace(p, std::string(mod).size(), " ");
    }
  }
  base = collapse_spaces(base);
  // 多词类型名统一
  if (base == "character varying") base = "varchar";
  else if (base == "character") base = "char";
  else if (base == "double precision") base = "double";
  else if (base.rfind("timestamp without time zone", 0) == 0) base = "timestamp";
  else if (base.rfind("timestamp with time zone", 0) == 0) base = "timestamptz";
  else if (base == "varying character") base = "varchar";
  else if (base == "national character varying" || base == "national varchar")
    base = "nvarchar";
  else if (base == "national character" || base == "national char")
    base = "nchar";

  const std::vector<long long> nums = parse_ints(args);
  const long long p1 = nums.size() > 0 ? nums[0] : 0;
  const long long p2 = nums.size() > 1 ? nums[1] : 0;

  enum Kind {
    K_Int, K_Bigint, K_Smallint, K_Tinyint, K_Bool, K_Decimal, K_Float,
    K_Double, K_Char, K_Varchar, K_Text, K_Date, K_Datetime, K_Time,
    K_Year, K_Blob, K_Json, K_Enum, K_Uuid, K_Unknown
  };
  Kind k = K_Unknown;
  if (base == "bigint" || base == "int8" || base == "bigserial") k = K_Bigint;
  else if (base == "int" || base == "integer" || base == "int4" ||
           base == "mediumint" || base == "serial") k = K_Int;
  else if (base == "smallint" || base == "int2" || base == "smallserial")
    k = K_Smallint;
  else if (base == "tinyint") k = K_Tinyint;
  else if (base == "bool" || base == "boolean" || base == "bit") k = K_Bool;
  else if (base == "decimal" || base == "numeric" || base == "number" ||
           base == "money" || base == "smallmoney") k = K_Decimal;
  else if (base == "float" || base == "real" || base == "float4" ||
           base == "binary_float") k = K_Float;
  else if (base == "double" || base == "float8" || base == "binary_double")
    k = K_Double;
  else if (base == "char" || base == "nchar") k = K_Char;
  else if (base == "varchar" || base == "nvarchar" || base == "varchar2" ||
           base == "nvarchar2" || base == "string") k = K_Varchar;
  else if (base == "text" || base == "tinytext" || base == "mediumtext" ||
           base == "longtext" || base == "clob" || base == "nclob" ||
           base == "ntext")
    k = K_Text;
  else if (base == "date") k = K_Date;
  else if (base == "datetime" || base == "timestamp" || base == "datetime2" ||
           base == "smalldatetime" || base == "timestamptz")
    k = K_Datetime;
  else if (base == "time") k = K_Time;
  else if (base == "year") k = K_Year;
  else if (base == "blob" || base == "tinyblob" || base == "mediumblob" ||
           base == "longblob" || base == "bytea" || base == "binary" ||
           base == "varbinary" || base == "image")
    k = K_Blob;
  else if (base == "json" || base == "jsonb") k = K_Json;
  else if (base == "enum" || base == "set") k = K_Enum;
  else if (base == "uuid" || base == "uniqueidentifier") k = K_Uuid;
  const bool max_len = args.find("max") != std::string::npos;

  auto dec_args = [&]() {
    if (p1 > 0) return "(" + fmt_num(p1) + "," + fmt_num(p2) + ")";
    return std::string();
  };

  if (dst_kind == DbKind::SQLite) {
    switch (k) {
      case K_Int: case K_Bigint: case K_Smallint: case K_Tinyint:
      case K_Bool: case K_Year: return "INTEGER";
      case K_Decimal: case K_Float: case K_Double: return "REAL";
      case K_Blob: return "BLOB";
      case K_Unknown: return src_type;
      default: return "TEXT";
    }
  }

  bool mssql = false, oracle = false, mysql = false;
  if (dst_kind == DbKind::PostgreSQL) {
    switch (k) {
      case K_Int: return "integer";
      case K_Bigint: return "bigint";
      case K_Smallint: case K_Tinyint: case K_Year: return "smallint";
      case K_Bool: return "boolean";
      case K_Decimal: return "numeric" + dec_args();
      case K_Float: return "real";
      case K_Double: return "double precision";
      case K_Char: return p1 > 0 ? "char(" + fmt_num(p1) + ")" : "char(1)";
      case K_Varchar:
        if (max_len || p1 <= 0) return "text";
        return "varchar(" + fmt_num(p1) + ")";
      case K_Text: return "text";
      case K_Date: return "date";
      case K_Datetime: return "timestamp without time zone";
      case K_Time: return "time without time zone";
      case K_Blob: return "bytea";
      case K_Json: return "jsonb";
      case K_Enum: return "text";
      case K_Uuid: return "uuid";
      default: return src_type;
    }
  }
  if (dst_kind == DbKind::SQLServer) {
    mssql = true;
    (void)mssql;
    switch (k) {
      case K_Int: return "int";
      case K_Bigint: return "bigint";
      case K_Smallint: case K_Tinyint: case K_Year: return "smallint";
      case K_Bool: return "bit";
      case K_Decimal:
        if (p1 <= 0) return "decimal(18,2)";
        return "decimal(" + fmt_num(p1) + "," + fmt_num(p2) + ")";
      case K_Float: return "real";
      case K_Double: return "float";
      case K_Char:
        if (p1 > 4000) return "nvarchar(max)";
        return "nchar(" + fmt_num(p1 > 0 ? p1 : 1) + ")";
      case K_Varchar:
        if (max_len || p1 > 4000) return "nvarchar(max)";
        return "nvarchar(" + fmt_num(p1 > 0 ? p1 : 255) + ")";
      case K_Text: return "nvarchar(max)";
      case K_Date: return "date";
      case K_Datetime: return "datetime2";
      case K_Time: return "time";
      case K_Blob: return "varbinary(max)";
      case K_Json: return "nvarchar(max)";
      case K_Enum: return "nvarchar(255)";
      case K_Uuid: return "uniqueidentifier";
      default: return src_type;
    }
  }
  if (dst_kind == DbKind::Oracle) {
    oracle = true;
    (void)oracle;
    switch (k) {
      case K_Int: return "NUMBER(10)";
      case K_Bigint: return "NUMBER(19)";
      case K_Smallint: return "NUMBER(5)";
      case K_Tinyint: case K_Bool: return "NUMBER(3)";
      case K_Year: return "NUMBER(4)";
      case K_Decimal:
        if (p1 <= 0) return "NUMBER";
        if (p1 > 38) return "NUMBER(38," + fmt_num(p2) + ")";
        return "NUMBER(" + fmt_num(p1) + "," + fmt_num(p2) + ")";
      case K_Float: return "BINARY_FLOAT";
      case K_Double: return "BINARY_DOUBLE";
      case K_Char:
        return p1 > 0 && p1 <= 4000 ? "CHAR(" + fmt_num(p1) + ")" : "CLOB";
      case K_Varchar:
        if (max_len || p1 > 4000) return "CLOB";
        return "VARCHAR2(" + fmt_num(p1 > 0 ? p1 : 255) + ")";
      case K_Text: return "CLOB";
      case K_Date: return "DATE";
      case K_Datetime: return "TIMESTAMP";
      case K_Time: return "VARCHAR2(32)";
      case K_Blob: return "BLOB";
      case K_Json: return "CLOB";
      case K_Enum: return "VARCHAR2(255)";
      case K_Uuid: return "VARCHAR2(36)";
      default: return src_type;
    }
  }
  // MySQL / MariaDB
  mysql = true;
  (void)mysql;
  switch (k) {
    case K_Int: return "int";
    case K_Bigint: return "bigint";
    case K_Smallint: return "smallint";
    case K_Tinyint: return "tinyint";
    case K_Bool: return "tinyint(1)";
    case K_Decimal:
      if (p1 <= 0) return "decimal(18,2)";
      return "decimal(" + fmt_num(p1) + "," + fmt_num(p2) + ")";
    case K_Float: return "float";
    case K_Double: return "double";
    case K_Char: return p1 > 0 ? "char(" + fmt_num(p1) + ")" : "char(1)";
    case K_Varchar:
      if (max_len) return "longtext";
      return "varchar(" + fmt_num(p1 > 0 ? p1 : 255) + ")";
    case K_Text: return "longtext";
    case K_Date: return "date";
    case K_Datetime: return "datetime";
    case K_Time: return "time";
    case K_Year: return "year";
    case K_Blob: return "longblob";
    case K_Json: return "json";
    case K_Enum: return "varchar(255)";
    case K_Uuid: return "char(36)";
    default: return src_type;
  }
}

std::string translate_column_type_for_backend(const std::string& dst_backend,
                                              const std::string& src_type) {
  return translate_column_type(dbkind_from_backend(dst_backend), src_type);
}

std::string normalize_date_text(const std::string& in) {
  std::string v;
  for (char c : in) {
    if (!std::isspace(static_cast<unsigned char>(c))) v.push_back(c);
    else if (!v.empty()) v.push_back(' ');
  }
  while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
  for (char& c : v) if (c == 'T') c = ' ';
  if (v.size() >= 10) return v.substr(0, 10);
  return v;
}

std::string normalize_datetime_text(const std::string& in) {
  std::string v = normalize_date_text(in) == in ? in : in;
  // trim + T -> space
  while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.erase(v.begin());
  while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
  for (char& c : v) if (c == 'T') c = ' ';
  const size_t sp = v.find(' ');
  std::string date = sp == std::string::npos ? v : v.substr(0, sp);
  std::string rest = sp == std::string::npos ? std::string() : v.substr(sp + 1);
  const size_t p = rest.find_first_of("+-Z");
  if (p != std::string::npos && p > 0) rest = rest.substr(0, p);
  std::string frac;
  const size_t dot = rest.find('.');
  if (dot != std::string::npos) {
    frac = rest.substr(dot + 1);
    rest = rest.substr(0, dot);
  }
  if (rest.empty()) rest = "00:00:00";
  int colons = 0;
  for (char c : rest) if (c == ':') ++colons;
  if (colons == 0) rest += ":00:00";
  else if (colons == 1) rest += ":00";
  if (frac.size() > 9) frac = frac.substr(0, 9);
  while (frac.size() < 6) frac.push_back('0');
  return date + " " + rest + "." + frac;
}

DbKind dbkind_from_backend(const std::string& backend) {
  if (backend == "postgres" || backend == "postgresql") return DbKind::PostgreSQL;
  if (backend == "sqlserver" || backend == "mssql") return DbKind::SQLServer;
  if (backend == "oracle") return DbKind::Oracle;
  if (backend == "sqlite") return DbKind::SQLite;
  if (backend == "mariadb") return DbKind::MariaDB;
  if (backend == "redis") return DbKind::Redis;
  if (backend == "mongodb" || backend == "mongo") return DbKind::MongoDB;
  if (backend == "snowflake") return DbKind::Snowflake;
  return DbKind::MySQL;
}

}  // namespace uvcat
