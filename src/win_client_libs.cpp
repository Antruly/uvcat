// Windows 客户端库发现与错误提示增强（仅 _WIN32 编译）。
//
// 目标：
//   1. 安装包自带 MySQL（libmariadb.dll）与 PostgreSQL（libpq.dll）客户端库，
//      程序目录优先命中，开箱即用；
//   2. MongoDB / Oracle / SQL Server(ODBC) 不打包，但自动从系统安装目录
//      （Program Files、ORACLE_HOME、PostgreSQL、MSYS2、vcpkg 等）寻找；
//   3. 找不到时在错误信息里给出环境变量配置方法与官方下载地址。
#include "uvcat/win_client_libs.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>

namespace uvcat {
namespace {

std::wstring to_lower(std::wstring s) {
  for (size_t i = 0; i < s.size(); ++i)
    if (s[i] >= L'A' && s[i] <= L'Z') s[i] = static_cast<wchar_t>(s[i] - L'A' + L'a');
  return s;
}

std::wstring get_env_wide(const wchar_t* name) {
  DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
  if (n == 0) return std::wstring();
  std::wstring out(n, L'\0');
  DWORD got = GetEnvironmentVariableW(name, &out[0], n);
  if (got == 0 || got >= n) return std::wstring();
  out.resize(got);
  return out;
}

std::string wide_to_acp(const std::wstring& s) {
  if (s.empty()) return std::string();
  int n = WideCharToMultiByte(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()),
                              nullptr, 0, nullptr, nullptr);
  if (n <= 0) return std::string();
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()),
                      &out[0], n, nullptr, nullptr);
  return out;
}


std::string wide_to_utf8(const std::wstring& s) {
  if (s.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                              nullptr, 0, nullptr, nullptr);
  if (n <= 0) return std::string();
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                      &out[0], n, nullptr, nullptr);
  return out;
}

bool file_exists(const std::wstring& path) {
  DWORD a = GetFileAttributesW(path.c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool dir_exists(const std::wstring& path) {
  DWORD a = GetFileAttributesW(path.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring exe_dir() {
  wchar_t buf[MAX_PATH * 4];
  DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]) - 1));
  if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return std::wstring();
  buf[n] = L'\0';
  std::wstring p(buf, n);
  size_t pos = p.find_last_of(L"\\/");
  if (pos == std::wstring::npos) return std::wstring();
  return p.substr(0, pos);
}

// 写入 Win32 环境变量与 CRT 环境变量，确保 libuvcpp 里 std::getenv 能读到。
void set_env_value(const wchar_t* name, const std::wstring& value) {
  SetEnvironmentVariableW(name, value.c_str());
  std::wstring pair = std::wstring(name) + L"=" + value;
  std::string ansi = wide_to_acp(pair);
  if (!ansi.empty()) {
#ifdef _MSC_VER
    _putenv(ansi.c_str());
#else
    _putenv(ansi.c_str());
#endif
  }
}

void set_env_if_unset(const char* ascii_name, const wchar_t* wide_name,
                      const std::wstring& value) {
  (void)ascii_name;
  if (!get_env_wide(wide_name).empty()) return;  // 用户显式配置优先
  set_env_value(wide_name, value);
}

void add_dir_to_path(const std::wstring& dir) {
  if (dir.empty()) return;
  std::wstring old = get_env_wide(L"PATH");
  std::wstring low_old = to_lower(old);
  std::wstring low_dir = to_lower(dir);
  size_t pos = 0;
  while (pos <= low_old.size()) {
    size_t semi = low_old.find(L';', pos);
    std::wstring item = low_old.substr(pos, semi == std::wstring::npos ? std::wstring::npos : semi - pos);
    while (!item.empty() && (item[item.size() - 1] == L'\\' || item[item.size() - 1] == L'/'))
      item.erase(item.size() - 1);
    if (item == low_dir) return;  // 已在 PATH 中
    if (semi == std::wstring::npos) break;
    pos = semi + 1;
  }
  std::wstring nw = dir;
  if (!old.empty()) nw += L";" + old;
  set_env_value(L"PATH", nw);
}

