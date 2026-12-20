#include "uvcat/config.h"
#include "uvcat/fs_compat.h"
#include "uvcat/server_settings.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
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
    "  --data-dir <dir>    runtime data (default ~/.local/share/uvcat)\n"
    "  --allow-remote      listen on all interfaces (DANGEROUS)\n"
    "  --max-rows <n>      cap rows per result (default 10000)\n"
    "  --history-size <n>  query history entries kept (default 200, 0 = off)\n"
    "  --task-history-size <n>  scheduled-task run history kept (default 500, 0 = off)\n"
    "  --connect-timeout <s>  connection timeout in seconds (default 10, 0 = no limit)\n"
    "  --query-timeout <s>    query timeout in seconds (default 0 = no limit)\n"
#ifdef _WIN32
    "  --service-install   install uvcat as an auto-start Windows service (admin)\n"
    "  --service-uninstall stop and remove the uvcat Windows service (admin)\n"
    "  --service-run       run under the Windows Service Control Manager\n"
#endif
    "  --help              show this help\n");
}

std::string home_dir() {
#ifdef _WIN32
  const char* up = std::getenv("USERPROFILE");
  if (up && *up) return up;
#endif
  const char* h = std::getenv("HOME");
  return h ? h : "";
}

/// 旧数据目录里的已知文件；只用来判断「有没有可迁移的数据」，不读取内容。
const char* kLegacyFiles[] = {"connections.json", "history.jsonl",
                              "schedules.json", "favorites.json"};

void legacy_data_hint(const std::string& current) {
  const std::string legacy = legacy_data_dir();
  if (legacy.empty() || legacy == current) return;
  if (!uvcat::fs::is_directory(legacy)) return;
  bool has_data = false;
  for (const char* name : kLegacyFiles) {
    if (uvcat::fs::exists(legacy + "/" + name)) {
      has_data = true;
      break;
    }
  }
  if (!has_data) return;
  std::fprintf(stderr,
      "uvcat: 检测到旧版本的数据目录 %s（只在启动时提示，不会自动搬迁）。\n"
      "       当前使用 %s；如需沿用旧数据，请加 --data-dir %s\n",
      legacy.c_str(), current.c_str(), legacy.c_str());
}
}  // namespace

std::string default_data_dir() {
#ifdef _WIN32
  const char* local = std::getenv("LOCALAPPDATA");
  if (local && *local) return std::string(local) + "/uvcat-data";
#endif
  const std::string home = home_dir();
  if (home.empty()) return "./data";
  return home + "/.local/share/uvcat";
}

std::string legacy_data_dir() {
  const std::string home = home_dir();
  if (home.empty()) return "";
  return home + "/.local/share/uvdbview";
}

AppConfig parse_config(int argc, char** argv) {
  AppConfig cfg;
  for (int i = 1; i < argc; ++i) cfg.raw_args.push_back(argv[i]);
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
      cfg.port_explicit = true;
    } else if (a == "--bind") {
      cfg.bind = next("--bind");
      cfg.bind_explicit = true;
    } else if (a == "--web-root") {
      cfg.web_root = next("--web-root");
    } else if (a == "--data-dir") {
      cfg.data_dir = next("--data-dir");
      cfg.data_dir_explicit = true;
    } else if (a == "--allow-remote") {
      cfg.allow_remote = true;
      cfg.bind = "0.0.0.0";
      cfg.bind_explicit = true;
    } else if (a == "--max-rows") {
      cfg.max_rows = static_cast<size_t>(std::strtoull(next("--max-rows").c_str(), nullptr, 10));
    } else if (a == "--history-size") {
      cfg.history_size =
          static_cast<size_t>(std::strtoull(next("--history-size").c_str(), nullptr, 10));
    } else if (a == "--task-history-size") {
      cfg.task_history_size =
          static_cast<size_t>(std::strtoull(next("--task-history-size").c_str(), nullptr, 10));
    } else if (a == "--connect-timeout") {
      const std::string v = next("--connect-timeout");
      cfg.connect_timeout_sec = static_cast<int>(std::strtol(v.c_str(), nullptr, 10));
      if (cfg.connect_timeout_sec < 0) cfg.connect_timeout_sec = 0;
    } else if (a == "--query-timeout") {
      const std::string v = next("--query-timeout");
      cfg.query_timeout_sec = static_cast<int>(std::strtol(v.c_str(), nullptr, 10));
      if (cfg.query_timeout_sec < 0) cfg.query_timeout_sec = 0;
#ifdef _WIN32
    } else if (a == "--service-run") {
      cfg.service_mode = true;
#endif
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
    if (!cfg.port_explicit) {
      cfg.port = static_cast<uint16_t>(std::strtoul(p, nullptr, 10));
      cfg.port_explicit = true;
    }
  }
  // 单请求体积上限（导入 CSV / SQL 用）。命令行不设，留给验收脚本把上限
  // 调小后验证「超限返回 ok:false 并提示分片」。
  if (const char* p = std::getenv("UVCAT_MAX_BODY")) {
    cfg.max_body = static_cast<size_t>(std::strtoull(p, nullptr, 10));
  }

  if (!cfg.data_dir_explicit) {
    cfg.data_dir = default_data_dir();
    legacy_data_hint(cfg.data_dir);
  }

  // 启动优先级：Windows 服务模式下 server_settings.json 优先于 SCM 命令行里
  // 历史遗留的 --bind/--port（服务安装器不再把监听写到 ImagePath，用户在设置页
  // 保存 0.0.0.0 / :: 后重启服务即可生效）；其它模式：
  // 显式 CLI / UVCAT_PORT > server_settings.json > 默认 127.0.0.1:8730。
  if (cfg.service_mode || !cfg.bind_explicit || !cfg.port_explicit) {
    ServerSettingsStore store(cfg.data_dir);
    std::string serr;
    if (!store.load(&serr)) {
      if (!serr.empty())
        std::fprintf(stderr, "uvcat: server_settings.json 读取失败，使用默认监听配置: %s\n",
                     serr.c_str());
    } else {
      const ServerSettings saved = store.get();
      const bool has_saved = cfg.service_mode && uvcat::fs::exists(store.path());
      if (cfg.service_mode) {
        if (has_saved || !cfg.bind_explicit) cfg.bind = saved.bind;
        if (has_saved || !cfg.port_explicit)
          cfg.port = static_cast<uint16_t>(saved.port);
      } else {
        if (!cfg.bind_explicit) cfg.bind = saved.bind;
        if (!cfg.port_explicit) cfg.port = static_cast<uint16_t>(saved.port);
      }
    }
  }
  return cfg;
}

}  // namespace uvcat
