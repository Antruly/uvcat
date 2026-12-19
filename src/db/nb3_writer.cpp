/**
 * `.uvb` 写入实现。
 *
 * `.uvb` 与 `.nb3` 同构：归档结构完全一致（可被按 `.nb3` 解析的同类工具读取）。
 * 文件名保留 `nb3` 是内部实现名；对外可见文案一律用 `uvb`。
 *
 * 结构见 docs/uvb-format.md。tar + gzip + JSON，与读取器对称。
 */
#include "uvcat/db/nb3_writer.h"
#include "uvcat/db/nb3.h"

#include <zlib.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <algorithm>
#include <random>
#include <sstream>

namespace uvcat {

namespace {

// ---------- SHA1 ----------
std::string sha1_of(const std::string& data) {
  uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  auto rol = [](uint32_t v, int b) { return (v << b) | (v >> (32 - b)); };
  const uint64_t bits = static_cast<uint64_t>(data.size()) * 8;

  std::string msg = data;
  msg.push_back(static_cast<char>(0x80));
  while (msg.size() % 64 != 56) msg.push_back('\0');
  for (int i = 7; i >= 0; --i)
    msg.push_back(static_cast<char>((bits >> (i * 8)) & 0xFF));

  for (size_t off = 0; off < msg.size(); off += 64) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
      const unsigned char* p = reinterpret_cast<const unsigned char*>(msg.data() + off + i*4);
      w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
             (uint32_t)p[2] << 8 | p[3];
    }
    for (int i = 16; i < 80; ++i) w[i] = rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a=h[0], b=h[1], c=h[2], d=h[3], e=h[4];
    for (int i = 0; i < 80; ++i) {
      uint32_t f, k;
      if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999; }
      else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1; }
      else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
      else             { f = b ^ c ^ d;                   k = 0xCA62C1D6; }
      uint32_t t = rol(a,5) + f + e + k + w[i];
      e = d; d = c; c = rol(b,30); b = a; a = t;
    }
    h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e;
  }
  char out[41];
  for (int i = 0; i < 5; ++i) std::snprintf(out + i*8, 9, "%08X", h[i]);
  return std::string(out, 40);
}

// ---------- gzip ----------
std::string gzip_compress(const std::string& in) {
  z_stream zs{};
  // 与 参考实现 样本一致的 gzip 头（无文件名），level 6
  if (deflateInit2(&zs, 6, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
    return {};
  std::string out;
  char buf[16384];
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
  zs.avail_in = static_cast<uInt>(in.size());
  int rc;
  do {
    zs.next_out = reinterpret_cast<Bytef*>(buf);
    zs.avail_out = sizeof buf;
    rc = deflate(&zs, Z_FINISH);
    out.append(buf, sizeof buf - zs.avail_out);
  } while (rc == Z_OK);
  deflateEnd(&zs);
  return out;
}

// ---------- tar ----------
void tar_write_octal(char* field, size_t width, uint64_t value) {
  // 格式：前导 0 的八进制，最后补 '\0'
  std::snprintf(field, width, "%0*lo", static_cast<int>(width - 1), value);
  field[width - 1] = '\0';
}

void tar_header(std::string* out, const std::string& name, uint64_t size) {
  char h[512] = {};
  std::strncpy(h, name.c_str(), 99);
  tar_write_octal(h + 100, 8, 0644);       // mode
  tar_write_octal(h + 108, 8, 0);          // uid
  tar_write_octal(h + 116, 8, 0);          // gid
  tar_write_octal(h + 124, 12, size);      // size
  tar_write_octal(h + 136, 12, 0);         // mtime（样本里是 0）
  std::memset(h + 148, ' ', 8);            // checksum 先填空格
  h[156] = '0';                            // typeflag = 普通文件
  std::memcpy(h + 257, "ustar", 5);        // magic
  std::memcpy(h + 263, "00", 2);           // version

  unsigned sum = 0;
  for (int i = 0; i < 512; ++i) sum += static_cast<unsigned char>(h[i]);
  std::snprintf(h + 148, 8, "%06o", sum);  // 校验和
  h[154] = '\0';

  out->append(h, 512);
}

void tar_add(std::string* out, const std::string& name, const std::string& data) {
  tar_header(out, name, data.size());
  out->append(data);
  const size_t pad = (512 - (data.size() % 512)) % 512;
  out->append(pad, '\0');
}

void tar_finish(std::string* out) {
  out->append(1024, '\0');   // 两个全零块
}

// ---------- uuid / json ----------
std::string make_uuid() {
  static std::mt19937_64 rng{std::random_device{}()};
  std::uniform_int_distribution<int> d(0, 15);
  auto hex = [&](int n) {
    std::string s;
    for (int i = 0; i < n; ++i) s += "0123456789abcdef"[d(rng)];
    return s;
  };
  std::string u = hex(8) + "-" + hex(4) + "-4" + hex(3) + "-";
  u += "89ab"[d(rng) % 4];
  u += hex(3) + "-" + hex(12);
  return u;
}

std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += static_cast<char>(c);
    }
  }
  return out;
}

