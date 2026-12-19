#include "uvcat/db/export.h"

#include "uvcat/db/paging.h"
#include "uvcat/db/session.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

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

std::string xml_escape_str(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&apos;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::string quote_ident(const std::string& id) {
  std::string out = "`";
  for (char c : id) { if (c == '`') out.push_back('`'); out.push_back(c); }
  out.push_back('`');
  return out;
}

std::string lower_copy(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

/// 增量导出写出器：begin 写表头/前导，write_rows 每批拼一个缓冲交给 sink，
/// finish 写尾括号/尾标签。格式规则与旧的整串版本逐字节一致。
class ExportWriter {
 public:
  ExportWriter(const std::string& format, const ExportOptions& opt,
               const std::string& schema, const std::string& table,
               const ExportWriteSink& sink,
               const std::function<std::string(size_t, const std::string&,
                                               const std::string&)>& mask_cell =
                   std::function<std::string(size_t, const std::string&,
                                             const std::string&)>())
      : format_(lower_copy(format)), opt_(opt), schema_(schema), table_(table),
        sink_(sink), mask_cell_(mask_cell), begun_(false), finished_(false),
        first_json_row_(true), bytes_(0) {}

  std::string cell_value(const std::vector<std::string>& row, size_t i) const {
    if (i >= row.size()) return std::string();
    if (row[i] == "\\N") return row[i];
    if (mask_cell_) {
      const std::string cname = i < columns_.size() ? columns_[i].name : std::string();
      return mask_cell_(i, cname, row[i]);
    }
    return row[i];
  }

  bool begin(const std::vector<ColumnMeta>& columns, std::string* err) {
    columns_ = columns;
    begun_ = true;
    std::string out;
    if (format_ == "csv" || format_ == "txt" || format_ == "tsv") {
      if (opt_.csv_bom) out += "\xEF\xBB\xBF";          // UTF-8 BOM
      for (size_t i = 0; i < columns_.size(); ++i) {
        if (i) out.push_back(opt_.csv_delimiter);
        out += csv_cell(columns_[i].name, opt_.csv_delimiter);
      }
      out += opt_.csv_newline;
    } else if (format_ == "json") {
      out += "[";
    } else if (format_ == "sql") {
      // SQL 每行一条 INSERT，没有前导。
    } else if (format_ == "xml") {
      out += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
      out += "<result>\n";
      out += "  <columns>\n";
      for (const auto& c : columns_) {
        out += "    <column name=\"";
        out += xml_escape_str(c.name);
        out += "\" />\n";
      }
      out += "  </columns>\n";
      out += "  <rows>\n";
    } else {
      if (err) *err = "不支持的导出格式: " + format_;
      return false;
    }
    return emit(out, err);
  }

  bool write_rows(const std::vector<std::vector<std::string>>& rows,
                  size_t start, size_t count, std::string* err) {
    if (!begun_) {
      if (err) *err = "导出写出器尚未初始化";
      return false;
    }
    if (start >= rows.size()) return true;
    if (count > rows.size() - start) count = rows.size() - start;
    std::string out;
    for (size_t r = 0; r < count; ++r) {
      append_row(out, rows[start + r]);
    }
    return emit(out, err);
  }

  bool finish(std::string* err) {
    if (!begun_) {
      if (err) *err = "导出写出器尚未初始化";
      return false;
    }
    if (finished_) return true;
    finished_ = true;
    std::string out;
    if (format_ == "json") {
      out += "]";
    } else if (format_ == "xml") {
      out += "  </rows>\n";
      out += "</result>\n";
    }
    return emit(out, err);
  }

  uint64_t bytes_written() const { return bytes_; }

 private:
  void append_row(std::string& out, const std::vector<std::string>& row) {
    if (format_ == "csv" || format_ == "txt" || format_ == "tsv") {
      for (size_t i = 0; i < row.size(); ++i) {
        if (i) out.push_back(opt_.csv_delimiter);
        out += csv_cell(cell_value(row, i), opt_.csv_delimiter);
      }
      out += opt_.csv_newline;
    } else if (format_ == "json") {
      if (!first_json_row_) out += ",";
      first_json_row_ = false;
      out += "{";
      for (size_t c = 0; c < columns_.size(); ++c) {
        if (c) out += ",";
        out += "\"";
        out += json_escape_str(columns_[c].name);
        out += "\":";
        if (c < row.size()) {
          if (row[c] == "\\N") out += "null";
          else {
            out += "\"";
            out += json_escape_str(cell_value(row, c));
            out += "\"";
          }
        } else {
          out += "null";
        }
      }
      out += "}";
    } else if (format_ == "sql") {
      out += "INSERT INTO ";
      out += quote_ident(schema_);
      out += ".";
      out += quote_ident(table_);
      out += " (";
      for (size_t i = 0; i < columns_.size(); ++i) {
        if (i) out += ", ";
        out += quote_ident(columns_[i].name);
      }
      out += ") VALUES (";
      for (size_t i = 0; i < row.size(); ++i) {
        if (i) out += ", ";
        if (row[i] == "\\N") out += "NULL";
        else out += sql_quote_val(cell_value(row, i));
      }
      out += ");\n";
    } else if (format_ == "xml") {
      out += "    <row>\n";
      for (size_t c = 0; c < columns_.size(); ++c) {
        out += "      <value column=\"";
        out += xml_escape_str(columns_[c].name);
        out += "\"";
        if (c < row.size() && row[c] != "\\N") {
          out += ">";
          out += xml_escape_str(cell_value(row, c));
          out += "</value>\n";
        } else {
          out += " null=\"true\" />\n";
        }
      }
      out += "    </row>\n";
    }
  }

  bool emit(const std::string& out, std::string* err) {
    if (out.empty()) return true;
    bytes_ += out.size();
    if (!sink_ || !sink_(out.data(), out.size())) {
      if (err) *err = "写出导出数据失败";
      return false;
    }
    return true;
  }

  std::string format_;
  ExportOptions opt_;
  std::string schema_;
  std::string table_;
  ExportWriteSink sink_;
  std::function<std::string(size_t, const std::string&, const std::string&)> mask_cell_;
  std::vector<ColumnMeta> columns_;
  bool begun_;
  bool finished_;
  bool first_json_row_;
  uint64_t bytes_;
};

std::string format_to_string(const std::string& format) {
  if (format == "json" || format == "sql" || format == "xml") return format;
  return "csv";
}

}  // namespace

std::string ResultExporter::to_csv(const ResultSet& rs, const ExportOptions& opt) {
  std::string out;
  ExportWriteSink sink = [&out](const char* data, size_t len) -> bool {
    out.append(data, len);
    return true;
  };
  ExportWriter w("csv", opt, std::string(), std::string(), sink);
  std::string err;
  if (w.begin(rs.columns, &err)) {
    w.write_rows(rs.rows, 0, rs.rows.size(), &err);
    w.finish(&err);
  }
  return out;
}

std::string ResultExporter::to_json(const ResultSet& rs) {
  std::string out;
  ExportWriteSink sink = [&out](const char* data, size_t len) -> bool {
    out.append(data, len);
    return true;
  };
  ExportWriter w("json", ExportOptions(), std::string(), std::string(), sink);
  std::string err;
  if (w.begin(rs.columns, &err)) {
    w.write_rows(rs.rows, 0, rs.rows.size(), &err);
    w.finish(&err);
  }
  return out;
}

std::string ResultExporter::to_sql_inserts(const ResultSet& rs,
                                           const std::string& schema,
                                           const std::string& table) {
  std::string out;
  ExportWriteSink sink = [&out](const char* data, size_t len) -> bool {
    out.append(data, len);
    return true;
  };
  ExportWriter w("sql", ExportOptions(), schema, table, sink);
  std::string err;
  if (w.begin(rs.columns, &err)) {
    w.write_rows(rs.rows, 0, rs.rows.size(), &err);
    w.finish(&err);
  }
  return out;
}

std::string ResultExporter::to_xml(const ResultSet& rs) {
  std::string out;
  ExportWriteSink sink = [&out](const char* data, size_t len) -> bool {
    out.append(data, len);
    return true;
  };
  ExportWriter w("xml", ExportOptions(), std::string(), std::string(), sink);
  std::string err;
  if (w.begin(rs.columns, &err)) {
    w.write_rows(rs.rows, 0, rs.rows.size(), &err);
    w.finish(&err);
  }
  return out;
}

ExportStreamResult ResultExporter::export_stream(
    DbSession& sess, DbKind kind, const std::string& sql,
    const std::vector<std::string>& params, const ExportStreamOptions& opt,
    const ExportWriteSink& sink) {
  ExportStreamResult r;
  const std::string fmt = format_to_string(opt.format);
  // 写出/刷新按 batch_rows 分批；分页读取本身用更大的页（仍然复用
  // build_page_sql），把 OFFSET 累计扫描量按页大小摊薄，避免百万行表
  // 退化成 O(N^2/1000) 次索引跳过。
  const size_t batch =
      opt.export_opt.batch_rows ? opt.export_opt.batch_rows : 1000;
  const size_t page_fetch =
      batch > 16384 ? batch : static_cast<size_t>(16384);
  ExportWriter writer(fmt, opt.export_opt, opt.schema, opt.table, sink,
                      opt.mask_cell);
  std::string err;

  auto finish_failure = [&r, &writer](const std::string& msg) {
    r.ok = false;
    r.error = msg;
    r.bytes = writer.bytes_written();
    return r;
  };
  auto mark_limit = [&r, &writer]() {
    r.ok = false;
    r.limit_exceeded = true;
    r.bytes = writer.bytes_written();
    return r;
  };
  std::shared_ptr<JobControl> ctl = opt.control;
  auto cancelled = [&]() -> bool {
    if (ctl && !ctl->checkpoint()) {
      r.ok = false;
      r.cancelled = true;
      r.error = "已取消";
      r.bytes = writer.bytes_written();
      return true;
    }
    return false;
  };
  auto emit_progress = [&](const char* phase, uint64_t rows_done,
                           uint64_t rows_total, uint64_t bytes) {
    if (!opt.on_progress) return;
    TaskProgress p;
    p.phase = phase;
    p.rows_done = rows_done;
    p.rows_total = rows_total;
    p.processed_bytes = bytes;
    if (rows_total > 0) {
      int pc = static_cast<int>(rows_done * 100 / rows_total);
      if (pc > 99) pc = 99;
      p.percent = pc;
    } else {
      p.percent = -1;
    }
    p.current_table = opt.table;
    p.message = rows_done > 0
        ? ("已导出 " + std::to_string(rows_done) + " 行")
        : "正在查询导出数据";
    opt.on_progress(p);
  };
  if (cancelled()) return r;

  // 硬上限先做一次只读计数：这样即使默认 max_rows 会把结果截短，也能在
  // 写出任何字节之前判断「完整结果已经超过响应体上限」并干净地返回 413。
  if (opt.reject_rows > 0) {
    PagingSql count_sql;
    std::string count_err;
    if (build_count_sql(kind, sql, params, &count_sql, &count_err)) {
      ResultSet crs = count_sql.params.empty()
                          ? sess.query(count_sql.sql)
                          : sess.query(count_sql.sql, count_sql.params);
      if (crs.ok && !crs.rows.empty() && !crs.rows[0].empty()) {
        const std::string& raw = crs.rows[0][0];
        char* endp = nullptr;
        errno = 0;
        const unsigned long long total =
            std::strtoull(raw.c_str(), &endp, 10);
        if (endp != raw.c_str() &&
            total > static_cast<unsigned long long>(opt.reject_rows)) {
          return mark_limit();
        }
      }
    }
  }

  // 先探测分页是否可用（SQL Server 缺 ORDER BY、非 SQL 后端会失败）。
  PagingSql probe;
  std::string paging_err;
  const bool paging_ok =
      build_page_sql(kind, sql, params, 0, page_fetch, &probe, &paging_err);

  if (!paging_ok) {
    // 兼容路径：后端不支持分页时退回一次性查询，再按批生成写出。
    ResultSet rs = params.empty() ? sess.query(sql)
                                  : sess.query(sql, params);
    if (!rs.ok) return finish_failure(rs.error);
    const size_t total = rs.rows.size();
    if (opt.reject_rows > 0 && total > opt.reject_rows) return mark_limit();
    const bool truncated = opt.max_rows > 0 && total > opt.max_rows;
    const size_t usable = truncated ? opt.max_rows : total;
    if (!writer.begin(rs.columns, &err)) return finish_failure(err);
    r.columns = rs.columns;
    r.bytes = writer.bytes_written();
    if (opt.reject_bytes > 0 && r.bytes > opt.reject_bytes) return mark_limit();
    emit_progress("exporting", 0, usable, r.bytes);
    for (size_t off = 0; off < usable; off += batch) {
      if (cancelled()) return r;
      const size_t n = std::min(batch, usable - off);
      if (opt.reject_rows > 0 && r.rows + n > opt.reject_rows)
        return mark_limit();
      if (!writer.write_rows(rs.rows, off, n, &err))
        return finish_failure(err);
      r.rows += n;
      r.bytes = writer.bytes_written();
      if (opt.reject_bytes > 0 && r.bytes > opt.reject_bytes)
        return mark_limit();
      emit_progress("exporting", r.rows, usable, r.bytes);
    }
    if (!writer.finish(&err)) return finish_failure(err);
    r.bytes = writer.bytes_written();
    r.truncated = truncated;
    r.ok = true;
    return r;
  }

  uint64_t offset = 0;
  size_t remaining = opt.max_rows;
  bool first_page = true;
  for (;;) {
    if (opt.max_rows > 0 && remaining == 0) break;
    if (cancelled()) return r;
    size_t fetch = page_fetch;
    if (opt.max_rows > 0) {
      if (remaining <= page_fetch) fetch = remaining + 1;  // 多取一行判断截断
      else fetch = page_fetch;
    }
    PagingSql page;
    if (!build_page_sql(kind, sql, params, offset, fetch, &page, &err))
      return finish_failure(err);
    ResultSet rs = page.params.empty() ? sess.query(page.sql)
                                       : sess.query(page.sql, page.params);
    if (!rs.ok) return finish_failure(rs.error);
    if (kind == DbKind::Oracle) strip_oracle_page_helper(&rs);

    if (first_page) {
      if (!writer.begin(rs.columns, &err)) return finish_failure(err);
      r.columns = rs.columns;
      first_page = false;
      r.bytes = writer.bytes_written();
      if (opt.reject_bytes > 0 && r.bytes > opt.reject_bytes)
        return mark_limit();
    }

    const size_t got = rs.rows.size();
    size_t n = got;
    bool hit_trunc = false;
    if (opt.max_rows > 0 && n > remaining) {
      n = remaining;
      hit_trunc = true;
    }
    // 无论读取页多大，都按 batch_rows 分行交给写出器（每批 write + flush）。
    // 响应体路径带字节上限时，再按行内容估算把单次缓冲压到 ~1 MiB 以内，
    // 避免超宽行把「一批 1000 行」先拼成几百 MB 的串。
    for (size_t off = 0; off < n;) {
      if (cancelled()) return r;
      size_t chunk = std::min(batch, n - off);
      if (opt.reject_bytes > 0 && chunk > 1) {
        const size_t kBudget = 1024 * 1024;
        size_t est = 0;
        size_t c = 0;
        while (c < chunk) {
          const std::vector<std::string>& row = rs.rows[off + c];
          size_t rb = 0;
          for (size_t k = 0; k < row.size(); ++k) rb += row[k].size() + 8;
          if (c > 0 && est + rb > kBudget) break;
          est += rb;
          ++c;
        }
        if (c > 0) chunk = c;
      }
      if (opt.reject_rows > 0 && r.rows + chunk > opt.reject_rows)
        return mark_limit();
      if (!writer.write_rows(rs.rows, off, chunk, &err))
        return finish_failure(err);
      r.rows += chunk;
      r.bytes = writer.bytes_written();
      if (opt.reject_bytes > 0 && r.bytes > opt.reject_bytes)
        return mark_limit();
      emit_progress("exporting", r.rows, opt.max_rows, r.bytes);
      off += chunk;
    }
    if (hit_trunc) {
      r.truncated = true;
      break;
    }
    if (opt.max_rows > 0) {
      if (remaining >= n) remaining -= n;
      else remaining = 0;
    }
    if (got < fetch) break;
    offset += got;
  }

  if (!writer.finish(&err)) return finish_failure(err);
  r.bytes = writer.bytes_written();
  r.ok = true;
  return r;
}

ExportStreamResult ResultExporter::export_to_file(
    DbSession& sess, DbKind kind, const std::string& sql,
    const std::vector<std::string>& params, const ExportStreamOptions& opt,
    const std::string& path) {
  ExportStreamResult r;
  // 显式 64 KiB 输出缓冲：每批 write 后 flush 一次，写入过程不占用整表内存。
  std::vector<char> io_buf(64 * 1024);
  std::ofstream ofs;
  ofs.rdbuf()->pubsetbuf(io_buf.data(),
                         static_cast<std::streamsize>(io_buf.size()));
  ofs.open(path.c_str(), std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    r.error = std::string("无法写入导出文件: ") + path + ": " +
              std::strerror(errno);
    return r;
  }

  ExportWriteSink sink = [&ofs](const char* data, size_t len) -> bool {
    if (len == 0) return true;
    ofs.write(data, static_cast<std::streamsize>(len));
    ofs.flush();  // 每批写盘后 flush 一次
    return ofs.good();
  };

  r = export_stream(sess, kind, sql, params, opt, sink);
  if (r.ok) {
    ofs.flush();
    if (!ofs.good()) {
      r.ok = false;
      r.error = std::string("写入导出文件失败: ") + path;
    }
  }
  ofs.close();
  if (r.ok && ofs.fail()) {
    r.ok = false;
    r.error = std::string("关闭导出文件失败: ") + path;
  }
  if (!r.ok) {
    ::unlink(path.c_str());
  } else {
#if !defined(_WIN32)
    ::chmod(path.c_str(), 0600);
#endif
  }
  return r;
}

}  // namespace uvcat
