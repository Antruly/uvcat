/**
 * uvcat-verify：`.uvb` / `.nb3` 备份文件的离线校验工具。
 *
 * 纯命令行、零网络：不连接服务、不起 libuv。用仓库自己的 tar/gzip 解析层
 * （`uvcat/uvb_archive.h`）读归档，格式按内容判断，扩展名只用于显示。
 *
 * 用法：
 *   uvcat-verify <file.uvb|file.nb3> [--json] [--deep]
 *
 * 默认校验：
 *   - tar 结构与每个头部的校验和，结束块之后不得有非零数据；
 *   - meta.json（manifest）存在且可解析；
 *   - 每个对象元数据成员存在、gzip 完整、SHA1 与 manifest 记录一致；
 *   - 每个数据成员存在、gzip 完整、SHA1 与对象元数据记录一致。
 *
 * `--deep` 在此基础上把每一段数据真正解开，确认内容是 VALUES 元组
 * （解压出来但内容被改坏时，只有这一步能发现）。
 *
 * 退出码：0 全过；1 有不一致；2 用法错误或文件打不开。
 */
#include "uvcat/uvb_archive.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using uvcat::uvb::TarEntry;

struct Options {
  std::string path;
  bool json = false;
  bool deep = false;
};

struct EntryResult {
  std::string name;    ///< tar 成员名
  std::string object;  ///< 所属对象名（manifest 本身为空）
  std::string kind;    ///< manifest / meta / data
  std::string segment; ///< 数据分片原始文件名（data 条目专有）
  std::string sha1;    ///< 实算 SHA1（大写十六进制）
  bool ok = true;
  std::string error;
};

struct ObjInfo {
  std::string uuid;
  std::string type;
  std::string name;
  std::string meta_file;
  std::string meta_sha;
  std::vector<std::pair<std::string, std::string>> data;  ///< filename, checksum
};

struct Report {
  std::string path;
  std::string format = "uvb";
  std::string compat;      ///< ".nb3" 时填 "nb3"
  uint64_t bytes = 0;
  size_t objects = 0;
  bool deep = false;
  std::vector<EntryResult> entries;
  std::string fatal;       ///< 打不开 / 不是 uvb，退出码 2
};

std::string lower_suffix(const std::string& path) {
  std::string suf;
  const size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return suf;
  for (size_t i = dot; i < path.size(); ++i)
    suf.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(path[i]))));
  return suf;
}

std::string upper_hex(const std::string& s) {
  std::string out = s;
  for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char b[8];
          std::snprintf(b, sizeof b, "\\u%04x", c);
          out += b;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out;
}

/// 从 open 处的 `{` / `[` 找到匹配的闭合位置；字符串里的括号不算。
size_t find_matching(const std::string& s, size_t open) {
  if (open >= s.size()) return std::string::npos;
  int brace = 0, bracket = 0;
  bool in_str = false, esc = false;
  for (size_t i = open; i < s.size(); ++i) {
    const char c = s[i];
    if (in_str) {
      if (esc) { esc = false; continue; }
      if (c == '\\') { esc = true; continue; }
      if (c == '"') in_str = false;
      continue;
    }
    switch (c) {
      case '"': in_str = true; break;
      case '{': ++brace; break;
      case '}':
        if (brace == 0) return std::string::npos;
        if (--brace == 0 && bracket == 0) return i;
        break;
      case '[': ++bracket; break;
      case ']':
        if (bracket == 0) return std::string::npos;
        if (--bracket == 0 && brace == 0) return i;
        break;
      default: break;
    }
  }
  return std::string::npos;
}

