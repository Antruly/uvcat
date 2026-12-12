#include "uvcat/config.h"
#include "uvcat/server.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <chrono>

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }
}  // namespace

int main(int argc, char** argv) {
  uvcat::AppConfig cfg = uvcat::parse_config(argc, argv);

  std::printf(
    "uvcat %s（原 uvdbview）\n"
    "  listening : http://%s:%u\n"
    "  web root  : %s\n"
    "  data dir  : %s\n"
    "  max rows  : %zu\n"
    "  history   : %zu\n",
    "0.1.0", cfg.bind.c_str(), cfg.port,
    cfg.web_root.c_str(), cfg.data_dir.c_str(), cfg.max_rows,
    cfg.history_size);

  if (cfg.bind == "0.0.0.0") {
    std::fprintf(stderr,
      "\n*** WARNING: listening on ALL interfaces. ***\n"
      "*** uvcat has no authentication yet; anything that can reach\n"
      "*** this port can query your databases. Use --bind 127.0.0.1.   ***\n\n");
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  uvcat::UvcatServer server(cfg);
  if (!server.start()) {
    return 1;
  }

  while (!g_stop.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }

  std::printf("uvcat: shutting down\n");
  server.stop();
  return 0;
}
