// Windows Service Control Manager integration for uvcat:
//   uvcat.exe --service-install [--port N] [--bind ADDR] [--web-root DIR] [--data-dir DIR]
//   uvcat.exe --service-uninstall [--data-dir DIR]
//   uvcat.exe --service-run [same runtime options as the console mode]
//
// Only compiled on Windows (_WIN32). Uses the classic SCM APIs available on
// Windows 7 SP1 (advapi32): OpenSCManagerW / CreateServiceW / OpenServiceW /
// ChangeServiceConfigW / ChangeServiceConfig2W / StartServiceW / ControlService /
// QueryServiceStatus / DeleteService / RegisterServiceCtrlHandlerExW /
// StartServiceCtrlDispatcherW.
#ifdef _WIN32

#include "uvcat/winservice.h"

#include "uvcat/config.h"
#include "uvcat/fs_compat.h"
#include "uvcat/server.h"
#include "uvcat/server_settings.h"
#include "uvcat/win_client_libs.h"

#include <windows.h>
#include <winsvc.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace uvcat {
namespace {

const wchar_t kServiceName[] = L"uvcat";
const wchar_t kServiceDisplayName[] = L"uvcat";
const wchar_t kServiceDescription[] =
    L"uvcat 本地多数据库管理服务（HTTP API + Web UI，默认 http://127.0.0.1:8730/）";

std::atomic<bool> g_service_stop{false};
AppConfig g_service_cfg;
bool g_service_cfg_ready = false;

SERVICE_STATUS_HANDLE g_status_handle = nullptr;
SERVICE_STATUS g_status;
FILE* g_service_log = nullptr;

// ---------------------------------------------------------------------------
// Small string / path helpers (ANSI argv <-> wide SCM / filesystem paths)
// ---------------------------------------------------------------------------

std::wstring to_wide(const std::string& s, UINT codepage = CP_ACP) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(codepage, 0, s.c_str(),
                                    static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return std::wstring();
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(codepage, 0, s.c_str(), static_cast<int>(s.size()),
                      &out[0], n);
  return out;
}

std::string wide_to_utf8(const std::wstring& w) {
  if (w.empty()) return std::string();
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(),
                                    static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
  if (n <= 0) return std::string();
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                      &out[0], n, nullptr, nullptr);
  return out;
}

std::string self_exe_path() {
  char buf[MAX_PATH * 4];
  const DWORD n = GetModuleFileNameA(nullptr, buf, sizeof(buf) - 1);
  if (n == 0 || n >= sizeof(buf)) return std::string();
  buf[n] = '\0';
  return std::string(buf, n);
}

std::string full_path_a(const std::string& p) {
  if (p.empty()) return p;
  char buf[4096];
  const DWORD n = GetFullPathNameA(p.c_str(), sizeof(buf), buf, nullptr);
  if (n == 0 || n >= sizeof(buf)) return p;
  return std::string(buf, n);
}

std::string dir_name(const std::string& p) {
  const size_t pos = p.find_last_of("\\/");
  if (pos == std::string::npos) return std::string(".");
  if (pos == 2 && p.size() > 2 && p[1] == ':') return p.substr(0, 3);
  return p.substr(0, pos);
}

std::string join_path(const std::string& dir, const char* leaf) {
  if (dir.empty()) return std::string(leaf);
  const char last = dir[dir.size() - 1];
  if (last == '\\' || last == '/') return dir + leaf;
  return dir + "\\" + leaf;
}

std::string win_error_text(DWORD code) {
  wchar_t* buf = nullptr;
  const DWORD n = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
  std::string msg;
  if (n && buf) msg = wide_to_utf8(std::wstring(buf, n));
  if (buf) LocalFree(buf);
  while (!msg.empty() &&
         (msg[msg.size() - 1] == '\r' || msg[msg.size() - 1] == '\n' ||
          msg[msg.size() - 1] == ' ')) {
    msg.erase(msg.size() - 1);
  }
  if (msg.empty()) msg = "未知错误";
  return msg;
}

