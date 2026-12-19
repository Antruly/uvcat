#include "uvcat/config.h"
#include "uvcat/server.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <chrono>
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
    "0.1.0", cfg.bind.c_str(), cfg.port, cfg.data_dir.c_str(),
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
  return 0;
}
