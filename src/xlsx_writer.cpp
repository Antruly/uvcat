/**
 * 最小 XLSX 打包器实现 —— 见 xlsx_writer.h。
 *
 * 两层：
 *   1. ZipArchive：流式写出 zip 条目。每个条目用 data descriptor
 *      （本地头里 CRC / 长度留 0，尾部补 descriptor），因此 sheet 不需要
 *      先算总长；压缩用 zlib 的 raw deflate。
 *   2. XlsxWriter：按行生成 sheet1.xml，攒到 batch_rows / 256 KiB 就交给
 *      zip 压缩器，峰值内存与总行数无关。
 */
#include "xlsx_writer.h"

#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace uvcat {

namespace {

// ---------------------------------------------------------------- 小工具

void put16(std::string& out, unsigned v) {
  out.push_back(static_cast<char>(v & 0xFF));
  out.push_back(static_cast<char>((v >> 8) & 0xFF));
}

void put32(std::string& out, unsigned long v) {
  out.push_back(static_cast<char>(v & 0xFF));
  out.push_back(static_cast<char>((v >> 8) & 0xFF));
  out.push_back(static_cast<char>((v >> 16) & 0xFF));
  out.push_back(static_cast<char>((v >> 24) & 0xFF));
}

/// DOS 时间戳（zip 头），用本地时间。
void dos_datetime(unsigned* dos_time, unsigned* dos_date) {
  const std::time_t now = std::time(nullptr);
  std::tm tm;
#if defined(_WIN32)
  localtime_s(&tm, &now);
#else
  localtime_r(&now, &tm);
#endif
  *dos_time = static_cast<unsigned>((tm.tm_hour << 11) | (tm.tm_min << 5) |
                                    (tm.tm_sec / 2));
  *dos_date = static_cast<unsigned>(((tm.tm_year - 80) << 9) |
                                    ((tm.tm_mon + 1) << 5) | tm.tm_mday);
}

/// 列号（0 起）→ Excel 列字母：0=A, 25=Z, 26=AA。
std::string column_letter(size_t idx) {
  std::string out;
  char buf[8];
  size_t n = 0;
  do {
    buf[n++] = static_cast<char>('A' + (idx % 26));
    if (idx < 26) break;
    idx = idx / 26 - 1;
  } while (true);
  out.reserve(n);
  while (n > 0) out.push_back(buf[--n]);
  return out;
}

// ---------------------------------------------------------------- 文本处理

const char kReplacement[] = "\xEF\xBF\xBD";  // U+FFFD

/// 把一段可能是任意字节的文本整理成合法 UTF-8 / 合法 XML 字符：
///   - 非法 UTF-8 序列 → U+FFFD
///   - XML 1.0 不允许的控制字符（除 \t \n \r）与 U+FFFE/U+FFFF → U+FFFD
///   - 最多保留 max_units 个 **UTF-16 码元**（Excel 单格上限 32767，按
///     UTF-16 计，增补平面的字符占 2 个），超出部分丢弃。
///     *truncated 置真表示确实截断了。
std::string sanitize_text(const std::string& in, size_t max_units,
                          bool* truncated) {
  std::string out;
  out.reserve(in.size() < 4096 ? in.size() : 4096);
  if (truncated) *truncated = false;
  size_t units = 0;
  const size_t n = in.size();
  for (size_t i = 0; i < n;) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    size_t len = 0;
    unsigned cp = 0;
    if (c < 0x80) {
      len = 1;
      cp = c;
    } else if ((c & 0xE0) == 0xC0) {
      len = 2;
      cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
      len = 3;
      cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
      len = 4;
      cp = c & 0x07;
    } else {
      out += kReplacement;
      ++units;
      ++i;
      if (units >= max_units) { if (truncated) *truncated = true; break; }
      continue;
    }
    bool valid = (i + len <= n);
    if (valid) {
      for (size_t k = 1; k < len; ++k) {
        const unsigned char cc = static_cast<unsigned char>(in[i + k]);
        if ((cc & 0xC0) != 0x80) { valid = false; break; }
        cp = (cp << 6) | (cc & 0x3F);
      }
    }
    // 过长编码、代理区、越界码点一律替换
    if (valid) {
      if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) ||
          (len == 4 && cp < 0x10000) || cp > 0x10FFFF ||
          (cp >= 0xD800 && cp <= 0xDFFF)) {
        valid = false;
      }
    }
    if (!valid) {
      out += kReplacement;
      ++units;
      ++i;
      if (units >= max_units) { if (truncated) *truncated = true; break; }
      continue;
    }
    // XML 1.0 合法字符：\t \n \r，或 >= 0x20 且不是 0xFFFE/0xFFFF
    const bool xml_ok =
        cp == 0x09 || cp == 0x0A || cp == 0x0D ||
        (cp >= 0x20 && cp != 0xFFFE && cp != 0xFFFF);
    if (xml_ok) out.append(in, i, len);
    else out += kReplacement;
    units += (len == 4 ? 2 : 1);
    i += len;
    if (units >= max_units && i < n) {
      if (truncated) *truncated = true;
      break;
    }
  }
  return out;
}