bool create_dir_recursive_w(const std::wstring& path) {
  if (path.empty()) return false;
  std::wstring work = path;
  for (size_t i = 0; i < work.size(); ++i) {
    if (work[i] == L'/') work[i] = L'\\';
  }
  while (work.size() > 3 &&
         (work[work.size() - 1] == L'\\' || work[work.size() - 1] == L'/')) {
    work.erase(work.size() - 1);
  }
  const DWORD attr = GetFileAttributesW(work.c_str());
  if (attr != INVALID_FILE_ATTRIBUTES &&
      (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return true;
  }
  const size_t pos = work.find_last_of(L"\\");
  if (pos != std::wstring::npos && pos > 2) {
    if (!create_dir_recursive_w(work.substr(0, pos))) return false;
  }
  if (CreateDirectoryW(work.c_str(), nullptr)) return true;
  const DWORD err = GetLastError();
  if (err == ERROR_ALREADY_EXISTS) {
    const DWORD a2 = GetFileAttributesW(work.c_str());
    return a2 != INVALID_FILE_ATTRIBUTES &&
           (a2 & FILE_ATTRIBUTE_DIRECTORY) != 0;
  }
  return false;
}

bool ensure_dir_utf8(const std::string& dir) {
  const std::wstring w = to_wide(full_path_a(dir));
  if (w.empty()) return false;
  return create_dir_recursive_w(w);
}

// ---------------------------------------------------------------------------
// Logging: console commands print to stderr (+ optional file); service mode
// redirects stdout/stderr to <data-dir>\service.log and never relies on a
// console being attached.
// ---------------------------------------------------------------------------

void write_log_line(FILE* f, const char* fmt, va_list ap) {
  if (!f) return;
  char msg[3800];
  std::vsnprintf(msg, sizeof msg, fmt, ap);
  SYSTEMTIME st;
  GetLocalTime(&st);
  char line[4096];
  const int n = std::snprintf(
      line, sizeof line, "[%04u-%02u-%02u %02u:%02u:%02u] %s\n", st.wYear,
      st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, msg);
  if (n <= 0) return;
  const size_t len = static_cast<size_t>(n) < sizeof line
                         ? static_cast<size_t>(n)
                         : sizeof line - 1;
  std::fwrite(line, 1, len, f);
  std::fflush(f);
}

void log_to(FILE* f, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  write_log_line(f, fmt, ap);
  va_end(ap);
}

void service_log(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  write_log_line(g_service_log ? g_service_log : stderr, fmt, ap);
  va_end(ap);
}

void redirect_to_log(const std::string& log_path) {
  // Keep a single FILE stream for the log: two independent append handles on
  // Windows can overwrite each other's bytes. stdout is discarded; service
  // lifecycle lines and server diagnostics on stderr go to service.log.
  FILE* err = std::freopen(log_path.c_str(), "a", stderr);
  if (!err) {
    FILE* nul = std::freopen("NUL", "w", stderr);
    (void)nul;
  } else {
    std::setvbuf(stderr, nullptr, _IONBF, 0);
  }
  g_service_log = stderr;
  FILE* out = std::freopen("NUL", "w", stdout);
  (void)out;
}

void redirect_to_nul() {
  FILE* in = std::freopen("NUL", "r", stdin);
  (void)in;
  FILE* out = std::freopen("NUL", "w", stdout);
  (void)out;
  FILE* err = std::freopen("NUL", "w", stderr);
  (void)err;
}

// ---------------------------------------------------------------------------
// CLI option parsing for --service-install / --service-uninstall
// ---------------------------------------------------------------------------

struct ServiceSetupOptions {
  uint16_t port = 8730;
  std::string bind = "127.0.0.1";
  std::string web_root;
  std::string data_dir;
  bool data_dir_set = false;
};

bool parse_service_options(int argc, char** argv, ServiceSetupOptions* opt,
                           std::string* err) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--service-install" || a == "--service-uninstall" ||
        a == "--service-run") {
      continue;
    }
    if (a == "--port" || a == "--bind" || a == "--web-root" ||
        a == "--data-dir") {
      if (i + 1 >= argc) {
        *err = a + " 缺少参数值";
        return false;
      }
      const std::string v = argv[++i];
      if (a == "--port") {
        char* end = nullptr;
        const unsigned long p = std::strtoul(v.c_str(), &end, 10);
        if (v.empty() || !end || *end != '\0' || p < 1 || p > 65535) {
          *err = "--port 参数非法: " + v;
          return false;
        }
        opt->port = static_cast<uint16_t>(p);
      } else if (a == "--bind") {
        if (v.empty()) {
          *err = "--bind 不能为空";
          return false;
        }
        opt->bind = v;
      } else if (a == "--web-root") {
        opt->web_root = v;
      } else {
        opt->data_dir = v;
        opt->data_dir_set = true;
      }
      continue;
    }
    *err = "未知参数: " + a;
    return false;
  }
  return true;
}