/// 取出 key 对应数组里的每个对象（`{...}` 原文）。
bool array_objects(const std::string& j, const std::string& key, size_t from,
                   std::vector<std::string>* out, std::string* err) {
  const std::string pat = "\"" + key + "\"";
  size_t p = j.find(pat, from);
  if (p == std::string::npos) {
    if (err) *err = "缺少 " + key + " 数组";
    return false;
  }
  p = j.find('[', p + pat.size());
  if (p == std::string::npos) {
    if (err) *err = key + " 不是数组";
    return false;
  }
  const size_t end = find_matching(j, p);
  if (end == std::string::npos) {
    if (err) *err = key + " 数组没有闭合";
    return false;
  }
  size_t q = p + 1;
  while (q < end) {
    while (q < end && (std::isspace(static_cast<unsigned char>(j[q])) || j[q] == ',')) ++q;
    if (q >= end) break;
    if (j[q] == '{') {
      const size_t e = find_matching(j, q);
      if (e == std::string::npos || e > end) {
        if (err) *err = key + " 数组里有不完整的对象";
        return false;
      }
      out->push_back(j.substr(q, e - q + 1));
      q = e + 1;
    } else {
      ++q;
    }
  }
  return true;
}

bool parse_manifest(const std::string& meta, std::vector<ObjInfo>* objs,
                    std::string* err) {
  std::vector<std::string> raw;
  if (!array_objects(meta, "Objects", 0, &raw, err)) return false;
  for (size_t i = 0; i < raw.size(); ++i) {
    const std::string& o = raw[i];
    ObjInfo info;
    info.uuid = uvcat::uvb::json_str(o, "UUID");
    info.type = uvcat::uvb::json_str(o, "Type");
    info.name = uvcat::uvb::json_str(o, "Name");
    // 对象里第一个 Filename/Checksum 就是 Metadata 的。
    info.meta_file = uvcat::uvb::json_str(o, "Filename");
    info.meta_sha = uvcat::uvb::json_str(o, "Checksum");
    if (info.name.empty()) info.name = info.uuid.empty() ? ("#" + std::to_string(i + 1))
                                                         : info.uuid;
    objs->push_back(std::move(info));
  }
  return true;
}

bool parse_object_meta(const std::string& meta, ObjInfo* obj, std::string* err) {
  std::vector<std::string> raw;
  if (!array_objects(meta, "Data", 0, &raw, err)) return false;
  for (const std::string& d : raw) {
    const std::string fn = uvcat::uvb::json_str(d, "Filename");
    const std::string cs = uvcat::uvb::json_str(d, "Checksum");
    if (!fn.empty()) obj->data.push_back(std::make_pair(fn, cs));
  }
  return true;
}

const TarEntry* find_entry(const std::vector<TarEntry>& entries,
                           const std::string& name) {
  for (const auto& e : entries) {
    if (e.name == name) return &e;
  }
  return nullptr;
}

/// 流式解压，只验证 gzip 流完整（CRC / 长度），不保留解压结果。
bool gzip_intact(const char* p, size_t n, std::string* err) {
  z_stream zs{};
  if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
    if (err) *err = "inflateInit2 失败";
    return false;
  }
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(p));
  zs.avail_in = static_cast<uInt>(n);
  char buf[16384];
  int rc = Z_OK;
  while (rc == Z_OK) {
    zs.next_out = reinterpret_cast<Bytef*>(buf);
    zs.avail_out = sizeof buf;
    rc = inflate(&zs, Z_NO_FLUSH);
  }
  const char* msg = zs.msg;
  const std::string detail = msg ? std::string(msg) : std::string();
  inflateEnd(&zs);
  if (rc != Z_STREAM_END) {
    if (err) {
      *err = "gzip 解压失败 rc=" + std::to_string(rc);
      if (!detail.empty()) *err += "（" + detail + "）";
    }
    return false;
  }
  return true;
}

std::string obj_label(size_t index, const std::string& name) {
  return "第 " + std::to_string(index) + " 个对象（" + name + "）";
}

void add_entry(Report* rep, const std::string& name, const std::string& object,
               const std::string& kind, const std::string& sha1, bool ok,
               const std::string& error, const std::string& segment = "") {
  EntryResult e;
  e.name = name;
  e.object = object;
  e.kind = kind;
  e.segment = segment;
  e.sha1 = sha1;
  e.ok = ok;
  e.error = error;
  rep->entries.push_back(std::move(e));
}