/// XML 文本节点转义：只动 & < >。中文等非 ASCII 原样输出。
void append_xml_escaped(std::string& out, const std::string& text) {
  out.reserve(out.size() + text.size() + 16);
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      default: out.push_back(c);
    }
  }
}

/// 是否是可直接写成数字单元格的字面量。
/// 拒绝：空串、前后空白、前导零整数（"007"）、有效数字超过 15 位
/// （Excel 双精度只有 15 位，再长会静默改值，宁可当文本）。
bool is_numeric_literal(const std::string& s) {
  const size_t n = s.size();
  if (n == 0 || n > 64) return false;
  size_t i = 0;
  if (s[i] == '-') ++i;
  const size_t int_start = i;
  while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
  const size_t int_len = i - int_start;
  if (int_len == 0) return false;
  if (int_len > 1 && s[int_start] == '0') return false;
  size_t frac_len = 0;
  if (i < n && s[i] == '.') {
    ++i;
    const size_t frac_start = i;
    while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
    frac_len = i - frac_start;
    if (frac_len == 0) return false;
  }
  if (i < n && (s[i] == 'e' || s[i] == 'E')) {
    ++i;
    if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
    const size_t exp_start = i;
    while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
    if (i == exp_start) return false;
  }
  if (i != n) return false;
  if (int_len + frac_len > 15) return false;
  return true;
}

// ---------------------------------------------------------------- zip

struct ZipCentralEntry {
  std::string name;
  uint32_t crc;
  uint64_t csize;
  uint64_t usize;
  uint64_t offset;
};

class ZipArchive {
 public:
  ZipArchive() : f_(nullptr), ok_(true), deflating_(false) {
    std::memset(&zs_, 0, sizeof zs_);
  }
  ~ZipArchive() { close(); }

  bool open(const std::string& path, std::string* err) {
    f_ = std::fopen(path.c_str(), "wb");
    if (!f_) {
      if (err) *err = "无法创建临时文件: " + path;
      return false;
    }
    outbuf_.resize(64 * 1024);
    return true;
  }

  void close() {
    if (deflating_) {
      deflateEnd(&zs_);
      deflating_ = false;
    }
    if (f_) {
      std::fclose(f_);
      f_ = nullptr;
    }
  }

  bool ok() const { return ok_; }
  const std::string& error() const { return error_; }