std::string default_service_data_dir() {
  const char* pd = std::getenv("ProgramData");
  if (pd && *pd) return join_path(pd, "uvcat");
  const std::string exe = self_exe_path();
  if (!exe.empty()) return join_path(dir_name(exe), "data");
  return "data";
}

// ---------------------------------------------------------------------------
// --service-install
// ---------------------------------------------------------------------------

int run_service_install(int argc, char** argv) {
  ServiceSetupOptions opt;
  std::string err;
  if (!parse_service_options(argc, argv, &opt, &err)) {
    std::fprintf(stderr, "uvcat: --service-install: %s\n", err.c_str());
    return 2;
  }

  const std::string exe = self_exe_path();
  if (exe.empty()) {
    std::fprintf(stderr, "uvcat: --service-install: 无法获取当前可执行文件路径\n");
    return 1;
  }
  if (opt.web_root.empty()) opt.web_root = join_path(dir_name(exe), "web");
  opt.web_root = full_path_a(opt.web_root);
  if (!opt.data_dir_set || opt.data_dir.empty()) {
    opt.data_dir = default_service_data_dir();
  }
  opt.data_dir = full_path_a(opt.data_dir);

  ensure_dir_utf8(opt.data_dir);
  const std::string log_path = join_path(opt.data_dir, "service-setup.log");
  FILE* log_file = std::fopen(log_path.c_str(), "a");
  auto emit = [&](const char* fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "%s\n", msg);
    std::fflush(stderr);
    if (log_file) {
      SYSTEMTIME st;
      GetLocalTime(&st);
      std::fprintf(log_file, "[%04u-%02u-%02u %02u:%02u:%02u] %s\n", st.wYear,
                   st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, msg);
      std::fflush(log_file);
    }
  };
  auto close_log = [&]() {
    if (log_file) {
      std::fclose(log_file);
      log_file = nullptr;
    }
  };

  emit("--service-install: exe=%s port=%u bind=%s web-root=%s data-dir=%s",
       exe.c_str(), static_cast<unsigned>(opt.port), opt.bind.c_str(),
       opt.web_root.c_str(), opt.data_dir.c_str());

  const DWORD web_attr = GetFileAttributesA(opt.web_root.c_str());
  if (web_attr == INVALID_FILE_ATTRIBUTES ||
      (web_attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    emit("错误: web-root 目录不存在: %s", opt.web_root.c_str());
    close_log();
    return 1;
  }
  if (!ensure_dir_utf8(opt.data_dir)) {
    const DWORD e = GetLastError();
    emit("错误: 无法创建数据目录 %s（Win32 错误码 %lu: %s）",
         opt.data_dir.c_str(), static_cast<unsigned long>(e),
         win_error_text(e).c_str());
    close_log();
    return 1;
  }

  if (!valid_bind_address(opt.bind)) {
    emit("错误: --bind 参数非法: %s", opt.bind.c_str());
    close_log();
    return 1;
  }
  // 初始监听设置写入 server_settings.json（仅当文件不存在，避免覆盖用户已保存的配置）；
  // 服务 ImagePath 不再固定 --port/--bind，之后修改监听地址重启服务即可生效。
  {
    ServerSettingsStore store(opt.data_dir);
    if (!uvcat::fs::exists(store.path())) {
      ServerSettings init;
      init.bind = opt.bind;
      init.port = static_cast<int>(opt.port);
      std::string serr;
      if (!store.set(init, &serr)) {
        emit("错误: 写入初始监听设置失败: %s", serr.c_str());
        close_log();
        return 1;
      }
      emit("已写入初始监听设置: bind=%s port=%u (%s)", init.bind.c_str(),
           static_cast<unsigned>(init.port), store.path().c_str());
    }
  }
  const std::string image =
      "\"" + exe + "\" --service-run --web-root \"" + opt.web_root +
      "\" --data-dir \"" + opt.data_dir + "\"";
  const std::wstring image_w = to_wide(image);
  emit("%s", ("服务 ImagePath: " + image).c_str());

  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  if (!scm) {
    const DWORD e = GetLastError();
    if (e == ERROR_ACCESS_DENIED) {
      emit("错误: 需要管理员权限才能安装 Windows 服务（请以管理员身份运行或通过 UAC 提权；Win32 错误码 %lu）",
           static_cast<unsigned long>(e));
    } else {
      emit("错误: 无法打开服务管理器（Win32 错误码 %lu: %s）",
           static_cast<unsigned long>(e), win_error_text(e).c_str());
    }
    close_log();
    return 1;
  }

  SC_HANDLE svc = CreateServiceW(
      scm, kServiceName, kServiceDisplayName, SERVICE_ALL_ACCESS,
      SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
      image_w.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
  if (!svc) {
    const DWORD e = GetLastError();
    if (e == ERROR_SERVICE_EXISTS) {
      emit("服务 uvcat 已存在，更新服务配置");
      svc = OpenServiceW(scm, kServiceName, SERVICE_ALL_ACCESS);
      if (!svc) {
        const DWORD oe = GetLastError();
        emit("错误: 无法打开已存在的服务 uvcat（Win32 错误码 %lu: %s）",
             static_cast<unsigned long>(oe), win_error_text(oe).c_str());
        CloseServiceHandle(scm);
        close_log();
        return 1;
      }
      if (!ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_AUTO_START,
                                SERVICE_ERROR_NORMAL, image_w.c_str(), nullptr,
                                nullptr, nullptr, nullptr, nullptr,
                                kServiceDisplayName)) {
        const DWORD ce = GetLastError();
        emit("错误: 更新服务配置失败（Win32 错误码 %lu: %s）",
             static_cast<unsigned long>(ce), win_error_text(ce).c_str());
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        close_log();
        return 1;
      }
    } else {
      emit("错误: 创建服务失败（Win32 错误码 %lu: %s）",
           static_cast<unsigned long>(e), win_error_text(e).c_str());
      CloseServiceHandle(scm);
      close_log();
      return 1;
    }
  } else {
    emit("已创建服务 uvcat（自动启动）");
  }

  // Description + failure actions (restart after 5s, reset counter daily).
  SERVICE_DESCRIPTIONW desc;
  desc.lpDescription = const_cast<wchar_t*>(kServiceDescription);
  if (!ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc)) {
    const DWORD e = GetLastError();
    emit("错误: 设置服务描述失败（Win32 错误码 %lu: %s）",
         static_cast<unsigned long>(e), win_error_text(e).c_str());
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    close_log();
    return 1;
  }
  SC_ACTION action;
  action.Type = SC_ACTION_RESTART;
  action.Delay = 5000;
  SERVICE_FAILURE_ACTIONSW failure;
  std::memset(&failure, 0, sizeof failure);
  failure.dwResetPeriod = 86400;
  failure.cActions = 1;
  failure.lpsaActions = &action;
  if (!ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &failure)) {
    const DWORD e = GetLastError();
    emit("错误: 设置服务失败恢复策略失败（Win32 错误码 %lu: %s）",
         static_cast<unsigned long>(e), win_error_text(e).c_str());
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    close_log();
    return 1;
  }
  emit("已设置服务描述与失败恢复策略（异常退出 5 秒后自动重启）");

  // If an old instance is running, stop it first so the new ImagePath applies.
  SERVICE_STATUS st;
  std::memset(&st, 0, sizeof st);
  if (!QueryServiceStatus(svc, &st)) {
    const DWORD e = GetLastError();
    emit("错误: 查询服务状态失败（Win32 错误码 %lu: %s）",
         static_cast<unsigned long>(e), win_error_text(e).c_str());
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    close_log();
    return 1;
  }
  if (st.dwCurrentState != SERVICE_STOPPED) {
    if (st.dwCurrentState != SERVICE_STOP_PENDING) {
      SERVICE_STATUS st_stop;
      std::memset(&st_stop, 0, sizeof st_stop);
      if (!ControlService(svc, SERVICE_CONTROL_STOP, &st_stop)) {
        const DWORD e = GetLastError();
        if (e != ERROR_SERVICE_NOT_ACTIVE &&
            e != ERROR_SERVICE_CANNOT_ACCEPT_CTRL) {
          emit("错误: 停止旧服务失败（Win32 错误码 %lu: %s）",
               static_cast<unsigned long>(e), win_error_text(e).c_str());
          CloseServiceHandle(svc);
          CloseServiceHandle(scm);
          close_log();
          return 1;
        }
      }
    }
    bool stopped = false;
    for (int i = 0; i < 100; ++i) {
      if (QueryServiceStatus(svc, &st) &&
          st.dwCurrentState == SERVICE_STOPPED) {
        stopped = true;
        break;
      }
      Sleep(200);
    }
    if (!stopped) {
      emit("错误: 等待旧服务停止超时（20 秒）");
      CloseServiceHandle(svc);
      CloseServiceHandle(scm);
      close_log();
      return 1;
    }
  }

  if (!StartServiceW(svc, 0, nullptr)) {
    const DWORD e = GetLastError();
    if (e != ERROR_SERVICE_ALREADY_RUNNING) {
      emit("错误: 启动服务失败（Win32 错误码 %lu: %s）",
           static_cast<unsigned long>(e), win_error_text(e).c_str());
      CloseServiceHandle(svc);
      CloseServiceHandle(scm);
      close_log();
      return 1;
    }
  }

  bool running = false;
  DWORD stop_code = 0;
  for (int i = 0; i < 100; ++i) {
    if (!QueryServiceStatus(svc, &st)) {
      const DWORD e = GetLastError();
      emit("错误: 查询服务启动状态失败（Win32 错误码 %lu: %s）",
           static_cast<unsigned long>(e), win_error_text(e).c_str());
      CloseServiceHandle(svc);
      CloseServiceHandle(scm);
      close_log();
      return 1;
    }
    if (st.dwCurrentState == SERVICE_RUNNING) {
      running = true;
      break;
    }
    if (st.dwCurrentState == SERVICE_STOPPED) {
      stop_code = st.dwWin32ExitCode == ERROR_SERVICE_SPECIFIC_ERROR
                      ? st.dwServiceSpecificExitCode
                      : st.dwWin32ExitCode;
      break;
    }
    Sleep(200);
  }
  CloseServiceHandle(svc);
  CloseServiceHandle(scm);

  if (!running) {
    if (stop_code != 0) {
      emit("错误: uvcat 服务启动后立即停止（退出码 %lu），请查看 %s 与 %s",
           static_cast<unsigned long>(stop_code),
           join_path(opt.data_dir, "service.log").c_str(), log_path.c_str());
    } else {
      emit("错误: 等待 uvcat 服务进入 RUNNING 状态超时（20 秒），请查看 %s",
           join_path(opt.data_dir, "service.log").c_str());
    }
    close_log();
    return 1;
  }

  emit("成功: uvcat 服务已安装并启动（开机自动启动，异常退出 5 秒后自动重启）");
  emit("访问地址: http://127.0.0.1:%u/  数据目录: %s",
       static_cast<unsigned>(opt.port), opt.data_dir.c_str());
  emit("服务日志: %s", join_path(opt.data_dir, "service.log").c_str());
  close_log();
  return 0;
}

