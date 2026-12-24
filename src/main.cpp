#include "uvcat/config.h"
#include "uvcat/server.h"
#ifdef _WIN32
#include "uvcat/winservice.h"
#include "uvcat/win_client_libs.h"
#endif

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <chrono>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }
}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  // Service CLI modes (--service-install / --service-uninstall / --service-run)
  // must run before std handle setup: a service process has no console handles.
  if (uvcat::win_service_cli_requested(argc, argv)) {
    return uvcat::win_service_cli_main(argc, argv);
  }
  // 从程序目录与系统安装目录发现 MySQL/PG/MongoDB/Oracle 客户端库
  uvcat::win_discover_client_libraries();
  // Put standard streams in binary mode. _set_fmode is missing from the
  // MinGW-w64 GCC 8.1 msvcrt import library, so set the three std handles
  // explicitly with _setmode instead.
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stderr), _O_BINARY);
#endif
  uvcat::AppConfig cfg = uvcat::parse_config(argc, argv);

  std::printf(
    "uvcat %s\n"
    "  listening : http://%s:%u\n"
    "  settings  : %s/server_settings.json\n"
    "  web root  : %s\n"
    "  data dir  : %s\n"
    "  max rows  : %zu\n"
    "  history   : %zu\n",
    "0.3.7", cfg.bind.c_str(), cfg.port, cfg.data_dir.c_str(),
    cfg.web_root.c_str(), cfg.data_dir.c_str(), cfg.max_rows,
    cfg.history_size);
  std::fflush(stdout);

  if (cfg.bind == "0.0.0.0" || cfg.bind == "::" ||
      cfg.bind == "0:0:0:0:0:0:0:0") {
    std::fprintf(stderr,
      "\n*** WARNING: listening on ALL interfaces. ***\n"
      "*** 请确认已使用强密码账号，并通过访问白名单/黑名单限制来源。 ***\n"
      "*** 本地 local 直接登录仅在回环请求下可用。                    ***\n\n");
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  uvcat::UvcatServer server(cfg);
  if (!server.start()) {
    return 1;
  }

  while (!g_stop.load() && !server.exit_requested()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }

  std::printf("uvcat: shutting down\n");
  server.stop();
  std::vector<std::string> restart_argv;
  if (server.take_restart_exec(&restart_argv) && !restart_argv.empty()) {
#ifndef _WIN32
    // systemd 托管下同一 PID 自 exec：关闭非 stdio fd（含监听 socket），确保新进程可重新 bind。
    std::fflush(stdout);
    std::fflush(stderr);
    for (int fd = 3; fd < 1024; ++fd) ::close(fd);
    std::vector<char*> argv;
    for (size_t i = 0; i < restart_argv.size(); ++i)
      argv.push_back(const_cast<char*>(restart_argv[i].c_str()));
    argv.push_back(nullptr);
    ::execv(argv[0], argv.data());
    std::fprintf(stderr, "uvcat restart: execv 失败: %s\n", std::strerror(errno));
    return 1;
#endif
  }
  return 0;
}