  bool begin_entry(const std::string& name, int level) {
    if (!ok_ || f_ == nullptr) return false;
    name_ = name;
    crc_ = static_cast<uint32_t>(crc32(0L, Z_NULL, 0));
    usize_ = 0;
    csize_ = 0;
    const long pos = std::ftell(f_);
    if (pos < 0) { fail("ftell 失败"); return false; }
    offset_ = static_cast<uint64_t>(pos);
    std::memset(&zs_, 0, sizeof zs_);
    if (deflateInit2(&zs_, level, Z_DEFLATED, -MAX_WBITS, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
      fail("deflateInit2 失败");
      return false;
    }
    deflating_ = true;

    unsigned dt = 0, dd = 0;
    dos_datetime(&dt, &dd);
    std::string hdr;
    put32(hdr, 0x04034b50u);           // local file header
    put16(hdr, 20);                    // version needed
    put16(hdr, 0x0008);                // bit 3: data descriptor
    put16(hdr, 8);                     // deflate
    put16(hdr, dt);
    put16(hdr, dd);
    put32(hdr, 0);                     // crc32（descriptor 里补）
    put32(hdr, 0);                     // compressed size
    put32(hdr, 0);                     // uncompressed size
    put16(hdr, static_cast<unsigned>(name.size()));
    put16(hdr, 0);                     // extra len
    hdr += name;
    return write_raw(hdr.data(), hdr.size());
  }

  bool write(const char* data, size_t len) {
    if (!ok_ || !deflating_ || len == 0) return ok_;
    crc_ = static_cast<uint32_t>(crc32(crc_, reinterpret_cast<const Bytef*>(data),
                                       static_cast<uInt>(len)));
    usize_ += len;
    zs_.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data));
    zs_.avail_in = static_cast<uInt>(len);
    while (zs_.avail_in > 0) {
      zs_.next_out = reinterpret_cast<Bytef*>(&outbuf_[0]);
      zs_.avail_out = static_cast<uInt>(outbuf_.size());
      const int rc = deflate(&zs_, Z_NO_FLUSH);
      if (rc != Z_OK && rc != Z_STREAM_END) { fail("deflate 失败"); return false; }
      const size_t produced = outbuf_.size() - zs_.avail_out;
      if (produced > 0 && !write_raw(&outbuf_[0], produced)) return false;
      csize_ += produced;
    }
    return true;
  }

  bool end_entry() {
    if (!ok_ || !deflating_) return false;
    for (;;) {
      zs_.next_out = reinterpret_cast<Bytef*>(&outbuf_[0]);
      zs_.avail_out = static_cast<uInt>(outbuf_.size());
      const int rc = deflate(&zs_, Z_FINISH);
      if (rc != Z_OK && rc != Z_STREAM_END) { fail("deflate 收尾失败"); return false; }
      const size_t produced = outbuf_.size() - zs_.avail_out;
      if (produced > 0 && !write_raw(&outbuf_[0], produced)) return false;
      csize_ += produced;
      if (rc == Z_STREAM_END) break;
    }
    deflateEnd(&zs_);
    deflating_ = false;

    std::string desc;
    put32(desc, 0x08074b50u);          // data descriptor signature
    put32(desc, crc_);
    put32(desc, static_cast<unsigned long>(csize_));
    put32(desc, static_cast<unsigned long>(usize_));
    if (!write_raw(desc.data(), desc.size())) return false;

    ZipCentralEntry e;
    e.name = name_;
    e.crc = crc_;
    e.csize = csize_;
    e.usize = usize_;
    e.offset = offset_;
    entries_.push_back(e);
    return true;
  }

  /// 写一个整段内容的条目（XML 元数据都很小）。
  bool write_entry(const std::string& name, const std::string& content,
                   int level) {
    if (!begin_entry(name, level)) return false;
    if (!write(content.data(), content.size())) return false;
    return end_entry();
  }

  bool finish() {
    if (!ok_ || f_ == nullptr) return false;
    const long cd_start = std::ftell(f_);
    if (cd_start < 0) { fail("ftell 失败"); return false; }
    std::string cd;
    unsigned dt = 0, dd = 0;
    dos_datetime(&dt, &dd);
    for (size_t i = 0; i < entries_.size(); ++i) {
      const ZipCentralEntry& e = entries_[i];
      if (e.csize > 0xFFFFFFFFu || e.usize > 0xFFFFFFFFu ||
          e.offset > 0xFFFFFFFFu) {
        fail("导出文件超过 zip 32 位上限（4 GiB）");
        return false;
      }
      put32(cd, 0x02014b50u);          // central directory header
      put16(cd, 0x0314);               // made by: unix, 2.0
      put16(cd, 20);                   // version needed
      put16(cd, 0x0008);               // data descriptor
      put16(cd, 8);                    // deflate
      put16(cd, dt);
      put16(cd, dd);
      put32(cd, e.crc);
      put32(cd, static_cast<unsigned long>(e.csize));
      put32(cd, static_cast<unsigned long>(e.usize));
      put16(cd, static_cast<unsigned>(e.name.size()));
      put16(cd, 0);                    // extra len
      put16(cd, 0);                    // comment len
      put16(cd, 0);                    // disk number
      put16(cd, 0);                    // internal attrs
      put32(cd, 0);                    // external attrs
      put32(cd, static_cast<unsigned long>(e.offset));
      cd += e.name;
    }
    if (!write_raw(cd.data(), cd.size())) return false;
    const long cd_end = std::ftell(f_);
    if (cd_end < 0) { fail("ftell 失败"); return false; }
    const uint64_t cd_size = static_cast<uint64_t>(cd_end - cd_start);
    if (entries_.size() > 0xFFFF || cd_size > 0xFFFFFFFFu ||
        static_cast<uint64_t>(cd_start) > 0xFFFFFFFFu) {
      fail("导出文件超过 zip 32 位上限（4 GiB）");
      return false;
    }
    std::string eocd;
    put32(eocd, 0x06054b50u);
    put16(eocd, 0);                    // disk
    put16(eocd, 0);                    // cd start disk
    put16(eocd, static_cast<unsigned>(entries_.size()));
    put16(eocd, static_cast<unsigned>(entries_.size()));
    put32(eocd, static_cast<unsigned long>(cd_size));
    put32(eocd, static_cast<unsigned long>(cd_start));
    put16(eocd, 0);                    // comment len
    if (!write_raw(eocd.data(), eocd.size())) return false;
    if (std::fflush(f_) != 0) { fail("fflush 失败"); return false; }
    return true;
  }

 private:
  bool write_raw(const char* data, size_t len) {
    if (!ok_) return false;
    if (len > 0 && std::fwrite(data, 1, len, f_) != len) {
      fail("写入 zip 失败（磁盘满？）");
      return false;
    }
    return true;
  }
  void fail(const char* what) {
    if (ok_) error_ = what;
    ok_ = false;
  }

  std::FILE* f_;
  bool ok_;
  std::string error_;
  bool deflating_;
  z_stream zs_;
  std::vector<char> outbuf_;
  std::string name_;
  uint32_t crc_;
  uint64_t usize_;
  uint64_t csize_;
  uint64_t offset_;
  std::vector<ZipCentralEntry> entries_;
};

