/**
 * Windows 终端命令执行：用 PowerShell 作为本机 shell（找不到时回退 cmd.exe），
 * 捕获 stdout/stderr 与退出码，超时通过 Job Object 终止整个进程树。
 * 与 POSIX 实现保持相同的 TerminalExecResult 语义与输出上限。
 */
#ifdef _WIN32

#include "uvcat/terminal.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <string>
#include <vector>

namespace uvcat {
namespace {

const size_t kMaxCaptureBytes = 262144;  // 每个流最多保留 256 KiB

long long mono_ms() {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::wstring utf8_to_wide(const std::string& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                    static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return std::wstring();
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      &w[0], n);
  return w;
}

std::string wide_to_utf8(const std::wstring& w) {
  if (w.empty()) return std::string();
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                    static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
  if (n <= 0) return std::string();
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                      &s[0], n, nullptr, nullptr);
  return s;
}

std::string trim_copy(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

std::wstring trim_copy_w(const std::wstring& s) {
  size_t a = 0, b = s.size();
  while (a < b && iswspace(s[a])) ++a;
  while (b > a && iswspace(s[b - 1])) --b;
  return s.substr(a, b - a);
}

std::string lower_copy(std::string s) {
  for (char& c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

void append_capped(std::string* dst, const char* data, size_t n,
                   bool* truncated) {
  if (!dst || n == 0) return;
  if (dst->size() >= kMaxCaptureBytes) {
    if (truncated) *truncated = true;
    return;
  }
  const size_t room = kMaxCaptureBytes - dst->size();
  if (n > room) {
    dst->append(data, room);
    if (truncated) *truncated = true;
  } else {
    dst->append(data, n);
  }
}

std::wstring home_dir_w() {
  wchar_t buf[4096];
  DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, 4096);
  if (n > 0 && n < 4096) return std::wstring(buf, n);
  wchar_t drive[16];
  wchar_t path[4096];
  DWORD dn = GetEnvironmentVariableW(L"HOMEDRIVE", drive, 16);
  DWORD pn = GetEnvironmentVariableW(L"HOMEPATH", path, 4096);
  if (dn > 0 && dn < 16 && pn > 0 && pn < 4096)
    return std::wstring(drive, dn) + std::wstring(path, pn);
  return std::wstring();
}

std::wstring expand_tilde_w(const std::wstring& raw) {
  std::wstring s = trim_copy_w(raw);
  if (s.empty() || s[0] != L'~') return s;
  if (s.size() > 1 && s[1] != L'\\' && s[1] != L'/') return s;
  const std::wstring home = home_dir_w();
  if (home.empty()) return s;
  if (s.size() == 1) return home;
  return home + s.substr(1);
}

std::string normalize_dir_utf8(const std::wstring& base_w,
                               const std::wstring& target_w) {
  std::wstring combined;
  const bool has_drive = target_w.size() >= 2 &&
                         std::isalpha(static_cast<unsigned char>(target_w[0])) &&
                         target_w[1] == L':';
  const bool is_rooted = (!target_w.empty() &&
                          (target_w[0] == L'\\' || target_w[0] == L'/'));
  if (has_drive || is_rooted) {
    combined = target_w;
  } else if (target_w.empty()) {
    combined = base_w;
  } else if (!base_w.empty() && (base_w.back() == L'\\' || base_w.back() == L'/')) {
    combined = base_w + target_w;
  } else {
    combined = base_w + L"\\" + target_w;
  }
  DWORD need = GetFullPathNameW(combined.c_str(), 0, nullptr, nullptr);
  if (need == 0) return std::string();
  std::wstring full(static_cast<size_t>(need), L'\0');
  const DWORD got = GetFullPathNameW(combined.c_str(), need, &full[0], nullptr);
  if (got == 0 || got >= need) return std::string();
  full.resize(got);
  for (wchar_t& c : full) {
    if (c == L'/') c = L'\\';
  }
  return wide_to_utf8(full);
}

bool is_directory_utf8(const std::string& dir) {
  const std::wstring w = utf8_to_wide(dir);
  if (w.empty()) return false;
  const DWORD attr = GetFileAttributesW(w.c_str());
  return attr != INVALID_FILE_ATTRIBUTES &&
         (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/// 解析 `cd <dir> && pwd`（前端 cd-only 命令固定追加）与单独的 pwd / cd。
bool try_native_cd_pwd(const std::string& command, const std::string& cwd,
                       TerminalExecResult* res) {
  const std::string s = trim_copy(command);
  const std::string low = lower_copy(s);
  if (low == "pwd") {
    res->ok = true;
    res->exit_code = 0;
    res->stdout_text = cwd + "\n";
    res->cwd = cwd;
    return true;
  }
  const std::string suffix = "&& pwd";
  std::string head = s;
  if (low.size() > suffix.size() &&
      low.compare(low.size() - suffix.size(), suffix.size(), suffix) == 0) {
    head = trim_copy(s.substr(0, s.size() - suffix.size()));
  }
  const std::string head_low = lower_copy(head);
  bool is_cd = false;
  std::string arg;
  if (head_low == "cd") {
    is_cd = true;
  } else if (head_low.rfind("cd ", 0) == 0) {
    is_cd = true;
    arg = trim_copy(head.substr(2));
  }
  if (!is_cd) return false;
  // 去掉外层引号
  if (arg.size() >= 2 &&
      ((arg.front() == '"' && arg.back() == '"') ||
       (arg.front() == '\'' && arg.back() == '\''))) {
    arg = arg.substr(1, arg.size() - 2);
  }
  if (arg.empty()) {
    res->ok = true;
    res->exit_code = 0;
    res->stdout_text = cwd + "\n";
    res->cwd = cwd;
    return true;
  }
  const std::wstring base_w = utf8_to_wide(cwd);
  const std::wstring target_w = expand_tilde_w(utf8_to_wide(arg));
  const std::string target =
      normalize_dir_utf8(base_w, target_w);
  if (target.empty() || !is_directory_utf8(target)) {
    res->ok = false;
    res->exit_code = 1;
    res->stderr_text = "cd: 无法进入 '" + arg + "': 目录不存在或无法访问\n";
    res->cwd = cwd;
    return true;
  }
  res->ok = true;
  res->exit_code = 0;
  res->stdout_text = target + "\n";
  res->cwd = target;
  return true;
}

std::string base64_encode(const unsigned char* data, size_t len) {
  static const char tab[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    const unsigned int a = data[i];
    const unsigned int b = (i + 1 < len) ? data[i + 1] : 0;
    const unsigned int c = (i + 2 < len) ? data[i + 2] : 0;
    const unsigned int v = (a << 16) | (b << 8) | c;
    out.push_back(tab[(v >> 18) & 0x3f]);
    out.push_back(tab[(v >> 12) & 0x3f]);
    out.push_back((i + 1 < len) ? tab[(v >> 6) & 0x3f] : '=');
    out.push_back((i + 2 < len) ? tab[v & 0x3f] : '=');
  }
  return out;
}

std::string base64_encode_utf16(const std::wstring& script) {
  const unsigned char* p =
      reinterpret_cast<const unsigned char*>(script.data());
  return base64_encode(p, script.size() * sizeof(wchar_t));
}

std::wstring find_powershell() {
  wchar_t root[4096];
  const DWORD n = GetEnvironmentVariableW(L"SystemRoot", root, 4096);
  if (n > 0 && n < 4096) {
    const std::wstring p = std::wstring(root, n) +
        L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
    if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
  }
  return std::wstring();
}

std::wstring find_cmd() {
  wchar_t buf[4096];
  const DWORD n = GetEnvironmentVariableW(L"ComSpec", buf, 4096);
  if (n > 0 && n < 4096) return std::wstring(buf, n);
  return L"C:\\Windows\\System32\\cmd.exe";
}

bool make_pipe(HANDLE* rd, HANDLE* wr) {
  SECURITY_ATTRIBUTES sa;
  sa.nLength = sizeof(sa);
  sa.lpSecurityDescriptor = nullptr;
  sa.bInheritHandle = TRUE;
  if (!CreatePipe(rd, wr, &sa, 0)) return false;
  SetHandleInformation(*rd, HANDLE_FLAG_INHERIT, 0);
  return true;
}

bool drain_pipe_win(HANDLE h, std::string* dst, bool* truncated) {
  if (h == nullptr || h == INVALID_HANDLE_VALUE) return false;
  char buf[8192];
  for (;;) {
    DWORD avail = 0;
    if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) return false;
    if (avail == 0) return true;
    const DWORD want = avail > sizeof(buf) ? static_cast<DWORD>(sizeof(buf))
                                           : avail;
    DWORD got = 0;
    if (!ReadFile(h, buf, want, &got, nullptr) || got == 0) return false;
    append_capped(dst, buf, got, truncated);
  }
}

}  // namespace

std::string terminal_default_cwd() {
  const DWORD need = GetCurrentDirectoryW(0, nullptr);
  if (need > 0) {
    std::wstring buf(static_cast<size_t>(need), L'\0');
    const DWORD got = GetCurrentDirectoryW(need, &buf[0]);
    if (got > 0 && got < need) {
      buf.resize(got);
      return wide_to_utf8(buf);
    }
  }
  return ".";
}

bool terminal_resolve_cwd(const std::string& requested, std::string* out,
                          std::string* error) {
  std::wstring base_w;
  if (requested.empty()) {
    const std::string cur = terminal_default_cwd();
    base_w = utf8_to_wide(cur);
  } else {
    base_w = expand_tilde_w(utf8_to_wide(requested));
  }
  const std::string resolved = normalize_dir_utf8(base_w, L".");
  if (resolved.empty() || !is_directory_utf8(resolved)) {
    if (error) {
      *error = "工作目录不存在或无法访问: " +
               (requested.empty() ? resolved : requested);
    }
    return false;
  }
  if (out) *out = resolved;
  return true;
}

TerminalExecResult run_terminal_command(const std::string& command,
                                        const std::string& cwd,
                                        long long timeout_ms) {
  TerminalExecResult res;
  const long long t0 = mono_ms();
  std::string dir = cwd;
  std::string cwd_err;
  if (dir.empty()) {
    dir = terminal_default_cwd();
  } else if (!terminal_resolve_cwd(dir, &dir, &cwd_err)) {
    res.code = "invalid_cwd";
    res.error = cwd_err;
    res.cwd = cwd;
    res.duration_ms = mono_ms() - t0;
    return res;
  }
  res.cwd = dir;

  // 前端 cd-only 会发送 `cd <目录> && pwd`；在 Windows 上直接由本机解析目录，
  // 不依赖 PowerShell 版本是否支持 && 运算符。
  TerminalExecResult native_res;
  if (try_native_cd_pwd(command, dir, &native_res)) {
    native_res.duration_ms = mono_ms() - t0;
    return native_res;
  }

  const std::wstring ps = find_powershell();
  std::wstring app;
  std::wstring cmdline;
  if (!ps.empty()) {
    app = ps;
    std::wstring script = L"$ErrorActionPreference='Continue'; ";
    script += L"[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; ";
    script += L"$OutputEncoding=[Console]::OutputEncoding; ";
    script += L"$ProgressPreference='SilentlyContinue';\n";
    script += utf8_to_wide(command);
    script += L"\n$uok=$?; ";
    script += L"if ($LASTEXITCODE -is [int] -and $LASTEXITCODE -ne 0) { exit $LASTEXITCODE }; ";
    script += L"if (-not $uok) { exit 1 }; exit 0";
    const std::string encoded = base64_encode_utf16(script);
    const std::wstring encoded_w(encoded.begin(), encoded.end());
    cmdline = L"\"" + ps + L"\" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " + encoded_w;
  } else {
    app = find_cmd();
    // 回退 cmd.exe：切换 UTF-8 代码页再执行命令。
    std::wstring body = L"chcp 65001 >nul & " + utf8_to_wide(command);
    cmdline = L"\"" + app + L"\" /d /s /c \"" + body + L"\"";
  }

  HANDLE out_rd = nullptr, out_wr = nullptr;
  HANDLE err_rd = nullptr, err_wr = nullptr;
  if (!make_pipe(&out_rd, &out_wr) || !make_pipe(&err_rd, &err_wr)) {
    if (out_rd) CloseHandle(out_rd);
    if (out_wr) CloseHandle(out_wr);
    if (err_rd) CloseHandle(err_rd);
    if (err_wr) CloseHandle(err_wr);
    res.code = "exec_failed";
    res.error = "创建 stdout/stderr 管道失败";
    res.duration_ms = mono_ms() - t0;
    return res;
  }
  SECURITY_ATTRIBUTES sa;
  sa.nLength = sizeof(sa);
  sa.lpSecurityDescriptor = nullptr;
  sa.bInheritHandle = TRUE;
  HANDLE in_h = CreateFileW(L"NUL", GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (in_h == INVALID_HANDLE_VALUE) in_h = nullptr;

  STARTUPINFOW si;
  ZeroMemory(&si, sizeof(si));
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdInput = in_h ? in_h : GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = out_wr;
  si.hStdError = err_wr;

  PROCESS_INFORMATION pi;
  ZeroMemory(&pi, sizeof(pi));
  std::wstring dir_w = utf8_to_wide(dir);
  std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
  mutable_cmd.push_back(L'\0');
  const BOOL created = CreateProcessW(
      app.empty() ? nullptr : app.c_str(), mutable_cmd.data(), nullptr,
      nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
      dir_w.c_str(), &si, &pi);

  // 父进程不再需要子进程端管道写句柄。
  CloseHandle(out_wr);
  CloseHandle(err_wr);
  if (in_h) CloseHandle(in_h);

  if (!created) {
    CloseHandle(out_rd);
    CloseHandle(err_rd);
    res.code = "exec_failed";
    res.error = std::string("启动进程失败: ") +
                std::to_string(static_cast<unsigned long>(GetLastError()));
    res.duration_ms = mono_ms() - t0;
    return res;
  }

  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
    ZeroMemory(&jeli, sizeof(jeli));
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli,
                            sizeof(jeli));
    AssignProcessToJobObject(job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  const long long deadline = timeout_ms > 0 ? mono_ms() + timeout_ms : 0;
  bool timed_out = false;
  bool out_open = true, err_open = true;
  for (;;) {
    if (out_open && !drain_pipe_win(out_rd, &res.stdout_text,
                                     &res.stdout_truncated))
      out_open = false;
    if (err_open && !drain_pipe_win(err_rd, &res.stderr_text,
                                     &res.stderr_truncated))
      err_open = false;
    const DWORD w = WaitForSingleObject(pi.hProcess, 15);
    if (w == WAIT_OBJECT_0) break;
    if (deadline > 0 && mono_ms() >= deadline) {
      timed_out = true;
      break;
    }
  }

  if (timed_out) {
    if (job) TerminateJobObject(job, 1);
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 2000);
  }

  // 进程退出后尽量把管道里剩余输出读干（最多再等一小段时间）。
  for (int i = 0; i < 30 && (out_open || err_open); ++i) {
    if (out_open && !drain_pipe_win(out_rd, &res.stdout_text,
                                     &res.stdout_truncated))
      out_open = false;
    if (err_open && !drain_pipe_win(err_rd, &res.stderr_text,
                                     &res.stderr_truncated))
      err_open = false;
    if (!out_open && !err_open) break;
    Sleep(10);
  }

  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  if (job) CloseHandle(job);
  CloseHandle(out_rd);
  CloseHandle(err_rd);

  res.duration_ms = mono_ms() - t0;
  if (timed_out) {
    res.ok = false;
    res.timed_out = true;
    res.exit_code = -1;
    res.code = "timeout";
    res.error = "命令执行超时（" + std::to_string(timeout_ms) +
                " ms），已终止进程";
    return res;
  }
  res.exit_code = static_cast<int>(code);
  res.ok = (res.exit_code == 0);
  return res;
}

}  // namespace uvcat

#endif  // _WIN32
