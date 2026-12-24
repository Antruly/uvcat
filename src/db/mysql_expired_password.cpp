/**
 * MySQL / MariaDB 过期密码修改辅助实现。
 *
 * 这里刻意不 include mysql.h，也不依赖 libuvcpp 内部私有头：只按 C ABI
 * 动态查找几个用到的符号。Windows 下 MySQL C API 使用 __stdcall 调用约定，
 * 函数指针必须带上同样的调用约定（x64 上编译器会忽略，32 位构建则必需）。
 */
#include "uvcat/db/mysql_expired_password.h"

#include <cstddef>
#include <cstdio>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

// 与 mysql.h 里的 `typedef struct MYSQL MYSQL;` 对应的不透明类型。
// 用独立标签名避免在未包含 mysql.h 的编译单元里和真实结构标签冲突。
struct UvcatMysqlOpaque;
typedef UvcatMysqlOpaque UvcatMysql;

#if defined(_WIN32)
#define UVCAT_MYSQL_STDCALL __stdcall
#else
#define UVCAT_MYSQL_STDCALL
#endif

typedef UvcatMysql* (UVCAT_MYSQL_STDCALL* UvcatMysqlInitFn)(UvcatMysql*);
typedef UvcatMysql* (UVCAT_MYSQL_STDCALL* UvcatMysqlRealConnectFn)(
    UvcatMysql*, const char*, const char*, const char*, const char*,
    unsigned int, const char*, unsigned long);
typedef const char* (UVCAT_MYSQL_STDCALL* UvcatMysqlErrorFn)(UvcatMysql*);
typedef int (UVCAT_MYSQL_STDCALL* UvcatMysqlQueryFn)(UvcatMysql*, const char*);
typedef void (UVCAT_MYSQL_STDCALL* UvcatMysqlCloseFn)(UvcatMysql*);
typedef unsigned long (UVCAT_MYSQL_STDCALL* UvcatMysqlEscapeFn)(
    UvcatMysql*, char*, const char*, unsigned long);
typedef int (UVCAT_MYSQL_STDCALL* UvcatMysqlOptionsFn)(UvcatMysql*, int,
                                                       const void*);

namespace uvcat {
namespace {

// CLIENT_CAN_HANDLE_EXPIRED_PASSWORDS（mysql_com.h）
const unsigned long kClientCanHandleExpiredPasswords = 1UL << 22;
// MYSQL_OPT_CONNECT_TIMEOUT（enum mysql_option 第一项）
const int kMysqlOptConnectTimeout = 0;
const unsigned int kConnectTimeoutSeconds = 10;

struct MysqlApi {
  UvcatMysqlInitFn init;
  UvcatMysqlRealConnectFn real_connect;
  UvcatMysqlErrorFn error;
  UvcatMysqlQueryFn query;
  UvcatMysqlCloseFn close;
  UvcatMysqlEscapeFn real_escape_string;
  UvcatMysqlOptionsFn options;
  bool ready;
  std::string load_error;