// ---------------------------------------------------------------- XML 常量

const char* kContentTypes =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
    "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
    "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
    "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
    "</Types>";

const char* kRootRels =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
    "</Relationships>";

const char* kWorkbookRels =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
    "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
    "</Relationships>";

// 样式：0 默认；1 文本左对齐；2 数字右对齐；3 表头（加粗、左对齐）。
const char* kStyles =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
    "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
    "<fonts count=\"2\">"
    "<font><sz val=\"11\"/><name val=\"Calibri\"/></font>"
    "<font><b/><sz val=\"11\"/><name val=\"Calibri\"/></font>"
    "</fonts>"
    "<fills count=\"2\">"
    "<fill><patternFill patternType=\"none\"/></fill>"
    "<fill><patternFill patternType=\"gray125\"/></fill>"
    "</fills>"
    "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
    "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
    "<cellXfs count=\"4\">"
    "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
    "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyAlignment=\"1\"><alignment horizontal=\"left\"/></xf>"
    "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyAlignment=\"1\"><alignment horizontal=\"right\"/></xf>"
    "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\"/></xf>"
    "</cellXfs>"
    "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles>"
    "</styleSheet>";

/// 工作表名：去掉 Excel 禁止的字符，按 UTF-8 边界截到 31 字节。
std::string sanitize_sheet_name(const std::string& in) {
  std::string out;
  for (size_t i = 0; i < in.size(); ++i) {
    const char c = in[i];
    if (c == '[' || c == ']' || c == ':' || c == '*' || c == '?' ||
        c == '/' || c == '\\') {
      out.push_back('_');
    } else {
      out.push_back(c);
    }
  }
  while (!out.empty() && out[0] == '\'') out.erase(0, 1);
  while (!out.empty() && out[out.size() - 1] == '\'') out.erase(out.size() - 1, 1);
  if (out.size() > 31) {
    size_t cut = 31;
    while (cut > 0 &&
           (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
      --cut;
    }
    out.resize(cut);
  }
  if (out.empty()) out = "Sheet1";
  return out;
}

/// 生成 workbook.xml；工作表名按 XML 属性转义。
std::string build_workbook_xml(const std::string& sheet_name) {
  std::string out =
      "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
      "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
      "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
      "<sheets><sheet name=\"";
  for (size_t i = 0; i < sheet_name.size(); ++i) {
    const char c = sheet_name[i];
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out.push_back(c);
    }
  }
  out += "\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>";
  return out;
}