// ---------------------------------------------------------------------------
// --service-uninstall
// ---------------------------------------------------------------------------

int run_service_uninstall(int argc, char** argv) {
  ServiceSetupOptions opt;
  std::string err;
  if (!parse_service_options(argc, argv, &opt, &err)) {
    std::fprintf(stderr, "uvcat: --service-uninstall: %s\n", err.c_str());
    return 2;
  }
  if (!opt.data_dir_set || opt.data_dir.empty()) {
    opt.data_dir = default_service_data_dir();
  }
  opt.data_dir = full_path_a(opt.data_dir);
  const std::string log_path = join_path(opt.data_dir, "service-setup.log");
  ensure_dir_utf8(opt.data_dir);
  FILE* log_file = std::fopen(log_path.c_str(), "a");
  auto emit = [&](const char* fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "%s\n", msg);
    std::fflush(stderr);
    if (log_file) {
      SYSTEMTIME st;
      GetLocalTime(&st);
      std::fprintf(log_file, "[%04u-%02u-%02u %02u:%02u:%02u] %s\n", st.wYear,
                   st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, msg);
      std::fflush(log_file);
    }
  };
  auto close_log = [&]() {
    if (log_file) {
      std::fclose(log_file);
      log_file = nullptr;
    }
  };

  emit("--service-uninstall: data-dir=%s", opt.data_dir.c_str());

  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  if (!scm) {
    const DWORD e = GetLastError();
    if (e == ERROR_ACCESS_DENIED) {
      emit("错误: 需要管理员权限才能卸载 Windows 服务（请以管理员身份运行或通过 UAC 提权；Win32 错误码 %lu）",
           static_cast<unsigned long>(e));
    } else {
      emit("错误: 无法打开服务管理器（Win32 错误码 %lu: %s）",
           static_cast<unsigned long>(e), win_error_text(e).c_str());
    }
    close_log();
    return 1;
  }

  SC_HANDLE svc = OpenServiceW(
      scm, kServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
  if (!svc) {
    const DWORD e = GetLastError();
    if (e == ERROR_SERVICE_DOES_NOT_EXIST) {
      emit("服务 uvcat 未安装，无需卸载");
      CloseServiceHandle(scm);
      close_log();
      return 0;
    }
    if (e == ERROR_ACCESS_DENIED) {
      emit("错误: 需要管理员权限才能卸载 Windows 服务（Win32 错误码 %lu）",
           static_cast<unsigned long>(e));
    } else {
      emit("错误: 无法打开服务 uvcat（Win32 错误码 %lu: %s）",
           static_cast<unsigned long>(e), win_error_text(e).c_str());
    }
    CloseServiceHandle(scm);
    close_log();
    return 1;
  }

  SERVICE_STATUS st;
  std::memset(&st, 0, sizeof st);
  if (!QueryServiceStatus(svc, &st)) {
    const DWORD e = GetLastError();
    emit("错误: 查询服务状态失败（Win32 错误码 %lu: %s）",
         static_cast<unsigned long>(e), win_error_text(e).c_str());
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    close_log();
    return 1;
  }
  if (st.dwCurrentState != SERVICE_STOPPED) {
    if (st.dwCurrentState != SERVICE_STOP_PENDING) {
      SERVICE_STATUS st_stop;
      std::memset(&st_stop, 0, sizeof st_stop);
      if (!ControlService(svc, SERVICE_CONTROL_STOP, &st_stop)) {
        const DWORD e = GetLastError();
        if (e != ERROR_SERVICE_NOT_ACTIVE &&
            e != ERROR_SERVICE_CANNOT_ACCEPT_CTRL) {
          emit("错误: 停止服务失败（Win32 错误码 %lu: %s）",
               static_cast<unsigned long>(e), win_error_text(e).c_str());
          CloseServiceHandle(svc);
          CloseServiceHandle(scm);
          close_log();
          return 1;
        }
      }
    }
    bool stopped = false;
    for (int i = 0; i < 100; ++i) {
      if (QueryServiceStatus(svc, &st) &&
          st.dwCurrentState == SERVICE_STOPPED) {
        stopped = true;
        break;
      }
      Sleep(200);
    }
    if (!stopped) {
      emit("错误: 等待服务停止超时（20 秒）");
      CloseServiceHandle(svc);
      CloseServiceHandle(scm);
      close_log();
      return 1;
    }
  }

  if (!DeleteService(svc)) {
    const DWORD e = GetLastError();
    if (e != ERROR_SERVICE_MARKED_FOR_DELETE) {
      emit("错误: 删除服务失败（Win32 错误码 %lu: %s）",
           static_cast<unsigned long>(e), win_error_text(e).c_str());
      CloseServiceHandle(svc);
      CloseServiceHandle(scm);
      close_log();
      return 1;
    }
  }
  emit("成功: uvcat 服务已停止并删除");
  CloseServiceHandle(svc);
  CloseServiceHandle(scm);
  close_log();
  return 0;
}

