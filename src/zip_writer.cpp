#include "zip_writer.h"

#include <zlib.h>

#include <cstring>
#include <ctime>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace uvcat {

namespace {

void put16(std::string* out, unsigned v) {
  out->push_back(static_cast<char>(v & 0xff));
  out->push_back(static_cast<char>((v >> 8) & 0xff));
}

void put32(std::string* out, uint32_t v) {
  out->push_back(static_cast<char>(v & 0xff));
  out->push_back(static_cast<char>((v >> 8) & 0xff));
  out->push_back(static_cast<char>((v >> 16) & 0xff));
  out->push_back(static_cast<char>((v >> 24) & 0xff));
}

std::string base_name(const std::string& p) {
  size_t pos = p.find_last_of('/');
  return pos == std::string::npos ? p : p.substr(pos + 1);
}

void dos_time_date(time_t t, uint16_t* dtime, uint16_t* ddate) {
  struct tm tmv;
  localtime_r(&t, &tmv);
  int year = tmv.tm_year + 1900;
  if (year < 1980) year = 1980;
  *dtime = static_cast<uint16_t>((tmv.tm_hour << 11) | (tmv.tm_min << 5) |
                                 (tmv.tm_sec / 2));
  *ddate = static_cast<uint16_t>(((year - 1980) << 9) |
                                 ((tmv.tm_mon + 1) << 5) | tmv.tm_mday);
}

}  // namespace

