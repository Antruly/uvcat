#include "uvcat/config.h"

#include <cstdlib>
#include <cstring>
#include <string>

namespace uvcat {

namespace {
void usage() {
  std::fprintf(stderr,
    "uvcat — web database viewer\n"
    "\n"
    "Usage: uvcat [options]\n"
    "\n"
    "Options:\n"
    "  --port <n>          listen port (default 8730)\n"
    "  --bind <addr>       bind address (default 127.0.0.1)\n"
    "  --web-root <dir>    static files (default ./web)\n"
    "  --data-dir <dir>    runtime data (default ./data)\n"
    "  --allow-remote      listen on all interfaces (DANGEROUS)\n"
    "  --max-rows <n>      cap rows per result (default 10000)\n"
    "  --help              show this help\n");
}
}  // namespace

AppConfig parse_config(int argc, char** argv) {
  AppConfig cfg;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&](const char* what) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "uvcat: %s requires a value\n", what);
        std::exit(2);
      }
      return argv[++i];
    };

    if (a == "--port") {
      cfg.port = static_cast<uint16_t>(std::strtoul(next("--port").c_str(), nullptr, 10));
    } else if (a == "--bind") {
      cfg.bind = next("--bind");
    } else if (a == "--web-root") {
      cfg.web_root = next("--web-root");
    } else if (a == "--data-dir") {
      cfg.data_dir = next("--data-dir");
    } else if (a == "--allow-remote") {
      cfg.allow_remote = true;
      cfg.bind = "0.0.0.0";
    } else if (a == "--max-rows") {
      cfg.max_rows = static_cast<size_t>(std::strtoull(next("--max-rows").c_str(), nullptr, 10));
    } else if (a == "--help" || a == "-h") {
      usage();
      std::exit(0);
    } else {
      std::fprintf(stderr, "uvcat: unknown option %s\n", a.c_str());
      usage();
      std::exit(2);
    }
  }

  if (const char* p = std::getenv("UVCAT_PORT")) {
    cfg.port = static_cast<uint16_t>(std::strtoul(p, nullptr, 10));
  }
  // 单请求体积上限（导入 CSV / SQL 用）。命令行不设，留给验收脚本把上限
  // 调小后验证「超限返回 ok:false 并提示分片」。
  if (const char* p = std::getenv("UVCAT_MAX_BODY")) {
    cfg.max_body = static_cast<size_t>(std::strtoull(p, nullptr, 10));
  }
  return cfg;
}

}  // namespace uvcat
