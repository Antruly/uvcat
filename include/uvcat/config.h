#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <functional>
#include <atomic>

namespace uvcat {

/// 端口、数据目录等运行参数
struct AppConfig {
  uint16_t    port = 8730;
  std::string bind = "127.0.0.1";     ///< 默认只监听本地
  std::string web_root = "web";
  /// 运行数据目录；`parse_config` 未显式给 `--data-dir` 时填
  /// `$HOME/.local/share/uvcat`（无 HOME 时退回 `./data`）
  std::string data_dir = "./data";

  /// 命令行是否显式给了 `--data-dir`（给了就不再提示旧目录）
  bool data_dir_explicit = false;

  /// 命令行/环境变量是否显式指定了监听地址或端口（显式值优先于 server_settings.json）
  bool port_explicit = false;
  bool bind_explicit = false;

  /// Windows 服务模式（由 --service-run 设置）；服务模式下不支持设置页自动重启
  bool service_mode = false;

  /// 原始命令行参数（重启时复用，去掉监听相关参数后重新拼装）
  std::vector<std::string> raw_args;

  /// 是否允许非本机访问。默认 false —— 安全默认值。
  bool allow_remote = false;

  /// 单请求最大 body（导入 SQL 时可能较大）
  size_t max_body = 256 * 1024 * 1024;

  /// 单次查询返回的最大行数（超出会截断并在响应里标注）
  size_t max_rows = 10000;

  /// 查询历史保留条数（内存与接口可见条数）；0 = 不记录
  size_t history_size = 200;

  /// 定时任务运行历史保留条数；0 = 不记录
  size_t task_history_size = 500;

  /// 建连超时（秒，0 表示不限）。到点返回「连接超时」，与认证失败区分。
  int connect_timeout_sec = 10;

  /// 查询超时（秒，0 表示不限）。到点用 `/api/cancel` 的同一后端路径中断该
  /// 查询；连接仍然可用。不支持协作取消的后端上退化为不限制（显式在请求里
  /// 传 `timeout_ms` 时则如实返回「该后端不支持查询超时」）。
  int query_timeout_sec = 0;
};

/// 从命令行 / 环境变量解析配置
AppConfig parse_config(int argc, char** argv);

/// 默认运行数据目录：`$HOME/.local/share/uvcat`（无 HOME 时退回 `./data`）
std::string default_data_dir();

/// 改名前的旧数据目录：`$HOME/.local/share/uvdbview`（无 HOME 时为空）
std::string legacy_data_dir();

}  // namespace uvcat
