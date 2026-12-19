#pragma once
// Windows (MinGW-w64) compatibility shims. Included with -include for the
// Windows build only; the Linux build never sees this header.
#ifndef _WIN32
#error "win_compat.h is only for Windows builds"
#endif

#ifndef _POSIX_THREAD_SAFE_FUNCTIONS
#define _POSIX_THREAD_SAFE_FUNCTIONS 200112L
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#endif

#ifndef SIGSTOP
#define SIGSTOP 19
#endif
#ifndef SIGCONT
#define SIGCONT 18
#endif
#ifndef SIGKILL
#define SIGKILL 9
#endif
#ifndef SIGTERM
#define SIGTERM 15
#endif

// Job-control signals are not available for child processes on Windows; the
// external-tool modules that use them are compiled out on this platform.
inline int kill(pid_t, int) {
  errno = ENOSYS;
  return -1;
}

inline ssize_t pread(int fd, void* buf, size_t count, off_t offset) {
  __int64 old = _lseeki64(fd, 0, SEEK_CUR);
  if (old < 0) return -1;
  if (_lseeki64(fd, static_cast<__int64>(offset), SEEK_SET) < 0) return -1;
  const int n = _read(fd, buf, static_cast<unsigned>(count));
  const int saved = errno;
  _lseeki64(fd, old, SEEK_SET);
  errno = saved;
  return static_cast<ssize_t>(n);
}

inline int fsync(int fd) { return _commit(fd); }
inline int fdatasync(int fd) { return _commit(fd); }

inline int lstat(const char* path, struct stat* st) { return ::stat(path, st); }

inline int mkdir(const char* path, int) { return ::_mkdir(path); }

inline char* realpath(const char* path, char* resolved) {
  if (!path || !resolved) return nullptr;
  if (!_fullpath(resolved, path, PATH_MAX)) return nullptr;
  return resolved;
}

inline int mkstemp(char* tmpl) {
  const size_t len = std::strlen(tmpl);
  if (len < 6 || std::strcmp(tmpl + len - 6, "XXXXXX") != 0) {
    errno = EINVAL;
    return -1;
  }
  char* tail = tmpl + len - 6;
  static const char kChars[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
  static unsigned counter = 0;
  for (int attempt = 0; attempt < 256; ++attempt) {
    unsigned v = static_cast<unsigned>(GetCurrentProcessId()) * 2654435761u ^
                 static_cast<unsigned>(GetTickCount()) ^ (++counter * 40503u);
    for (int i = 0; i < 6; ++i) {
      tail[i] = kChars[v % (sizeof(kChars) - 1)];
      v = v / 37u + 17u + static_cast<unsigned>(i);
    }
    int fd = ::_open(tmpl, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY,
                     _S_IREAD | _S_IWRITE);
    if (fd >= 0) return fd;
    if (errno != EEXIST) return -1;
  }
  errno = EEXIST;
  return -1;
}

inline time_t timegm(struct tm* tm) { return static_cast<time_t>(_mkgmtime(tm)); }

inline int setenv(const char* name, const char* value, int overwrite) {
  if (!name || !*name) {
    errno = EINVAL;
    return -1;
  }
  if (!overwrite) {
    const char* old = std::getenv(name);
    if (old) return 0;
  }
  return _putenv_s(name, value ? value : "") == 0 ? 0 : -1;
}

inline int poll(struct pollfd* fds, unsigned long nfds, int timeout) {
  if (!fds || nfds == 0) {
    Sleep(timeout > 0 ? static_cast<DWORD>(timeout) : 0);
    return 0;
  }
  return WSAPoll(fds, nfds, timeout);
}

inline void uvcat_win_init_sockets() {
  static bool done = false;
  if (!done) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    done = true;
  }
}

inline std::string uvcat_win_self_exe() {
  char buf[MAX_PATH * 4];
  DWORD n = GetModuleFileNameA(nullptr, buf, static_cast<DWORD>(sizeof(buf) - 1));
  if (n == 0 || n >= sizeof(buf)) return std::string();
  buf[n] = '\0';
  return std::string(buf, n);
}
