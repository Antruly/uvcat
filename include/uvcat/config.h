#pragma once
#include <cstdint>
#include <string>
#include <functional>
#include <atomic>

namespace uvcat {

/// 端口、数据目录等运行参数
struct AppConfig {
  uint16_t    port = 8730;
  std::string bind = "127.0.0.1";     ///< 默认只监听本地
  std::string web_root = "web";
  std::string data_dir = "./data";

  /// 是否允许非本机访问。默认 false —— 安全默认值。
  bool allow_remote = false;

  /// 单请求最大 body（导入 SQL 时可能较大）
  size_t max_body = 256 * 1024 * 1024;

  /// 单次查询返回的最大行数（超出会截断并在响应里标注）
  size_t max_rows = 10000;

  /// 查询超时（秒，0 表示不限）
  int query_timeout_sec = 60;
};

/// 从命令行 / 环境变量解析配置
AppConfig parse_config(int argc, char** argv);

}  // namespace uvcat