const char* kSheetPrefix =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
    "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
    "<sheetViews><sheetView workbookViewId=\"0\">"
    "<pane ySplit=\"1\" topLeftCell=\"A2\" activePane=\"bottomLeft\" state=\"frozen\"/>"
    "<selection pane=\"bottomLeft\" activeCell=\"A2\" sqref=\"A2\"/>"
    "</sheetView></sheetViews>"
    "<sheetFormatPr defaultRowHeight=\"15\"/>"
    "<sheetData>";

const char* kSheetSuffix = "</sheetData></worksheet>";

const size_t kMaxCellUnits = 32767;
const size_t kBatchBytes = 256 * 1024;

/// 追加一个单元格。value 为 "\\N" 表示 NULL（留空）。
void append_cell(std::string& out, const std::string& ref,
                 const std::string& value, bool header,
                 size_t* truncated_cells,
                 std::vector<std::string>* warnings) {
  out += "<c r=\"";
  out += ref;
  out += "\"";
  if (value == "\\N") {
    out += "/>";
    return;
  }
  if (!header && is_numeric_literal(value)) {
    // 样式 2 = 右对齐（数字）
    out += " s=\"2\"><v>";
    out += value;
    out += "</v></c>";
    return;
  }
  bool truncated = false;
  std::string text = sanitize_text(value, kMaxCellUnits, &truncated);
  if (truncated) {
    if (truncated_cells) ++*truncated_cells;
    if (warnings && warnings->size() < 5) {
      warnings->push_back("单元格 " + ref + " 超过 " +
                          std::to_string(kMaxCellUnits) + " 个字符，已截断");
    }
  }
  // 内联字符串（`t="inlineStr"`）：不建 sharedStrings 表，单文件自足。
  out += header ? " t=\"inlineStr\" s=\"3\"><is><t xml:space=\"preserve\">"
                : " t=\"inlineStr\" s=\"1\"><is><t xml:space=\"preserve\">";
  append_xml_escaped(out, text);
  out += "</t></is></c>";
}

}  // namespace