// ---------------------------------------------------------------------------
// --service-run (SCM entry point + ServiceMain)
// ---------------------------------------------------------------------------

void report_status(DWORD state, DWORD win32_exit, DWORD specific,
                   DWORD checkpoint, DWORD wait_hint) {
  if (!g_status_handle) return;
  g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  g_status.dwCurrentState = state;
  g_status.dwWin32ExitCode = win32_exit;
  g_status.dwServiceSpecificExitCode = specific;
  g_status.dwCheckPoint = checkpoint;
  g_status.dwWaitHint = wait_hint;
  if (state == SERVICE_RUNNING || state == SERVICE_STOP_PENDING) {
    g_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
  } else {
    g_status.dwControlsAccepted = 0;
  }
  if (state == SERVICE_STOPPED) {
    g_status.dwCheckPoint = 0;
    g_status.dwWaitHint = 0;
  }
  SetServiceStatus(g_status_handle, &g_status);
}

DWORD WINAPI service_ctrl_handler(DWORD control, DWORD event_type,
                                  LPVOID event_data, LPVOID context) {
  (void)event_type;
  (void)event_data;
  (void)context;
  switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
      if (g_service_stop.exchange(true)) return NO_ERROR;
      service_log("收到服务控制请求 %lu，正在停止 uvcat",
                  static_cast<unsigned long>(control));
      report_status(SERVICE_STOP_PENDING, ERROR_SUCCESS, 0, 2, 10000);
      return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
      if (g_status_handle) SetServiceStatus(g_status_handle, &g_status);
      return NO_ERROR;
    default:
      return ERROR_CALL_NOT_IMPLEMENTED;
  }
}

