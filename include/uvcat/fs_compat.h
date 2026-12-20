#pragma once
// C++11 兼容层（项目以 C++11 构建：要能在老设备 / 老工具链上编）。
//
// `std::filesystem` 是 C++17 的，这里只实现本项目真正用到的几条：
// 递归建目录、存在性、目录判断、文件大小、改名、拷贝、目录总大小。
// 语义对照 std::filesystem 的**非抛异常**重载：失败返回 false，调用方可读 errno。
//
// 不要在这里加"顺手好用"的东西：这一层的存在理由是兼容性，不是功能。
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

namespace uvcat {
namespace fs {

inline bool exists(const std::string& p) {
  struct stat st;
  return ::stat(p.c_str(), &st) == 0;
}

inline bool is_directory(const std::string& p) {
  struct stat st;
  return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

inline bool is_regular_file(const std::string& p) {
  struct stat st;
  return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// 普通文件大小；目录或不存在都返回 false（与 std::filesystem::file_size 对目录行为不同，
// 这里显式收紧：要目录总大小请用 directory_size）。
inline bool file_size(const std::string& p, uint64_t* out) {
  struct stat st;
  if (::stat(p.c_str(), &st) != 0) return false;
  if (!S_ISREG(st.st_mode)) return false;
  if (out) *out = static_cast<uint64_t>(st.st_size);
  return true;
}

// 逐级 mkdir；已存在的目录算成功（等价 std::filesystem::create_directories）。
inline bool create_directories(const std::string& p) {
  if (p.empty()) return false;
  if (is_directory(p)) return true;
#ifdef _WIN32
  std::string path = p;
  for (size_t k = 0; k < path.size(); ++k)
    if (path[k] == '\\') path[k] = '/';
  size_t start = 0;
  if (path.size() >= 2 && path[1] == ':') {
    start = 2;
    if (path.size() > 2 && path[2] == '/') start = 3;
  } else if (path.size() >= 2 && path[0] == '/' && path[1] == '/') {
    start = 2;
  } else if (!path.empty() && path[0] == '/') {
    start = 1;
  }
  for (size_t i = start; i <= path.size(); ++i) {
    if (i == path.size() || path[i] == '/') {
      if (i > start) {
        const std::string cur = path.substr(0, i);
        if (!is_directory(cur)) {
          if (::_mkdir(cur.c_str()) != 0 && errno != EEXIST) return false;
        }
      }
    }
  }
  return is_directory(path);
#else
  std::string cur;
  cur.reserve(p.size());
  size_t i = 0;
  // 保留开头的 '/'（绝对路径）
  if (p[0] == '/') {
    cur.push_back('/');
    i = 1;
  }
  for (; i <= p.size(); ++i) {
    if (i == p.size() || p[i] == '/') {
      if (!cur.empty() && cur != "/") {
        if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
      }
      if (i < p.size()) cur.push_back('/');
    } else {
      cur.push_back(p[i]);
    }
  }
  return is_directory(p);
#endif
}

inline bool rename(const std::string& from, const std::string& to) {
#ifdef _WIN32
  // Windows 的 CRT rename() 在目标已存在时失败；原子替换必须用 MoveFileEx 的
  // MOVEFILE_REPLACE_EXISTING。统一反斜杠，兼容数据目录里混用 '/' 的路径。
  std::string a = from, b = to;
  for (size_t i = 0; i < a.size(); ++i) if (a[i] == '/') a[i] = '\\';
  for (size_t i = 0; i < b.size(); ++i) if (b[i] == '/') b[i] = '\\';
  if (MoveFileExA(a.c_str(), b.c_str(), MOVEFILE_REPLACE_EXISTING) != 0)
    return true;
  DWORD e = GetLastError();
  if (MoveFileExA(a.c_str(), b.c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0)
    return true;
  // 某些非 NTFS 文件系统/兼容层不支持原子替换：退化为删除后改名（在目标已存在时）
  if (DeleteFileA(b.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) {
    if (MoveFileExA(a.c_str(), b.c_str(), MOVEFILE_REPLACE_EXISTING) != 0)
      return true;
    e = GetLastError();
  }
  if (::rename(a.c_str(), b.c_str()) == 0) return true;
  errno = (e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION) ? EACCES : EIO;
  return false;
#else
  return ::rename(from.c_str(), to.c_str()) == 0;
#endif
}

inline bool remove_file(const std::string& p) {
  return ::unlink(p.c_str()) == 0;
}

// 分块拷贝，目标已存在则覆盖（等价 copy_options::overwrite_existing）。
inline bool copy_file(const std::string& from, const std::string& to) {
  std::FILE* in = std::fopen(from.c_str(), "rb");
  if (!in) return false;
  std::FILE* out = std::fopen(to.c_str(), "wb");
  if (!out) {
    std::fclose(in);
    return false;
  }
  char buf[64 * 1024];
  bool ok = true;
  for (;;) {
    const size_t n = std::fread(buf, 1, sizeof(buf), in);
    if (n > 0 && std::fwrite(buf, 1, n, out) != n) {
      ok = false;
      break;
    }
    if (n < sizeof(buf)) {
      if (std::ferror(in)) ok = false;
      break;
    }
  }
  std::fclose(out);
  std::fclose(in);
  return ok;
}

// 递归累加普通文件大小（不跟随符号链接）。
inline uint64_t directory_size(const std::string& p) {
  uint64_t total = 0;
  DIR* d = ::opendir(p.c_str());
  if (!d) return 0;
  while (struct dirent* e = ::readdir(d)) {
    if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
    const std::string child = p + "/" + e->d_name;
    struct stat st;
    if (::lstat(child.c_str(), &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      total += directory_size(child);
    } else if (S_ISREG(st.st_mode)) {
      total += static_cast<uint64_t>(st.st_size);
    }
  }
  ::closedir(d);
  return total;
}

}  // namespace fs

}  // namespace uvcat