/// 数据段的内容是若干 VALUES 元组，用 RS(0x1e)+LF 或纯 LF 分隔。
/// 逐条检查「非空记录必须是 ( ... )」，能发现解压后内容被改坏的情况。
bool check_records(const std::string& text, std::string* err) {
  std::string cur;
  size_t line = 0;
  auto check_one = [&]() -> bool {
    if (cur.empty()) return true;
    ++line;
    if (cur.front() != '(' || cur.back() != ')') {
      if (err) {
        *err = "第 " + std::to_string(line) + " 条数据不是 VALUES 元组：" +
               cur.substr(0, 40);
      }
      return false;
    }
    return true;
  };
  for (char c : text) {
    if (c == '\x1e') {
      if (!check_one()) return false;
      cur.clear();
    } else if (c == '\n') {
      if (!cur.empty() && cur.back() == '\r') cur.pop_back();
      if (!check_one()) return false;
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  return check_one();
}

/// 返回 false 表示文件根本不能当作 uvb 打开（退出码 2）。
bool verify_archive(Report* rep) {
  std::string data;
  std::string err;
  if (!uvcat::uvb::read_file(rep->path, &data, &err)) {
    rep->fatal = err;
    return false;
  }
  rep->bytes = static_cast<uint64_t>(data.size());
  if (lower_suffix(rep->path) == ".nb3") rep->compat = "nb3";

  std::vector<TarEntry> entries;
  size_t end_off = 0;
  std::string tar_err;
  const bool tar_ok =
      uvcat::uvb::list_tar(data, &entries, &tar_err, &end_off);

  const TarEntry* manifest = find_entry(entries, "meta.json");
  if (!manifest) {
    // 一个成员都没读出来，说明它根本不是 uvb（或头部在第一个块就坏了）——打不开。
    if (entries.empty()) {
      rep->fatal = tar_ok ? "不是 uvb 备份：缺少 meta.json"
                          : "不是 uvb 备份（tar 结构无效）：" + tar_err;
      return false;
    }
    // 读到了一部分成员但结构坏了：归档不一致，不是「打不开」。
    if (tar_ok) {
      rep->fatal = "不是 uvb 备份：缺少 meta.json";
      return false;
    }
    add_entry(rep, "", "", "tar", "", false, "tar 结构损坏：" + tar_err);
    return true;
  }
  if (!tar_ok) {
    // 归档头部损坏但还能看到 manifest：这是「不一致」，不是「打不开」。
    add_entry(rep, "", "", "tar", "", false, "tar 结构损坏：" + tar_err);
  }

  // 第一个结束块之后必须全是零填充；否则说明文件末尾被改过或截断。
  if (end_off < data.size()) {
    for (size_t i = end_off; i < data.size(); ++i) {
      if (data[i] != '\0') {
        add_entry(rep, "", "", "trailer", "", false,
                  "归档结束块之后在第 " + std::to_string(i) +
                      " 字节处出现非零数据：文件末尾已损坏");
        break;
      }
    }
  }
  const std::string meta(data.data() + manifest->offset, manifest->size);
  add_entry(rep, "meta.json", "", "manifest",
            uvcat::uvb::sha1_hex(meta.data(), meta.size()), true, "");

  std::vector<ObjInfo> objs;
  if (!parse_manifest(meta, &objs, &err)) {
    // 有 meta.json 但内容坏了：归档损坏（退出码 1），不是「打不开」。
    add_entry(rep, "meta.json", "", "manifest",
              uvcat::uvb::sha1_hex(meta.data(), meta.size()), false,
              "meta.json 无法解析：" + err);
    return true;
  }
  rep->objects = objs.size();

  for (size_t i = 0; i < objs.size(); ++i) {
    ObjInfo& ob = objs[i];
    const std::string label = obj_label(i + 1, ob.name);

    if (ob.meta_file.empty()) {
      add_entry(rep, "", ob.name, "meta", "", false, label + "缺少元数据文件名");
      continue;
    }
    const TarEntry* me = find_entry(entries, ob.meta_file);
    if (!me) {
      add_entry(rep, ob.meta_file, ob.name, "meta", "", false,
                label + "的元数据 " + ob.meta_file + " 不在归档里");
      continue;
    }
    const std::string got = uvcat::uvb::sha1_hex(data.data() + me->offset, me->size);
    if (ob.meta_sha.empty()) {
      add_entry(rep, ob.meta_file, ob.name, "meta", got, false,
                label + "的元数据 " + ob.meta_file + " 在 manifest 里没有 SHA1");
      continue;
    }
    if (upper_hex(got) != upper_hex(ob.meta_sha)) {
      add_entry(rep, ob.meta_file, ob.name, "meta", got, false,
                label + "的元数据 " + ob.meta_file + " SHA1 不符：期望 " +
                    upper_hex(ob.meta_sha) + "，实得 " + got);
      continue;
    }

    std::string obj_meta;
    std::string gz_err;
    if (!uvcat::uvb::gunzip(data.data() + me->offset, me->size, &obj_meta, &gz_err)) {
      add_entry(rep, ob.meta_file, ob.name, "meta", got, false,
                label + "的元数据 " + ob.meta_file + " gzip 解压失败：" + gz_err);
      continue;
    }
    add_entry(rep, ob.meta_file, ob.name, "meta", got, true, "");

    if (!parse_object_meta(obj_meta, &ob, &gz_err)) {
      add_entry(rep, ob.meta_file, ob.name, "meta", got, false,
                label + "的元数据缺少 Data 数组：" + gz_err);
      continue;
    }

    for (size_t k = 0; k < ob.data.size(); ++k) {
      const std::string& fn = ob.data[k].first;
      const std::string& expect = ob.data[k].second;
      const std::string seg = label + "的第 " + std::to_string(k + 1) + " 段数据 " + fn;
      const TarEntry* de = find_entry(entries, fn);
      if (!de) {
        add_entry(rep, fn, ob.name, "data", "", false, seg + " 不在归档里", fn);
        continue;
      }
      const std::string dgot =
          uvcat::uvb::sha1_hex(data.data() + de->offset, de->size);
      std::string derr;
      if (!gzip_intact(data.data() + de->offset, de->size, &derr)) {
        add_entry(rep, fn, ob.name, "data", dgot, false, seg + " " + derr, fn);
        continue;
      }
      if (expect.empty()) {
        add_entry(rep, fn, ob.name, "data", dgot, false,
                  seg + " 在对象元数据里没有 SHA1", fn);
        continue;
      }
      if (upper_hex(dgot) != upper_hex(expect)) {
        add_entry(rep, fn, ob.name, "data", dgot, false,
                  seg + " SHA1 不符：期望 " + upper_hex(expect) +
                      "，实得 " + dgot, fn);
        continue;
      }
      if (rep->deep) {
        // 深度校验：真正解开这一段，检查记录是否是可执行的 VALUES 元组。
        std::string text;
        if (!uvcat::uvb::gunzip(data.data() + de->offset, de->size, &text, &derr)) {
          add_entry(rep, fn, ob.name, "data", dgot, false, seg + " " + derr, fn);
          continue;
        }
        std::string rec_err;
        if (!check_records(text, &rec_err)) {
          add_entry(rep, fn, ob.name, "data", dgot, false, seg + " " + rec_err, fn);
          continue;
        }
      }
      add_entry(rep, fn, ob.name, "data", dgot, true, "", fn);
    }
  }
  return true;
}

void print_usage(std::FILE* out) {
  std::fprintf(out,
      "用法: uvcat-verify <file.uvb|file.nb3> [--json] [--deep]\n"
      "  校验 .uvb 备份归档（与 .nb3 同构；格式按内容判断，不看扩展名）。\n"
      "  默认校验 tar 结构、gzip 完整性与 manifest 记录的元数据 SHA1；\n"
      "  --deep  再逐对象校验每一段数据的 SHA1；\n"
      "  --json  输出机器可读结果。\n"
      "退出码: 0 全过；1 有不一致；2 用法错误或文件打不开。\n");
}

void print_json(const Report& rep) {
  size_t bad = 0;
  for (const auto& e : rep.entries) if (!e.ok) ++bad;
  const bool all_ok = rep.fatal.empty() && bad == 0;
  std::printf("{\"ok\":%s", all_ok ? "true" : "false");
  if (!rep.fatal.empty()) {
    std::printf(",\"error\":\"%s\"}", json_escape(rep.fatal).c_str());
    return;
  }
  if (bad) std::printf(",\"failures\":%zu", bad);
  std::printf(",\"format\":\"%s\"", json_escape(rep.format).c_str());
  if (!rep.compat.empty())
    std::printf(",\"compat\":\"%s\"", json_escape(rep.compat).c_str());
  std::printf(",\"objects\":%zu,\"bytes\":%llu",
              rep.objects, static_cast<unsigned long long>(rep.bytes));
  std::printf(",\"entries\":[");
  for (size_t i = 0; i < rep.entries.size(); ++i) {
    const EntryResult& e = rep.entries[i];
    if (i) std::printf(",");
    std::printf("{\"name\":\"%s\",\"sha1\":\"%s\",\"ok\":%s",
                json_escape(e.name).c_str(), json_escape(e.sha1).c_str(),
                e.ok ? "true" : "false");
    if (!e.object.empty())
      std::printf(",\"object\":\"%s\"", json_escape(e.object).c_str());
    if (!e.kind.empty())
      std::printf(",\"kind\":\"%s\"", json_escape(e.kind).c_str());
    if (!e.segment.empty())
      std::printf(",\"segment\":\"%s\"", json_escape(e.segment).c_str());
    if (!e.error.empty())
      std::printf(",\"error\":\"%s\"", json_escape(e.error).c_str());
    std::printf("}");
  }
  std::printf("]}\n");
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--json") {
      opt.json = true;
    } else if (a == "--deep") {
      opt.deep = true;
    } else if (a == "-h" || a == "--help") {
      print_usage(stdout);
      return 0;
    } else if (!a.empty() && a[0] == '-') {
      std::fprintf(stderr, "未知选项: %s\n", a.c_str());
      print_usage(stderr);
      return 2;
    } else if (opt.path.empty()) {
      opt.path = a;
    } else {
      std::fprintf(stderr, "只能校验一个文件（多给了: %s）\n", a.c_str());
      print_usage(stderr);
      return 2;
    }
  }
  if (opt.path.empty()) {
    print_usage(stderr);
    return 2;
  }

  Report rep;
  rep.path = opt.path;
  rep.deep = opt.deep;
  verify_archive(&rep);

  if (opt.json) print_json(rep);

  if (!rep.fatal.empty()) {
    if (!opt.json) {
      std::fprintf(stderr, "错误: %s\n", rep.fatal.c_str());
    }
    return 2;
  }

  size_t bad = 0;
  for (const auto& e : rep.entries) if (!e.ok) ++bad;
  if (!opt.json) {
    if (bad == 0) {
      std::printf("OK %s: %s 归档，%zu 个对象，%llu 字节，%zu 个条目校验通过%s\n",
                  rep.path.c_str(), rep.format.c_str(), rep.objects,
                  static_cast<unsigned long long>(rep.bytes), rep.entries.size(),
                  rep.compat.empty() ? "" : "（兼容 nb3）");
    } else {
      std::fprintf(stderr, "FAIL %s: %zu 个条目不一致（共 %zu 个对象，%llu 字节）\n",
                   rep.path.c_str(), bad, rep.objects,
                   static_cast<unsigned long long>(rep.bytes));
      for (const auto& e : rep.entries) {
        if (!e.ok) std::fprintf(stderr, "  - %s\n", e.error.c_str());
      }
    }
  }
  return bad == 0 ? 0 : 1;
}