  MysqlApi()
      : init(nullptr),
        real_connect(nullptr),
        error(nullptr),
        query(nullptr),
        close(nullptr),
        real_escape_string(nullptr),
        options(nullptr),
        ready(false) {}
};

#if defined(_WIN32)

std::wstring exe_dir_w() {
  wchar_t buf[4096];
  DWORD n = ::GetModuleFileNameW(nullptr, buf,
                                 static_cast<DWORD>(sizeof(buf) /
                                                    sizeof(buf[0])));
  if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return std::wstring();
  std::wstring p(buf, n);
  const size_t pos = p.find_last_of(L"\\/");
  if (pos == std::wstring::npos) return std::wstring();
  return p.substr(0, pos);
}

void* open_windows_library() {
  const wchar_t* names[] = {L"libmariadb.dll", L"libmysql.dll",
                            L"mysqlclient.dll", nullptr};
  // 优先复用进程里已经加载的那份（libuvcpp 可能已经打开过同一 DLL）。
  for (int i = 0; names[i]; ++i) {
    HMODULE h = ::GetModuleHandleW(names[i]);
    if (h) return reinterpret_cast<void*>(h);
  }
  const std::wstring dir = exe_dir_w();
  if (!dir.empty()) {
    for (int i = 0; names[i]; ++i) {
      const std::wstring full = dir + L"\\" + names[i];
      HMODULE h = ::LoadLibraryExW(full.c_str(), nullptr,
                                   LOAD_WITH_ALTERED_SEARCH_PATH);
      if (h) return reinterpret_cast<void*>(h);
    }
  }
  for (int i = 0; names[i]; ++i) {
    HMODULE h = ::LoadLibraryW(names[i]);
    if (h) return reinterpret_cast<void*>(h);
  }
  return nullptr;
}

void* lookup_symbol(void* handle, const char* name) {
  if (!handle) return nullptr;
  return reinterpret_cast<void*>(
      ::GetProcAddress(reinterpret_cast<HMODULE>(handle), name));
}

#else  // POSIX

void* open_posix_library() {
  const char* names[] = {"libmysqlclient.so.21", "libmysqlclient.so",
                         "libmariadb.so.3", nullptr};
  for (int i = 0; names[i]; ++i) {
    ::dlerror();
    void* h = ::dlopen(names[i], RTLD_LAZY | RTLD_GLOBAL);
    if (h) return h;
    (void)::dlerror();
  }
  return nullptr;
}

void* lookup_symbol(void* handle, const char* name) {
  if (handle) {
    ::dlerror();
    void* p = ::dlsym(handle, name);
    if (p) {
      (void)::dlerror();
      return p;
    }
    (void)::dlerror();
  }
  ::dlerror();
  void* p = ::dlsym(RTLD_DEFAULT, name);
  (void)::dlerror();
  return p;
}

#endif

MysqlApi load_api() {
  MysqlApi api;
  void* handle = nullptr;
#if defined(_WIN32)
  handle = open_windows_library();
#else
  handle = open_posix_library();
#endif

  const char* missing = nullptr;
  auto bind = [&](const char* name) -> void* {
    void* p = lookup_symbol(handle, name);
    if (!p && !missing) missing = name;
    return p;
  };
  api.init = reinterpret_cast<UvcatMysqlInitFn>(bind("mysql_init"));
  api.real_connect = reinterpret_cast<UvcatMysqlRealConnectFn>(
      bind("mysql_real_connect"));
  api.error = reinterpret_cast<UvcatMysqlErrorFn>(bind("mysql_error"));
  api.query = reinterpret_cast<UvcatMysqlQueryFn>(bind("mysql_query"));
  api.close = reinterpret_cast<UvcatMysqlCloseFn>(bind("mysql_close"));
  // 可选符号：拿不到时用手工转义 / 跳过超时设置。
  api.options = reinterpret_cast<UvcatMysqlOptionsFn>(
      lookup_symbol(handle, "mysql_options"));
  api.real_escape_string = reinterpret_cast<UvcatMysqlEscapeFn>(
      lookup_symbol(handle, "mysql_real_escape_string"));

  if (missing) {
    api.load_error = std::string("无法加载 MySQL 客户端库（缺少符号 ") +
                     missing + "）";
    return api;
  }
  api.ready = true;
  return api;
}

const MysqlApi& mysql_api() {
  static const MysqlApi api = load_api();
  return api;
}

std::string redact_secret(std::string text, const std::string& secret) {
  if (secret.empty()) return text;
  const std::string marker = "***";
  const bool marker_contains_secret = marker.find(secret) != std::string::npos;
  size_t pos = 0;
  while ((pos = text.find(secret, pos)) != std::string::npos) {
    if (marker_contains_secret) {
      text.erase(pos, secret.size());
    } else {
      text.replace(pos, secret.size(), marker);
      pos += marker.size();
    }
  }
  return text;
}

std::string escape_sql_string(const MysqlApi& api, UvcatMysql* conn,
                              const std::string& in) {
  if (api.real_escape_string) {
    std::string out(in.size() * 2 + 1, '\0');
    const unsigned long n = api.real_escape_string(
        conn, &out[0], in.data(), static_cast<unsigned long>(in.size()));
    out.resize(static_cast<size_t>(n));
    return out;
  }
  std::string out;
  out.reserve(in.size() * 2);
  for (size_t i = 0; i < in.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\'': out += "\\'"; break;
      case '\0': out += "\\0"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case 0x1a: out += "\\Z"; break;
      case '"': out += "\\\""; break;
      default: out.push_back(static_cast<char>(c)); break;
    }
  }
  return out;
}

std::string mysql_error_text(const MysqlApi& api, UvcatMysql* conn,
                             const char* fallback) {
  const char* e = api.error ? api.error(conn) : nullptr;
  return (e && *e) ? std::string(e) : std::string(fallback);
}

}  // namespace

bool change_mysql_expired_password(const std::string& host, uint16_t port,
                                   const std::string& user,
                                   const std::string& old_password,
                                   const std::string& new_password,
                                   std::string* err) {
  if (new_password.empty()) {
    if (err) *err = "新密码不能为空";
    return false;
  }
  const std::string use_host = host.empty() ? std::string("127.0.0.1") : host;
  const unsigned int use_port = port ? static_cast<unsigned int>(port) : 3306u;

  const MysqlApi& api = mysql_api();
  if (!api.ready) {
    if (err) {
      *err = api.load_error.empty() ? std::string("无法加载 MySQL 客户端库")
                                    : api.load_error;
    }
    return false;
  }

  UvcatMysql* conn = api.init(nullptr);
  if (!conn) {
    if (err) *err = "mysql_init 失败（内存不足）";
    return false;
  }
  if (api.options) {
    unsigned int timeout = kConnectTimeoutSeconds;
    api.options(conn, kMysqlOptConnectTimeout, &timeout);
  }
  UvcatMysql* connected = api.real_connect(
      conn, use_host.c_str(), user.c_str(), old_password.c_str(), nullptr,
      use_port, nullptr, kClientCanHandleExpiredPasswords);
  if (!connected) {
    std::string msg = mysql_error_text(api, conn, "连接 MySQL 失败");
    api.close(conn);
    msg = redact_secret(msg, new_password);
    msg = redact_secret(msg, old_password);
    if (err) *err = msg;
    return false;
  }

  const std::string escaped =
      escape_sql_string(api, conn, new_password);
  const std::string alter_sql =
      "ALTER USER USER() IDENTIFIED BY '" + escaped + "'";
  if (api.query(conn, alter_sql.c_str()) == 0) {
    api.close(conn);
    return true;
  }
  const std::string set_sql = "SET PASSWORD = '" + escaped + "'";
  if (api.query(conn, set_sql.c_str()) == 0) {
    api.close(conn);
    return true;
  }

  std::string msg = mysql_error_text(api, conn, "修改密码失败");
  api.close(conn);
  msg = redact_secret(msg, new_password);
  msg = redact_secret(msg, old_password);
  if (err) *err = msg;
  return false;
}

}  // namespace uvcat