// 自然排序（按数字段）比较，用于 PostgreSQL\18 vs PostgreSQL\9 这种版本目录。
bool natural_less_desc(const std::wstring& a, const std::wstring& b) {
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    if (iswdigit(a[i]) && iswdigit(b[j])) {
      size_t i0 = i, j0 = j;
      while (i < a.size() && iswdigit(a[i])) ++i;
      while (j < b.size() && iswdigit(b[j])) ++j;
      // 去前导零后按长度/字典序比较数字串
      std::wstring na = a.substr(i0, i - i0), nb = b.substr(j0, j - j0);
      size_t za = na.find_first_not_of(L'0'), zb = nb.find_first_not_of(L'0');
      if (za == std::wstring::npos) na = L"0"; else if (za) na = na.substr(za);
      if (zb == std::wstring::npos) nb = L"0"; else if (zb) nb = nb.substr(zb);
      if (na.size() != nb.size()) return na.size() > nb.size();
      if (na != nb) return na > nb;
    } else {
      wchar_t ca = a[i], cb = b[j];
      if (ca >= L'A' && ca <= L'Z') ca = static_cast<wchar_t>(ca - L'A' + L'a');
      if (cb >= L'A' && cb <= L'Z') cb = static_cast<wchar_t>(cb - L'A' + L'a');
      if (ca != cb) return ca > cb;
      ++i;
      ++j;
    }
  }
  return a.size() > b.size();
}