bool zip_single_file(
    const std::string& input_path, const std::string& output_path,
    const std::shared_ptr<JobControl>& control,
    const std::function<void(uint64_t, uint64_t)>& on_progress,
    ZipWriteResult* result, std::string* err) {
  ZipWriteResult local;
  ZipWriteResult* r = result ? result : &local;
  *r = ZipWriteResult();
  r->output_path = output_path;
  auto fail = [&](const std::string& msg, bool cancelled) -> bool {
    r->ok = false;
    r->cancelled = cancelled;
    r->error = msg;
    if (err) *err = msg;
    ::unlink(output_path.c_str());
    return false;
  };
  auto cancelled = [&]() -> bool {
    return control && control->is_cancelled();
  };
  auto checkpoint = [&]() -> bool {
    if (!control) return true;
    return control->checkpoint();
  };

  struct stat st;
  if (::stat(input_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return fail("输入文件不存在或不是普通文件", false);
  }
  const uint64_t total = static_cast<uint64_t>(st.st_size);
  if (total > 0xFFFFFFFFULL) return fail("文件超过 ZIP 32 位大小上限（4 GiB）", false);

  std::ifstream in(input_path.c_str(), std::ios::binary);
  if (!in) return fail("无法读取输入文件", false);
  std::ofstream out(output_path.c_str(), std::ios::binary | std::ios::trunc);
  if (!out) return fail("无法写入输出文件", false);

  const std::string entry = base_name(input_path);
  const uint16_t flags = 0x0800;  // UTF-8 文件名
  uint16_t mod_time = 0, mod_date = 0;
  dos_time_date(st.st_mtime, &mod_time, &mod_date);

  // 本地文件头（CRC / 大小先写 0，完成后再 seek 回来补）
  std::string lh;
  put32(&lh, 0x04034b50u);
  put16(&lh, 20);
  put16(&lh, flags);
  put16(&lh, 8);  // deflate
  put16(&lh, mod_time);
  put16(&lh, mod_date);
  put32(&lh, 0);
  put32(&lh, 0);
  put32(&lh, 0);
  put16(&lh, static_cast<unsigned>(entry.size()));
  put16(&lh, 0);
  lh.append(entry);
  out.write(lh.data(), static_cast<std::streamsize>(lh.size()));
  if (!out) return fail("写入 ZIP 头失败", false);

  z_stream zs;
  std::memset(&zs, 0, sizeof(zs));
  if (deflateInit2(&zs, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
    return fail("zlib 初始化失败", false);

  uLong crc = crc32(0L, Z_NULL, 0);
  std::vector<char> inbuf(65536);
  std::vector<char> outbuf(65536);
  uint64_t processed = 0;
  uint64_t csize = 0;
  std::string ferr;
  bool ok = true;
  bool was_cancelled = false;

  while (true) {
    if (!checkpoint()) {
      was_cancelled = true;
      ferr = "已取消";
      ok = false;
      break;
    }
    in.read(&inbuf[0], static_cast<std::streamsize>(inbuf.size()));
    std::streamsize n = in.gcount();
    if (n > 0) {
      crc = crc32(crc, reinterpret_cast<const Bytef*>(&inbuf[0]),
                  static_cast<uInt>(n));
      processed += static_cast<uint64_t>(n);
      zs.next_in = reinterpret_cast<Bytef*>(&inbuf[0]);
      zs.avail_in = static_cast<uInt>(n);
      while (zs.avail_in > 0) {
        zs.next_out = reinterpret_cast<Bytef*>(&outbuf[0]);
        zs.avail_out = static_cast<uInt>(outbuf.size());
        int rc = deflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_BUF_ERROR) {
          ferr = "压缩失败 rc=" + std::to_string(rc);
          ok = false;
          break;
        }
        const size_t have = outbuf.size() - zs.avail_out;
        if (have) {
          out.write(&outbuf[0], static_cast<std::streamsize>(have));
          if (!out) {
            ferr = "写入 ZIP 失败";
            ok = false;
            break;
          }
          csize += have;
          if (csize > 0xFFFFFFFFULL) {
            ferr = "压缩后超过 ZIP 32 位大小上限";
            ok = false;
            break;
          }
        }
      }
      if (!ok) break;
      if (on_progress) on_progress(processed, total);
      // 每 64KiB 检查一次暂停/取消（下一次循环开头会阻塞等待继续）
    }
    if (in.eof()) break;
    if (!in) {
      ferr = "读取输入文件失败";
      ok = false;
      break;
    }
  }

  if (ok) {
    // 收尾 deflate
    zs.next_in = Z_NULL;
    zs.avail_in = 0;
    int rc = Z_OK;
    do {
      zs.next_out = reinterpret_cast<Bytef*>(&outbuf[0]);
      zs.avail_out = static_cast<uInt>(outbuf.size());
      rc = deflate(&zs, Z_FINISH);
      if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
        ferr = "压缩收尾失败 rc=" + std::to_string(rc);
        ok = false;
        break;
      }
      const size_t have = outbuf.size() - zs.avail_out;
      if (have) {
        out.write(&outbuf[0], static_cast<std::streamsize>(have));
        if (!out) {
          ferr = "写入 ZIP 失败";
          ok = false;
          break;
        }
        csize += have;
        if (csize > 0xFFFFFFFFULL) {
          ferr = "压缩后超过 ZIP 32 位大小上限";
          ok = false;
          break;
        }
      }
    } while (rc != Z_STREAM_END);
  }
  deflateEnd(&zs);
  if (!ok) {
    out.close();
    in.close();
    return fail(ferr.empty() ? "压缩失败" : ferr, was_cancelled);
  }

  const uint32_t crc32v = static_cast<uint32_t>(crc);
  const uint32_t csize32 = static_cast<uint32_t>(csize);
  const uint32_t usize32 = static_cast<uint32_t>(processed);

  // 回到本地头补 CRC 与大小
  out.seekp(14, std::ios::beg);
  std::string patch;
  put32(&patch, crc32v);
  put32(&patch, csize32);
  put32(&patch, usize32);
  out.write(patch.data(), static_cast<std::streamsize>(patch.size()));
  out.seekp(0, std::ios::end);
  if (!out) return fail("回写 ZIP 头失败", false);

  const uint64_t cd_offset = static_cast<uint64_t>(out.tellp());
  std::string cd;
  put32(&cd, 0x02014b50u);
  put16(&cd, 20);  // version made by
  put16(&cd, 20);  // version needed
  put16(&cd, flags);
  put16(&cd, 8);
  put16(&cd, mod_time);
  put16(&cd, mod_date);
  put32(&cd, crc32v);
  put32(&cd, csize32);
  put32(&cd, usize32);
  put16(&cd, static_cast<unsigned>(entry.size()));
  put16(&cd, 0);  // extra
  put16(&cd, 0);  // comment
  put16(&cd, 0);  // disk
  put16(&cd, 0);  // internal attr
  put32(&cd, 0);  // external attr
  put32(&cd, 0);  // local header offset
  cd.append(entry);
  out.write(cd.data(), static_cast<std::streamsize>(cd.size()));

  const uint64_t cd_size = static_cast<uint64_t>(out.tellp()) - cd_offset;
  if (cd_offset > 0xFFFFFFFFULL || cd_size > 0xFFFFFFFFULL)
    return fail("ZIP 目录超过 32 位大小上限", false);
  std::string eocd;
  put32(&eocd, 0x06054b50u);
  put16(&eocd, 0);
  put16(&eocd, 0);
  put16(&eocd, 1);
  put16(&eocd, 1);
  put32(&eocd, static_cast<uint32_t>(cd_size));
  put32(&eocd, static_cast<uint32_t>(cd_offset));
  put16(&eocd, 0);
  out.write(eocd.data(), static_cast<std::streamsize>(eocd.size()));
  out.flush();
  if (!out) return fail("写入 ZIP 目录失败", false);
  out.close();
  in.close();

  r->ok = true;
  r->cancelled = false;
  r->output_path = output_path;
  r->input_bytes = processed;
  ::stat(output_path.c_str(), &st);
  r->output_bytes = static_cast<uint64_t>(st.st_size);
  if (on_progress) on_progress(processed, total);
  return true;
}

}  // namespace uvcat