/// SQL 字符串字面量转义（与 MySQL 默认一致：反斜杠转义）
std::string sql_quote(const std::string& v) {
  std::string out = "'";
  for (unsigned char c : v) {
    switch (c) {
      case '\'':  out += "\\'"; break;
      case '\\': out += "\\\\"; break;
      case '\n':  out += "\\n"; break;
      case '\r':  out += "\\r"; break;
      case '\t':  out += "\\t"; break;
      case '\0':  out += "\\0"; break;
      case '\x1a': out += "\\Z"; break;
      default:      out += static_cast<char>(c);
    }
  }
  out.push_back('\'');
  return out;
}

int64_t now_epoch() {
  return static_cast<int64_t>(std::time(nullptr));
}

}  // namespace

bool Nb3Writer::write_schema(const std::string& schema,
                             const std::string& out_path,
                             const Nb3WriteOptions& opt,
                             Nb3WriteReport* report, std::string* err) {
  report->output_path = out_path;

  // `.uvb`/`.nb3` 的 DatabaseType 必须反映真实后端，否则参考实现还原时用错方言
  auto database_type = [this]() -> const char* {
    const std::string be = sess_.backend();
    if (be == "postgres") return "PGSQL";
    if (be == "sqlite")   return "SQLITE";
    if (be == "mariadb")  return "MYSQL";     // 参考实现把 MariaDB 归为 MYSQL
    if (be == "sqlserver") return "MSSQL";
    if (be == "oracle")   return "ORACLE";
    return "MYSQL";
  };

  std::vector<TableInfo> tables;
  if (!meta_.list_tables(schema, &tables, err)) return false;
  if (!opt.tables.empty()) {
    std::vector<TableInfo> filtered;
    for (const auto& t : tables) {
      for (const auto& w : opt.tables) {
        if (t.name == w) { filtered.push_back(t); break; }
      }
    }
    tables.swap(filtered);
  }

  // 收集对象
  struct Obj {
    std::string uuid, type, name, rows, ddl;
    std::vector<std::string> fields;
    std::vector<bool> numeric;   // 该列是否为数值类型（不加引号）
    std::vector<bool> binary;    // 该列是否为二进制类型（用 X'..' 输出）
    std::vector<std::string> trigger_ddl;
    std::vector<std::string> subddl;
    std::vector<std::string> data_members;   // tar 里的成员名
    std::vector<std::string> data_checksums;
  };
  std::vector<Obj> objs;
  std::string tar;                          // 累积 tar 内容

  const std::shared_ptr<JobControl> ctl = opt.control;
  const uint64_t tables_total = static_cast<uint64_t>(tables.size());
  uint64_t rows_total = 0;
  for (size_t i = 0; i < tables.size(); ++i) {
    if (tables[i].type != "BASE TABLE" || !opt.include_data) continue;
    if (ctl && !ctl->checkpoint()) {
      report->cancelled = true;
      if (err) *err = "已取消";
      return false;
    }
    ResultSet cr = sess_.query("SELECT COUNT(*) FROM " +
                               meta_.quote_ident(schema) + "." +
                               meta_.quote_ident(tables[i].name));
    if (cr.ok && !cr.rows.empty() && !cr.rows[0].empty()) {
      long long n = std::atoll(cr.rows[0][0].c_str());
      if (n > 0) rows_total += static_cast<uint64_t>(n);
    }
  }
  uint64_t tables_done = 0;
  uint64_t rows_done = 0;
  auto emit_progress = [&](const std::string& phase, const std::string& table,
                           const std::string& msg) {
    if (!opt.on_progress) return;
    double f = 0.0;
    if (rows_total > 0)
      f = static_cast<double>(rows_done) / static_cast<double>(rows_total);
    else if (tables_total > 0)
      f = static_cast<double>(tables_done) / static_cast<double>(tables_total);
    int pc = static_cast<int>(f * 100.0);
    if (pc < 0) pc = 0;
    if (pc > 99) pc = 99;
    TaskProgress p;
    p.percent = pc;
    p.phase = phase;
    p.message = msg;
    p.current_table = table;
    p.processed_bytes = static_cast<uint64_t>(tar.size());
    p.total_bytes = 0;
    p.tables_done = tables_done;
    p.tables_total = tables_total;
    p.rows_done = rows_done;
    p.rows_total = rows_total;
    opt.on_progress(p);
  };
  if (ctl && !ctl->checkpoint()) {
    report->cancelled = true;
    if (err) *err = "已取消";
    return false;
  }
  emit_progress("preparing", "", "正在准备 UVB 备份");

  // 序列（PG 的 SERIAL 列 DDL 里引用 nextval('xxx_id_seq')，序列必须先建）
  {
    if (sess_.backend() == "postgres") {
      ResultSet sq = sess_.query(
          "SELECT sequence_name, "
          "  start_value, increment, minimum_value, maximum_value, cycle_option "
          "FROM information_schema.sequences WHERE sequence_schema = " +
          meta_.quote_literal(schema) + " ORDER BY sequence_name");
      if (sq.ok) {
        for (size_t i = 0; i < sq.rows.size(); ++i) {
          auto cellv = [&](size_t c) -> std::string {
            return (c < sq.rows[i].size() && sq.rows[i][c] != "\\N")
                       ? sq.rows[i][c] : std::string();
          };
          const std::string nm = cellv(0);
          if (nm.empty()) continue;
          Obj o;
          o.uuid = make_uuid();
          o.type = "Sequence";
          o.name = nm;
          std::ostringstream ddl;
          ddl << "CREATE SEQUENCE \"" << nm << "\" \n"
              << "INCREMENT " << (cellv(2).empty() ? "1" : cellv(2)) << "\n"
              << "MINVALUE " << (cellv(3).empty() ? "1" : cellv(3)) << "\n"
              << "MAXVALUE " << (cellv(4).empty() ? "2147483647" : cellv(4)) << "\n"
              << "START " << (cellv(1).empty() ? "1" : cellv(1)) << "\n"
              << "CACHE 1";
          o.ddl = ddl.str();
          // SubDDL：OWNED BY + setval（参考实现也这么写）
          ResultSet owe = sess_.query(
              "SELECT c.relname, a.attname FROM pg_class c "
              "JOIN pg_depend d ON d.objid = (SELECT oid FROM pg_class WHERE relname = " +
              meta_.quote_literal(nm) + " AND relkind='S') "
              "  AND d.refobjid = c.oid AND d.deptype='a' "
              "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = d.refobjsubid "
              "LIMIT 1");
          if (owe.ok && !owe.rows.empty()) {
            const std::string tbl = (owe.rows[0].size() > 0 && owe.rows[0][0] != "\\N")
                                        ? owe.rows[0][0] : "";
            const std::string col = (owe.rows[0].size() > 1 && owe.rows[0][1] != "\\N")
                                        ? owe.rows[0][1] : "";
            if (!tbl.empty() && !col.empty()) {
              o.subddl.push_back("ALTER SEQUENCE \"" + nm + "\"\nOWNED BY \"" +
                                 tbl + "\".\"" + col + "\"");
            }
          }
          // setval：当前值
          ResultSet cur = sess_.query("SELECT last_value, is_called FROM \"" +
                                      nm + "\"");
          if (cur.ok && !cur.rows.empty()) {
            const std::string lv = (cur.rows[0].size() > 0 && cur.rows[0][0] != "\\N")
                                       ? cur.rows[0][0] : "1";
            const std::string called = (cur.rows[0].size() > 1 && cur.rows[0][1] != "\\N")
                                           ? cur.rows[0][1] : "false";
            o.subddl.push_back("SELECT setval('\"" + nm + "\"', " + lv + ", " + called + ")");
          }
          objs.push_back(std::move(o));
          ++report->objects;
        }
      }
    }
  }

  for (const auto& t : tables) {
    if (ctl && !ctl->checkpoint()) {
      report->cancelled = true;
      if (err) *err = "已取消";
      return false;
    }
    const bool is_view = (t.type != "BASE TABLE");
    if (is_view && !opt.include_views) continue;

    Obj o;
    o.uuid = make_uuid();
    o.type = is_view ? "View" : "Table";
    o.name = t.name;

    std::string ddl;
    if (!meta_.show_create_table(schema, t.name, &ddl, err)) {
      report->warnings.push_back("DDL 失败 " + t.name + ": " + *err);
    }
    o.ddl = ddl;

    if (!is_view) {
      std::vector<ColumnInfo> cols;
      if (!meta_.list_columns(schema, t.name, &cols, err)) {
        report->warnings.push_back("列失败 " + t.name);
      }
      auto is_binary_type = [](const std::string& t) {
        std::string lt;
        for (char c : t) lt.push_back((char)std::tolower((unsigned char)c));
        static const char* kBin[] = {
          "binary","varbinary","tinyblob","blob","mediumblob","longblob",
          "bit","geometry","point","linestring","polygon","multipoint",
          "multilinestring","multipolygon","geometrycollection"
        };
        for (const char* b : kBin) if (lt == b) return true;
        return false;
      };
      // 大小写不敏感：SQLite 报 "INTEGER"/"REAL"，MySQL/PG 报小写
      auto is_numeric_type = [](const std::string& t) {
        std::string l;
        for (char c : t) l.push_back((char)std::tolower((unsigned char)c));
        static const char* kNum[] = {
          "tinyint","smallint","mediumint","int","integer","bigint",
          "decimal","numeric","float","double","real","bit","year"
        };
        for (const char* n : kNum) if (l == n) return true;
        // 带精度的（decimal(10,2) / numeric(12,2)）
        if (l.rfind("decimal", 0) == 0 || l.rfind("numeric", 0) == 0) return true;
        return false;
      };
      for (const auto& c : cols) {
        o.fields.push_back(c.name);
        // sqlite_sequence(name, seq)：seq 是数值，但 PRAGMA 对它返回空类型
        bool num = is_numeric_type(c.data_type);
        if (!num && t.name == "sqlite_sequence" && c.name == "seq") num = true;
        o.numeric.push_back(num);
        o.binary.push_back(is_binary_type(c.data_type));
      }
      // 触发器：参考实现把 TRIGGER DDL 放在所属表的 TriggerDDL 数组里
      std::vector<TriggerInfo> trgs;
      std::string terr;
      if (meta_.list_triggers(schema, &trgs, &terr)) {
        for (const auto& tg : trgs) {
          if (tg.table != t.name) continue;
          std::string tsql = "SHOW CREATE TRIGGER " + meta_.quote_ident(schema) +
                             "." + meta_.quote_ident(tg.name);
          ResultSet trs = sess_.query(tsql);
          std::string tddl;
          if (trs.ok && !trs.rows.empty()) {
            for (const auto& c2 : trs.rows[0])
              if (c2.find("CREATE") != std::string::npos) { tddl = c2; break; }
            if (tddl.empty() && trs.rows[0].size() >= 3) tddl = trs.rows[0][2];
          }
          if (!tddl.empty()) o.trigger_ddl.push_back(tddl + ";");
        }
      }

      // 数据：分片导出（仅结构模式跳过数据）
      size_t shard = 0;
      size_t offset = 0;
      const size_t batch = opt.rows_per_shard ? opt.rows_per_shard : 1000;
      if (opt.include_data) {
      while (true) {
        if (ctl && !ctl->checkpoint()) {
          report->cancelled = true;
          if (err) *err = "已取消";
          return false;
        }
        std::ostringstream sql;
        sql << "SELECT ";
        for (size_t i = 0; i < o.fields.size(); ++i) {
          if (i) sql << ", ";
          sql << meta_.quote_ident(o.fields[i]);
        }
        sql << " FROM " << meta_.quote_ident(schema) << "."
            << meta_.quote_ident(t.name)
            << " LIMIT " << batch << " OFFSET " << offset;
        ResultSet rs = sess_.query(sql.str());
        if (!rs.ok) { report->warnings.push_back(t.name + " 数据: " + rs.error); break; }
        if (rs.rows.empty()) break;

        // 拼 VALUES 行
        std::ostringstream vals;
        bool first_row_in_shard = true;
        size_t row_idx = 0;
        for (const auto& row : rs.rows) {
          if ((row_idx & 63) == 0 && ctl && !ctl->checkpoint()) {
            report->cancelled = true;
            if (err) *err = "已取消";
            return false;
          }
          ++row_idx;
          if (!first_row_in_shard) vals << "\x1e\n";   // 行间分隔（末行不加）
          first_row_in_shard = false;
          vals << '(';
          for (size_t i = 0; i < row.size(); ++i) {
            if (i) vals << ", ";
            if (row[i] == "\\N") { vals << "NULL"; continue; }
            std::string cell = row[i];
            if (opt.mask_value && i < o.fields.size())
              cell = opt.mask_value(t.name, o.fields[i], cell);
            const bool bin = (i < o.binary.size() && o.binary[i]);
            const bool num = (i < o.numeric.size() && o.numeric[i]);
            if (bin) {
              // 二进制：X'hex' —— MySQL 接受，参考实现还原也能直接执行
              vals << "X'";
              for (unsigned char c : cell) {
                char h2[3];
                std::snprintf(h2, sizeof h2, "%02X", c);
                vals << h2;
              }
              vals << "'";
            } else if (num && !cell.empty()) {
              vals << cell;
            } else {
              vals << sql_quote(cell);
            }
          }
          vals << ')';
          ++report->rows;
          ++rows_done;
        }
        const std::string text = vals.str();
        const std::string gz = gzip_compress(text);
        char nm[128];
        std::snprintf(nm, sizeof nm, "%s.data.%05zu.sql.gz", o.uuid.c_str(), shard);
        tar_add(&tar, nm, gz);
        o.data_members.push_back(nm);
        o.data_checksums.push_back(sha1_of(gz));
        ++shard;

        offset += rs.rows.size();
        emit_progress("backup", t.name, "正在备份表 " + t.name);
        if (rs.rows.size() < batch) break;
      }
      // 每表行数单独统计
      o.rows = std::to_string(offset);
      } else {
        o.rows = "0";
      }
    }

    objs.push_back(std::move(o));
    ++report->objects;
        // 索引：兼容格式 `.nb3` 把索引作为独立对象（Type=Index），
        // 单独的 CREATE INDEX DDL。这里收集起来，表的 DDL 里不含索引。
        std::vector<IndexInfo> idx_list;
        std::string ierr;
        if (meta_.list_indexes(schema, t.name, &idx_list, &ierr)) {
          // 按索引名分组，重建 CREATE INDEX
          std::map<std::string, std::vector<std::pair<uint32_t,std::string>>> by_idx;
          std::map<std::string, bool> uniq;
          for (const auto& x : idx_list) {
            if (x.name == "PRIMARY") continue;      // 主键在 CREATE TABLE 里
            if (x.name.rfind("sqlite_autoindex", 0) == 0) continue;  // SQLite 内部
            by_idx[x.name].push_back({x.seq, x.column});
            uniq[x.name] = x.unique;
          }
          for (auto& kv : by_idx) {
            const std::string& iname = kv.first;
            auto& icols = kv.second;
            std::sort(icols.begin(), icols.end());
            Obj ix;
            ix.uuid = make_uuid();
            ix.type = "Index";
            ix.name = iname;
            std::ostringstream d;
            const bool is_sqlite = (sess_.backend() == "sqlite");
            d << "CREATE " << (uniq[iname] ? "UNIQUE " : "") << "INDEX ";
            if (is_sqlite) d << "\"" << schema << "\".\"" << iname << "\"\nON \"" << t.name << "\" (";
            else d << "\"" << iname << "\" ON \"" << schema << "\".\"" << t.name << "\" (";
            for (size_t k = 0; k < icols.size(); ++k) {
              if (k) d << ", ";
              d << "\"" << icols[k].second << "\" ASC";
            }
            d << ")";
            ix.ddl = d.str();
            objs.push_back(std::move(ix));
            ++report->objects;
          }
        }
    ++tables_done;
    emit_progress("backup", t.name, "已备份表 " + t.name);

  }

  // 存储过程 / 函数 / 事件（参考实现作为独立对象，Type=Procedure/Function/Event）
  if (opt.include_routines) {
    std::vector<RoutineInfo> routines;
    std::string rerr;
    if (meta_.list_routines(schema, &routines, &rerr)) {
      for (const auto& r : routines) {
        Obj o;
        o.uuid = make_uuid();
        o.type = (r.type == "PROCEDURE" || r.type == "Procedure") ? "Procedure" : "Function";
        // 兼容格式 `.nb3` 的 PG 里对象名带参数签名：fn_double(x int4)
        o.name = r.name + r.signature;
        o.ddl = r.ddl;
        objs.push_back(std::move(o));
        ++report->objects;
      }
    }
    std::vector<EventInfo> events;
    if (meta_.list_events(schema, &events, &rerr)) {
      for (const auto& e : events) {
        Obj o;
        o.uuid = make_uuid();
        o.type = "Event";
        o.name = e.name;
        o.ddl = e.ddl;
        objs.push_back(std::move(o));
        ++report->objects;
      }
    }
  }

  // 写对象元数据（须在根 meta 之前，因为要算 checksum）
  std::ostringstream root_objs;
  for (size_t i = 0; i < objs.size(); ++i) {
    const auto& o = objs[i];

    std::ostringstream meta;
    meta << "{\n"
         << "  \"MetaVersion\": \"30101\",\n"
         << "  \"Name\": \"" << json_escape(o.name) << "\",\n"
         << "  \"Type\": \"" << json_escape(o.type) << "\",\n"
         << "  \"DDL\": \"" << json_escape(o.ddl) << "\",\n"
         << "  \"SubDDL\": [";
    for (size_t k = 0; k < o.subddl.size(); ++k) {
      if (k) meta << ", ";
      meta << '"' << json_escape(o.subddl[k]) << '"';
    }
    meta << "],\n"
         << "  \"AutoIncrement\": \"\",\n"
         << "  \"Fields\": [";
    for (size_t k = 0; k < o.fields.size(); ++k) {
      if (k) meta << ", ";
      meta << '"' << json_escape(o.fields[k]) << '"';
    }
    meta << "],\n  \"TriggerDDL\": [";
    for (size_t k = 0; k < o.trigger_ddl.size(); ++k) {
      if (k) meta << ", ";
      meta << '"' << json_escape(o.trigger_ddl[k]) << '"';
    }
    meta << "],\n  \"IndexDDL\": [],\n  \"Data\": [";
    for (size_t k = 0; k < o.data_members.size(); ++k) {
      if (k) meta << ", ";
      meta << "{\"Filename\": \"" << o.data_members[k] << "\", "
           << "\"Checksum\": \"" << o.data_checksums[k] << "\"}";
    }
    meta << "]\n}\n";

    const std::string gz = gzip_compress(meta.str());
    const std::string meta_name = o.uuid + ".meta.json.gz";
    tar_add(&tar, meta_name, gz);
    const std::string meta_cs = sha1_of(gz);

    if (i) root_objs << ",\n";
    root_objs << "    {\n"
              << "      \"UUID\": \"" << o.uuid << "\",\n"
              << "      \"Type\": \"" << o.type << "\",\n"
              << "      \"Name\": \"" << json_escape(o.name) << "\",\n"
              << "      \"Rows\": \"" << o.rows << "\",\n"
              << "      \"Metadata\": {\n"
              << "        \"Filename\": \"" << meta_name << "\",\n"
              << "        \"Checksum\": \"" << meta_cs << "\"\n"
              << "      }\n"
              << "    }";
  }

  std::ostringstream root;
  root << "{\n"
       << "  \"MetaVersion\": \"30101\",\n"
       << "  \"DatabaseType\": \"" << database_type() << "\",\n"
       << "  \"ServiceProvider\": \"\",\n"
       << "  \"Catalog\": \"" << json_escape(sess_.database_name()) << "\",\n"
       << "  \"Schema\": \"" << json_escape(schema) << "\",\n"
       << "  \"StartTime\": \"" << now_epoch() << "\",\n"
       << "  \"EndTime\": \"" << now_epoch() << "\",\n"
       << "  \"Encryption\": \"None\",\n"
       << "  \"Comment\": \"\",\n"
       << "  \"Objects\": [\n" << root_objs.str() << "\n  ]\n}\n";
  tar_add(&tar, "meta.json", root.str());

  tar_finish(&tar);

  if (ctl && !ctl->checkpoint()) {
    report->cancelled = true;
    if (err) *err = "已取消";
    return false;
  }
  emit_progress("backup", "", "正在写入备份文件");

  std::ofstream out(out_path, std::ios::binary);
  if (!out) { if (err) *err = "无法写入 " + out_path; return false; }
  out.write(tar.data(), static_cast<std::streamsize>(tar.size()));
  out.flush();
  if (!out.good()) {
    if (err) *err = "写入备份文件失败（磁盘满或配额不足）: " + out_path;
    out.close();
    ::unlink(out_path.c_str());
    return false;
  }
  out.close();

  report->bytes = tar.size();
  return true;
}

}  // namespace uvcat