bool XlsxWriter::write_result(const ResultSet& rs, const std::string& path,
                              const XlsxWriteOptions& opt,
                              XlsxWriteReport* report) {
  XlsxWriteReport local;
  XlsxWriteReport* rep = report ? report : &local;
  *rep = XlsxWriteReport();

  std::vector<size_t> cols;
  if (opt.projection.empty()) {
    for (size_t i = 0; i < rs.columns.size(); ++i) cols.push_back(i);
  } else {
    for (size_t i = 0; i < opt.projection.size(); ++i) {
      if (opt.projection[i] >= rs.columns.size()) {
        rep->error = "列下标越界";
        return false;
      }
      cols.push_back(opt.projection[i]);
    }
  }
  rep->columns = cols.size();
  if (cols.empty()) {
    rep->error = "结果集没有可导出的列";
    return false;
  }

  ZipArchive zip;
  if (!zip.open(path, &rep->error)) return false;
  const int level = opt.compression_level < 1   ? 1
                    : opt.compression_level > 9 ? 9
                                                : opt.compression_level;

  bool ok = true;
  ok = ok && zip.write_entry("[Content_Types].xml", kContentTypes, level);
  ok = ok && zip.write_entry("_rels/.rels", kRootRels, level);
  const std::string sheet_name = sanitize_sheet_name(opt.sheet_name);
  ok = ok && zip.write_entry("xl/workbook.xml",
                             build_workbook_xml(sheet_name), level);
  ok = ok && zip.write_entry("xl/_rels/workbook.xml.rels", kWorkbookRels, level);
  ok = ok && zip.write_entry("xl/styles.xml", kStyles, level);
  if (ok) ok = zip.begin_entry("xl/worksheets/sheet1.xml", level);

  // 列字母只算一次。表头与数据行共用。
  std::vector<std::string> letters(cols.size());
  for (size_t c = 0; c < cols.size(); ++c) letters[c] = column_letter(c);

  std::string batch;
  batch.reserve(kBatchBytes + 64 * 1024);
  // 表头先写进批次；数据行攒到 batch_rows 行或 256 KiB 就交给压缩器，
  // 峰值内存 ≈ 一个批次，与结果集总行数无关。
  size_t rows_in_batch = 0;
  size_t written_rows = 0;  // 数据行，不含表头
  size_t total_rows = 0;    // 含表头
  auto flush_batch = [&]() -> bool {
    if (batch.empty()) return true;
    if (!zip.write(batch.data(), batch.size())) return false;
    batch.clear();
    rows_in_batch = 0;
    return true;
  };

  if (ok) {
    batch += kSheetPrefix;
    // 表头
    batch += "<row r=\"1\">";
    for (size_t c = 0; c < cols.size(); ++c) {
      const std::string ref = letters[c] + "1";
      const std::string& name = rs.columns[cols[c]].name;
      append_cell(batch, ref, name, true, &rep->truncated_cells,
                  &rep->warnings);
    }
    batch += "</row>";
    total_rows = 1;

    for (size_t r = 0; r < rs.rows.size(); ++r) {
      if (opt.limit && written_rows >= opt.limit) break;
      const std::vector<std::string>& row = rs.rows[r];
      const std::string rn = std::to_string(total_rows + 1);
      batch += "<row r=\"";
      batch += rn;
      batch += "\">";
      for (size_t c = 0; c < cols.size(); ++c) {
        const std::string ref = letters[c] + rn;
        // 行比列短：缺的格按 NULL 留空。
        const std::string empty = "\\N";
        const std::string& v =
            cols[c] < row.size() ? row[cols[c]] : empty;
        append_cell(batch, ref, v, false, &rep->truncated_cells,
                    &rep->warnings);
      }
      batch += "</row>";
      ++total_rows;
      ++written_rows;
      ++rows_in_batch;
      if (opt.on_batch && (rows_in_batch >= (opt.batch_rows ? opt.batch_rows : 1000) ||
                           (rows_in_batch % 64) == 0)) {
        if (!opt.on_batch(written_rows)) {
          rep->error = "已取消";
          return false;
        }
      }
      if ((rows_in_batch >= (opt.batch_rows ? opt.batch_rows : 1000)) ||
          batch.size() >= kBatchBytes) {
        if (!flush_batch()) { ok = false; break; }
      }
    }
  }
  if (ok) {
    batch += kSheetSuffix;
    ok = flush_batch();
  }
  if (ok) ok = zip.end_entry();
  if (ok) ok = zip.finish();
  if (!ok) {
    rep->error = zip.error().empty() ? "写 XLSX 失败" : zip.error();
    zip.close();
    return false;
  }
  zip.close();
  rep->ok = true;
  rep->rows = written_rows;
  return true;
}

}  // namespace uvcat