void WINAPI service_main(DWORD argc, wchar_t** argv) {
  (void)argc;
  (void)argv;
  g_status_handle = RegisterServiceCtrlHandlerExW(
      kServiceName, service_ctrl_handler, nullptr);
  if (!g_status_handle) {
    const DWORD e = GetLastError();
    service_log("RegisterServiceCtrlHandlerExW 失败（Win32 错误码 %lu: %s）",
                static_cast<unsigned long>(e), win_error_text(e).c_str());
    return;
  }

  std::memset(&g_status, 0, sizeof g_status);
  g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  report_status(SERVICE_START_PENDING, ERROR_SUCCESS, 0, 1, 3000);

  if (!g_service_cfg_ready) {
    service_log("服务配置未初始化，停止启动");
    report_status(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 1, 0, 0);
    return;
  }

  try {
    AppConfig cfg = g_service_cfg;
    UvcatServer server(cfg);
    if (!server.start()) {
      service_log("uvcat 启动失败（端口 %u 可能已被占用，或 web-root 不可用）",
                  static_cast<unsigned>(cfg.port));
      report_status(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 1, 0, 0);
      return;
    }
    service_log("uvcat 服务已启动: http://%s:%u/ web_root=%s data_dir=%s",
                cfg.bind.c_str(), static_cast<unsigned>(cfg.port),
                cfg.web_root.c_str(), cfg.data_dir.c_str());
    report_status(SERVICE_RUNNING, ERROR_SUCCESS, 0, 0, 0);

    while (!g_service_stop.load() && !server.exit_requested()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (g_service_stop.load()) {
      report_status(SERVICE_STOP_PENDING, ERROR_SUCCESS, 0, 3, 10000);
    }
    service_log("uvcat 服务正在停止...");
    server.stop();
    service_log("uvcat 服务已停止");
    report_status(SERVICE_STOPPED, ERROR_SUCCESS, 0, 0, 0);
  } catch (const std::exception& e) {
    service_log("uvcat 服务异常: %s", e.what());
    report_status(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 1, 0, 0);
  } catch (...) {
    service_log("uvcat 服务发生未知异常");
    report_status(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 1, 0, 0);
  }
}

int run_service_run(int argc, char** argv) {
  // No console is attached under the SCM: make sure nothing touches an
  // invalid std handle while parsing configuration.
  redirect_to_nul();
  AppConfig cfg = parse_config(argc, argv);
  cfg.service_mode = true;
  ensure_dir_utf8(cfg.data_dir);
  const std::string log_path = join_path(cfg.data_dir, "service.log");
  redirect_to_log(log_path);
  win_discover_client_libraries();
  service_log("--service-run: 启动服务进程 port=%u bind=%s web_root=%s data_dir=%s",
              static_cast<unsigned>(cfg.port), cfg.bind.c_str(),
              cfg.web_root.c_str(), cfg.data_dir.c_str());

  g_service_cfg = cfg;
  g_service_cfg_ready = true;
  g_service_stop.store(false);

  SERVICE_TABLE_ENTRYW table[] = {
      {const_cast<wchar_t*>(kServiceName), service_main},
      {nullptr, nullptr}};
  if (!StartServiceCtrlDispatcherW(table)) {
    const DWORD e = GetLastError();
    service_log("StartServiceCtrlDispatcherW 失败（Win32 错误码 %lu: %s）；该模式只能由 Windows 服务管理器启动",
                static_cast<unsigned long>(e), win_error_text(e).c_str());
    return 1;
  }
  return 0;
}

}  // namespace