// 展开含 %VAR% 与单个 * 目录通配的搜索路径。
void expand_dir_pattern(const std::wstring& pattern, std::vector<std::wstring>* out) {
  if (pattern.empty()) return;
  wchar_t expanded[2048];
  DWORD n = ExpandEnvironmentStringsW(pattern.c_str(), expanded,
                                      static_cast<DWORD>(sizeof(expanded) / sizeof(expanded[0])));
  std::wstring base;
  if (n > 0 && n < sizeof(expanded) / sizeof(expanded[0])) {
    base.assign(expanded, n > 0 ? n - 1 : 0);
  } else {
    base = pattern;
  }
  if (base.empty()) return;
  if (base.find(L'%') != std::wstring::npos) return;  // 变量不存在
  size_t star = base.find(L'*');
  if (star == std::wstring::npos) {
    if (dir_exists(base)) out->push_back(base);
    return;
  }
  std::wstring prefix = base.substr(0, star);
  std::wstring suffix = base.substr(star + 1);
  size_t slash = prefix.find_last_of(L"\\/");
  std::wstring parent = slash == std::wstring::npos ? L"." : prefix.substr(0, slash);
  std::wstring name_prefix = slash == std::wstring::npos ? prefix : prefix.substr(slash + 1);
  if (!dir_exists(parent)) return;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((parent + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  std::vector<std::wstring> dirs;
  do {
    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
    std::wstring nm(fd.cFileName);
    if (nm == L"." || nm == L"..") continue;
    std::wstring low_nm = to_lower(nm);
    std::wstring low_pre = to_lower(name_prefix);
    if (low_nm.size() < low_pre.size()) continue;
    if (low_nm.compare(0, low_pre.size(), low_pre) != 0) continue;
    dirs.push_back(parent + L"\\" + nm + suffix);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  std::sort(dirs.begin(), dirs.end(), natural_less_desc);
  for (size_t i = 0; i < dirs.size() && i < 20; ++i) {
    if (dir_exists(dirs[i])) out->push_back(dirs[i]);
  }
}

std::vector<std::wstring> resolve_patterns(
    const std::vector<std::wstring>& patterns) {
  std::vector<std::wstring> dirs;
  for (size_t i = 0; i < patterns.size(); ++i)
    expand_dir_pattern(patterns[i], &dirs);
  std::vector<std::wstring> uniq;
  std::vector<std::wstring> seen;
  for (size_t i = 0; i < dirs.size(); ++i) {
    std::wstring low = to_lower(dirs[i]);
    bool dup = false;
    for (size_t j = 0; j < seen.size(); ++j)
      if (seen[j] == low) { dup = true; break; }
    if (dup) continue;
    seen.push_back(low);
    uniq.push_back(dirs[i]);
  }
  return uniq;
}

std::wstring find_first_in_dirs(const std::vector<std::wstring>& dirs,
                                const std::vector<std::wstring>& names,
                                std::wstring* found_dir) {
  for (size_t i = 0; i < dirs.size(); ++i) {
    for (size_t j = 0; j < names.size(); ++j) {
      std::wstring full = dirs[i] + L"\\" + names[j];
      if (file_exists(full)) {
        if (found_dir) *found_dir = dirs[i];
        return full;
      }
    }
  }
  return std::wstring();
}

std::vector<std::wstring> with_exe_dir(std::vector<std::wstring> patterns) {
  std::wstring exe = exe_dir();
  if (!exe.empty()) patterns.insert(patterns.begin(), exe);
  return resolve_patterns(patterns);
}

std::vector<std::wstring> names_from(const wchar_t* const* items) {
  std::vector<std::wstring> out;
  for (size_t i = 0; items[i] != nullptr; ++i) out.push_back(items[i]);
  return out;
}

void discover_mysql() {
  if (!get_env_wide(L"UVCPP_DB_MYSQL_LIBRARY").empty()) return;
  const wchar_t* names[] = {L"libmariadb.dll", L"libmysql.dll", L"mysqlclient.dll",
                            L"libmysqlclient.dll", nullptr};
  std::vector<std::wstring> patterns;
  patterns.push_back(L"%ProgramFiles%\\MariaDB\\MariaDB Connector C\\lib");
  patterns.push_back(L"%ProgramFiles%\\MariaDB\\MariaDB Connector C\\bin");
  patterns.push_back(L"%ProgramFiles%\\MariaDB *\\lib");
  patterns.push_back(L"%ProgramFiles%\\MariaDB *\\bin");
  patterns.push_back(L"%ProgramFiles%\\MySQL\\MySQL Connector C *\\lib");
  patterns.push_back(L"%ProgramFiles%\\MySQL\\MySQL Server *\\lib");
  patterns.push_back(L"%ProgramFiles%\\MySQL\\MySQL Server *\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\MariaDB\\MariaDB Connector C\\lib");
  patterns.push_back(L"%ProgramFiles(x86)%\\MariaDB\\MariaDB Connector C\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\MariaDB *\\lib");
  patterns.push_back(L"%ProgramFiles(x86)%\\MariaDB *\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\MySQL\\MySQL Server *\\lib");
  patterns.push_back(L"%ProgramFiles(x86)%\\MySQL\\MySQL Server *\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\MySQL\\MySQL Connector C *\\lib");
  patterns.push_back(L"C:\\msys64\\ucrt64\\bin");
  patterns.push_back(L"C:\\msys64\\mingw64\\bin");
  patterns.push_back(L"C:\\msys64\\mingw32\\bin");
  patterns.push_back(L"C:\\xampp\\mysql\\bin");
  patterns.push_back(L"%VCPKG_ROOT%\\installed\\x64-windows\\bin");
  patterns.push_back(L"%VCPKG_ROOT%\\installed\\x64-windows\\lib");
  std::vector<std::wstring> dirs = with_exe_dir(patterns);
  std::wstring dir;
  std::wstring full = find_first_in_dirs(dirs, names_from(names), &dir);
  if (!full.empty()) {
    set_env_if_unset("UVCPP_DB_MYSQL_LIBRARY", L"UVCPP_DB_MYSQL_LIBRARY", full);
    add_dir_to_path(dir);
    std::fprintf(stderr, "[winlibs] MySQL client: %s\n", wide_to_utf8(full).c_str());
  }
}

void discover_pgsql() {
  if (!get_env_wide(L"UVCPP_DB_PGSQL_LIBRARY").empty()) return;
  const wchar_t* names[] = {L"libpq.dll", nullptr};
  std::vector<std::wstring> patterns;
  patterns.push_back(L"%ProgramFiles%\\PostgreSQL\\*\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\PostgreSQL\\*\\bin");
  patterns.push_back(L"C:\\PostgreSQL\\*\\bin");
  patterns.push_back(L"C:\\msys64\\ucrt64\\bin");
  patterns.push_back(L"C:\\msys64\\mingw64\\bin");
  patterns.push_back(L"C:\\msys64\\mingw32\\bin");
  patterns.push_back(L"%VCPKG_ROOT%\\installed\\x64-windows\\bin");
  patterns.push_back(L"%VCPKG_ROOT%\\installed\\x64-windows\\debug\\bin");
  std::vector<std::wstring> dirs = with_exe_dir(patterns);
  std::wstring dir;
  std::wstring full = find_first_in_dirs(dirs, names_from(names), &dir);
  if (!full.empty()) {
    set_env_if_unset("UVCPP_DB_PGSQL_LIBRARY", L"UVCPP_DB_PGSQL_LIBRARY", full);
    add_dir_to_path(dir);
    std::fprintf(stderr, "[winlibs] PostgreSQL client: %s\n", wide_to_utf8(full).c_str());
  }
}

void discover_mongodb() {
  const wchar_t* mongoc_names[] = {L"mongoc-1.0.dll", L"libmongoc-1.0.dll",
                                   L"mongoc2.dll", L"libmongoc2.dll", nullptr};
  const wchar_t* bson_names[] = {L"bson-1.0.dll", L"libbson-1.0.dll",
                                 L"bson2.dll", L"libbson2.dll", nullptr};
  std::vector<std::wstring> patterns;
  patterns.push_back(L"%ProgramFiles%\\MongoDB\\Server\\*\\bin");
  patterns.push_back(L"%ProgramFiles%\\MongoDB\\mongo-c-driver\\bin");
  patterns.push_back(L"%ProgramFiles%\\MongoDB\\libmongoc\\bin");
  patterns.push_back(L"%ProgramFiles%\\mongo-c-driver\\bin");
  patterns.push_back(L"%ProgramFiles%\\libmongoc\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\MongoDB\\Server\\*\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\mongo-c-driver\\bin");
  patterns.push_back(L"C:\\mongo-c-driver\\bin");
  patterns.push_back(L"C:\\libmongoc\\bin");
  patterns.push_back(L"C:\\msys64\\ucrt64\\bin");
  patterns.push_back(L"C:\\msys64\\mingw64\\bin");
  patterns.push_back(L"C:\\msys64\\mingw32\\bin");
  patterns.push_back(L"%VCPKG_ROOT%\\installed\\x64-windows\\bin");
  patterns.push_back(L"%VCPKG_ROOT%\\installed\\x64-windows\\debug\\bin");
  std::vector<std::wstring> dirs = with_exe_dir(patterns);

  bool have_mongoc = !get_env_wide(L"UVCPP_DB_MONGOC_LIBRARY").empty();
  bool have_bson = !get_env_wide(L"UVCPP_DB_BSON_LIBRARY").empty();
  std::wstring mdir;
  std::wstring mfull;
  if (!have_mongoc) {
    mfull = find_first_in_dirs(dirs, names_from(mongoc_names), &mdir);
    if (!mfull.empty()) {
      set_env_if_unset("UVCPP_DB_MONGOC_LIBRARY", L"UVCPP_DB_MONGOC_LIBRARY", mfull);
      add_dir_to_path(mdir);
      std::fprintf(stderr, "[winlibs] MongoDB mongoc: %s\n", wide_to_utf8(mfull).c_str());
    }
  }
  if (!have_bson) {
    // 优先与 mongoc 同目录
    std::vector<std::wstring> bdirs;
    if (!mdir.empty()) bdirs.push_back(mdir);
    bdirs.insert(bdirs.end(), dirs.begin(), dirs.end());
    std::wstring bdir;
    std::wstring bfull = find_first_in_dirs(bdirs, names_from(bson_names), &bdir);
    if (!bfull.empty()) {
      set_env_if_unset("UVCPP_DB_BSON_LIBRARY", L"UVCPP_DB_BSON_LIBRARY", bfull);
      add_dir_to_path(bdir);
      std::fprintf(stderr, "[winlibs] MongoDB bson: %s\n", wide_to_utf8(bfull).c_str());
    }
  }
}

void append_oracle_registry_dirs(std::vector<std::wstring>* patterns) {
  struct Root { HKEY root; const wchar_t* path; };
  const Root roots[] = {{HKEY_LOCAL_MACHINE, L"SOFTWARE\\ORACLE"},
                        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\ORACLE"}};
  for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(roots[i].root, roots[i].path, 0,
                      KEY_READ | KEY_WOW64_64KEY, &hk) != ERROR_SUCCESS)
      continue;
    for (DWORD idx = 0;; ++idx) {
      wchar_t sub[256];
      DWORD len = static_cast<DWORD>(sizeof(sub) / sizeof(sub[0]));
      if (RegEnumKeyExW(hk, idx, sub, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
        break;
      HKEY k2 = nullptr;
      if (RegOpenKeyExW(hk, sub, 0, KEY_READ | KEY_WOW64_64KEY, &k2) == ERROR_SUCCESS) {
        wchar_t val[1024];
        DWORD type = 0, size = static_cast<DWORD>(sizeof(val));
        if (RegQueryValueExW(k2, L"ORACLE_HOME", nullptr, &type,
                             reinterpret_cast<BYTE*>(val), &size) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ)) {
          std::wstring home(val, size / sizeof(wchar_t));
          while (!home.empty() && home[home.size() - 1] == L'\0') home.erase(home.size() - 1);
          if (!home.empty()) patterns->push_back(home + L"\\bin");
        }
        RegCloseKey(k2);
      }
    }
    RegCloseKey(hk);
  }
}

void discover_oracle() {
  if (!get_env_wide(L"UVCPP_DB_ORACLE_LIBRARY").empty()) return;
  const wchar_t* names[] = {L"oci.dll", L"oraociei23.dll", L"oraociei21.dll",
                            L"oraociei19.dll", L"oraociei18.dll", L"oraociei12.dll",
                            L"oraociei11.dll", nullptr};
  std::vector<std::wstring> patterns;
  std::wstring oracle_home = get_env_wide(L"ORACLE_HOME");
  if (!oracle_home.empty()) patterns.push_back(oracle_home + L"\\bin");
  append_oracle_registry_dirs(&patterns);
  patterns.push_back(L"C:\\oracle\\*\\bin");
  patterns.push_back(L"C:\\oracle\\instantclient*");
  patterns.push_back(L"C:\\oracle\\instantclient*\\bin");
  patterns.push_back(L"C:\\instantclient*");
  patterns.push_back(L"C:\\instantclient*\\bin");
  patterns.push_back(L"%ProgramFiles%\\Oracle\\*\\bin");
  patterns.push_back(L"%ProgramFiles%\\Oracle\\Instant Client");
  patterns.push_back(L"%ProgramFiles%\\Oracle\\Instant Client\\*");
  patterns.push_back(L"%ProgramFiles%\\Oracle\\Instant Client\\*\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\Oracle\\*\\bin");
  patterns.push_back(L"%ProgramFiles(x86)%\\Oracle\\Instant Client\\*");
  patterns.push_back(L"%ProgramFiles(x86)%\\Oracle\\Instant Client\\*\\bin");
  patterns.push_back(L"C:\\app\\*\\product\\*\\dbhome*\\bin");
  std::vector<std::wstring> dirs = with_exe_dir(patterns);
  std::wstring dir;
  std::wstring full = find_first_in_dirs(dirs, names_from(names), &dir);
  if (!full.empty()) {
    set_env_if_unset("UVCPP_DB_ORACLE_LIBRARY", L"UVCPP_DB_ORACLE_LIBRARY", full);
    add_dir_to_path(dir);
    std::fprintf(stderr, "[winlibs] Oracle client: %s\n", wide_to_utf8(full).c_str());
  }
}

bool contains(const std::string& hay, const char* needle) {
  return hay.find(needle) != std::string::npos;
}

void append_guidance(std::string* msg, const std::string& text) {
  if (msg->find("Windows 配置指引") != std::string::npos) return;
  *msg += "\n\nWindows 配置指引：" + text;
}

}  // namespace

void win_discover_client_libraries() {
  discover_mysql();
  discover_pgsql();
  discover_mongodb();
  discover_oracle();
}

std::string win_augment_client_library_error(const std::string& msg) {
  std::string out = msg;
  if (contains(msg, "加载 MySQL 客户端库失败") ||
      (contains(msg, "MySQL 客户端库") && contains(msg, "缺少符号"))) {
    append_guidance(&out,
        "uvcat Windows 安装包已自带 libmariadb.dll（位于 uvcat.exe 同目录）。"
        "若仍报错，请确认该 DLL 未被杀毒软件隔离，或把 libmariadb.dll / libmysql.dll 放到 uvcat.exe 同目录；"
        "也可以设置环境变量 UVCPP_DB_MYSQL_LIBRARY 指向 DLL 的完整路径（例如 "
        "C:\\Program Files\\MariaDB 11.4\\lib\\libmariadb.dll），重启 uvcat 或服务后生效。"
        "官方下载：MySQL Connector/C https://dev.mysql.com/downloads/connector/c/ ；"
        "MariaDB Connector/C https://mariadb.com/downloads/connectors/connectors-data-access/c-connector/ 。"
        "只用 SQLite 可忽略此提示。");
  } else if (contains(msg, "加载 PostgreSQL 客户端库失败") ||
             (contains(msg, "PostgreSQL 客户端库") && contains(msg, "缺少符号"))) {
    append_guidance(&out,
        "uvcat Windows 安装包已自带 libpq.dll（位于 uvcat.exe 同目录，"
        "依赖同目录的 libssl-4-x64.dll/libcrypto-4-x64.dll/libintl-8.dll/libiconv-2.dll）。"
        "若仍报错，请确认这些 DLL 都在 uvcat.exe 同目录；也可以设置环境变量 UVCPP_DB_PGSQL_LIBRARY "
        "指向 libpq.dll 的完整路径（例如 C:\\Program Files\\PostgreSQL\\17\\bin\\libpq.dll），"
        "并把该 bin 目录加入 PATH 后重启 uvcat 或服务。"
        "官方下载：PostgreSQL Windows 安装包 https://www.postgresql.org/download/windows/ 。"
        "只用 SQLite 可忽略此提示。");
  } else if (contains(msg, "加载 MongoDB 客户端库失败") ||
             contains(msg, "加载 libbson 失败") ||
             contains(msg, "libmongoc") || contains(msg, "libbson")) {
    append_guidance(&out,
        "MongoDB 客户端库（libmongoc + libbson）需要系统已安装，Windows 安装包不随附。"
        "请安装 MongoDB C Driver，把 mongoc-1.0.dll、bson-1.0.dll 所在目录加入 PATH"
        "（或把它们放到 uvcat.exe 同目录），也可以设置环境变量 UVCPP_DB_MONGOC_LIBRARY 与 "
        "UVCPP_DB_BSON_LIBRARY 分别指向两个 DLL 的完整路径，重启 uvcat 或服务后生效。"
        "程序会自动搜索 C:\\Program Files\\MongoDB\\Server\\*\\bin、C:\\msys64\\mingw64\\bin 等目录。"
        "官方下载：https://github.com/mongodb/mongo-c-driver/releases ，文档：https://www.mongodb.com/docs/drivers/c/ 。");
  } else if (contains(msg, "加载 Oracle 客户端库") || contains(msg, "libclntsh") ||
             contains(msg, "oci.dll")) {
    append_guidance(&out,
        "Oracle 客户端需要系统已安装 Oracle Instant Client（Basic 或 Basic Light），Windows 安装包不随附。"
        "请把 oci.dll 所在目录加入 PATH（或放到 uvcat.exe 同目录），也可以设置环境变量 UVCPP_DB_ORACLE_LIBRARY "
        "指向 oci.dll 的完整路径；如使用 tnsnames.ora，请设置 TNS_ADMIN 指向其所在目录，重启 uvcat 或服务后生效。"
        "程序会自动搜索 ORACLE_HOME\\bin、C:\\oracle\\*\\bin、C:\\instantclient* 等目录。"
        "官方下载：https://www.oracle.com/database/technologies/instant-client/downloads.html 。");
  } else if (contains(msg, "OracleODBC") || contains(msg, "Oracle") ||
             contains(msg, "ODBC 连接失败")) {
    if (contains(msg, "SQL Server") || contains(msg, "sqlsrv") ||
        contains(msg, "msodbcsql")) {
      append_guidance(&out,
          "SQL Server 通过 Windows 系统 ODBC 驱动访问，Windows 安装包不随附驱动。"
          "请安装 Microsoft ODBC Driver 18 或 17 for SQL Server，并在 Windows「ODBC 数据源管理器」中确认驱动已注册；"
          "安装后重启 uvcat 或服务。下载：https://learn.microsoft.com/sql/connect/odbc/download-odbc-driver-for-sql-server 。"
          "如需使用其他 ODBC 驱动管理器，可设置环境变量 UVCPP_DB_ODBC_LIBRARY 指向其 DLL。");
    } else {
      append_guidance(&out,
          "Oracle 在 Windows 上通过系统 ODBC 驱动访问，Windows 安装包不随附 Oracle 客户端或 ODBC 驱动。"
          "请安装 Oracle Instant Client（Basic 或 Basic Light，并安装对应版本的 ODBC 补充包 / Oracle ODBC Driver），"
          "在 Windows「ODBC 数据源管理器」中确认驱动已注册（连接串默认 Driver=OracleODBC23 对应 Instant Client 23，"
          "也可在连接配置中把驱动名改为已安装版本，例如 OracleODBC19 / OracleODBC21）。"
          "也可以把 Oracle Instant Client 解压到 C:\\oracle\\instantclient* 并加入 PATH；安装后重启 uvcat 或服务。"
          "官方下载：https://www.oracle.com/database/technologies/instant-client/downloads.html 。");
    }
  } else if (contains(msg, "ODBC") || contains(msg, "odbc") ||
             contains(msg, "IM002") || contains(msg, "SQL Server")) {
    append_guidance(&out,
        "SQL Server 通过 Windows 系统 ODBC 驱动访问，Windows 安装包不随附驱动。"
        "请安装 Microsoft ODBC Driver 18 或 17 for SQL Server，并在 Windows「ODBC 数据源管理器」中确认驱动已注册；"
        "安装后重启 uvcat 或服务。下载：https://learn.microsoft.com/sql/connect/odbc/download-odbc-driver-for-sql-server 。"
        "如需使用其他 ODBC 驱动管理器，可设置环境变量 UVCPP_DB_ODBC_LIBRARY 指向其 DLL。");
  }
  return out;
}

}  // namespace uvcat