bool request_windows_service_restart(const std::string& data_dir,
                                     std::string* err) {
  ensure_dir_utf8(data_dir);
  const std::string script = join_path(data_dir, "restart-service.cmd");
  std::ofstream f(script, std::ios::binary | std::ios::trunc);
  if (!f) {
    if (err) *err = "无法写入重启脚本: " + script;
    return false;
  }
  f << "@echo off\r\n"
       "timeout /t 3 /nobreak >nul\r\n"
       "for /L %%i in (1,1,40) do (\r\n"
       "  sc start uvcat >nul 2>&1\r\n"
       "  if not errorlevel 1 exit /b 0\r\n"
       "  timeout /t 1 /nobreak >nul\r\n"
       ")\r\n"
       "exit /b 1\r\n";
  f.close();
  wchar_t sys[MAX_PATH];
  const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    if (err) *err = "GetSystemDirectoryW 失败";
    return false;
  }
  std::wstring cmd = std::wstring(L"\"") + sys + L"\\cmd.exe\" /c \"\"" +
                     to_wide(script) + L"\"\"";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(0);
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, nullptr,
                      &si, &pi)) {
    if (err) *err = win_error_text(GetLastError());
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

bool win_service_cli_requested(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--service-run") == 0 ||
        std::strcmp(argv[i], "--service-install") == 0 ||
        std::strcmp(argv[i], "--service-uninstall") == 0) {
      return true;
    }
  }
  return false;
}

int win_service_cli_main(int argc, char** argv) {
  int mode = 0;  // 1=run, 2=install, 3=uninstall
  const char* flag = nullptr;
  for (int i = 1; i < argc; ++i) {
    int m = 0;
    const char* f = nullptr;
    if (std::strcmp(argv[i], "--service-run") == 0) {
      m = 1;
      f = "--service-run";
    } else if (std::strcmp(argv[i], "--service-install") == 0) {
      m = 2;
      f = "--service-install";
    } else if (std::strcmp(argv[i], "--service-uninstall") == 0) {
      m = 3;
      f = "--service-uninstall";
    }
    if (m != 0) {
      if (mode != 0 && mode != m) {
        std::fprintf(stderr,
                     "uvcat: %s 与 %s 不能同时使用\n", flag, f);
        return 2;
      }
      mode = m;
      flag = f;
    }
  }
  if (mode == 2) return run_service_install(argc, argv);
  if (mode == 3) return run_service_uninstall(argc, argv);
  if (mode == 1) return run_service_run(argc, argv);
  return 0;
}

}  // namespace uvcat

#endif  // _WIN32
