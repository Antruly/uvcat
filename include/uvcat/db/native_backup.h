#pragma once
/**
 * 官方格式备份 / 还原 —— 对标 参考实现的「备份为官方格式」。
 *
 * 支持的官方格式：
 *   MySQL/MariaDB : mysqldump（.sql）/ mysql 导入
 *   PostgreSQL    : pg_dump（plain / custom .dump）/ pg_restore
 *   SQL Server    : BACKUP DATABASE ... TO DISK（.bak）—— 纯 SQL，无需外部工具
 *   MongoDB       : mongodump / mongorestore（BSON 目录或 .archive）
 *   Oracle        : expdp / impdp（Data Pump，需要目录对象 + Oracle 客户端）
 *   SQLite        : 直接复制文件（等价于官方 .db 备份）
 *   Redis         : BGSAVE + 复制 RDB（需要文件系统访问）
 *
 * 设计：
 *   - 外部工具走 fork/exec，参数严格白名单，避免注入
 *   - 密码通过环境变量传（不进命令行，不进进程列表）
 *   - 所有操作为阻塞调用，调用方负责放到工作线程
 */
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "uvcat/db/job_control.h"

#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

/// 官方备份格式
enum class NativeFormat {
  SqlDump,        ///< mysqldump / pg_dump plain
  PgCustom,       ///< pg_dump custom（.dump，可选择性恢复）
  SqlServerBak,   ///< BACKUP DATABASE ... TO DISK
  MongoArchive,   ///< mongodump --archive
  MongoDir,       ///< mongodump 目录形式
  OracleDp,       ///< expdp
  SqliteFile,     ///< 直接复制 .db
  RedisRdb,       ///< BGSAVE 后复制 dump.rdb
};

struct NativeBackupOptions {
  NativeFormat format = NativeFormat::SqlDump;
  /// 输出路径（文件或目录）
  std::string output;
  /// 单表列表（空 = 全部）
  std::vector<std::string> tables;
  /// 是否包含建表语句（mysqldump --no-create-info 的反面）
  bool with_schema = true;
  /// 是否包含数据
  bool with_data = true;
  /// 是否包含例程/触发器/事件
  bool with_routines = true;
  /// mysqldump 额外选项
  std::string extra_opts;
  /// 自定义备份工具完整路径（空 = 默认工具目录里的同名工具）
  std::string dump_tool;
  /// Oracle 的 DIRECTORY 对象名
  std::string oracle_directory;
  /// 超时（秒）
  int timeout_sec = 1800;
  /// 协作式暂停/取消控制（可为空）
  std::shared_ptr<JobControl> control;
  /// 进度回调（外部工具备份：实时输出文件增长字节数）
  std::function<void(const TaskProgress&)> on_progress;
};

struct NativeResult {
  bool ok = false;
  bool cancelled = false;
  std::string output;
  uint64_t bytes = 0;
  std::string command;      ///< 实际执行的命令（密码已脱敏）
  std::string stderr_tail;  ///< 最后若干行错误输出
  std::string error;
};

class NativeBackupService {
 public:
  NativeBackupService(DbSession& session, const ConnectionSpec& spec)
      : sess_(session), spec_(spec) {}

  /// 备份为官方格式
  NativeResult backup(const std::string& schema, const NativeBackupOptions& opt);

  /// 从官方格式还原（tool_path 为空 = 默认工具目录里的同名工具）
  NativeResult restore(const std::string& schema, const std::string& input,
                       NativeFormat format,
                       const std::string& tool_path = std::string());

  /// 工具路径（默认 ~/.local/opt/db-tools/bin）
  static void set_tool_dir(const std::string& dir);
  static std::string tool_dir();

  /// 探测某个工具是否可用
  static bool tool_available(const std::string& name);

 private:
  NativeResult run_tool(const std::vector<std::string>& argv,
                        const std::vector<std::pair<std::string, std::string>>& env,
                        const std::string& output_path,
                        int timeout_sec,
                        const std::shared_ptr<JobControl>& control =
                            std::shared_ptr<JobControl>(),
                        const std::function<void(uint64_t)>& on_bytes =
                            std::function<void(uint64_t)>());

  /// 同上，但从 stdin 喂入内容（tsql 需要）
  NativeResult run_tool_with_stdin(
      const std::vector<std::string>& argv,
      const std::vector<std::pair<std::string, std::string>>& env,
      const std::string& output_path, const std::string& stdin_data,
      int timeout_sec,
      const std::shared_ptr<JobControl>& control =
          std::shared_ptr<JobControl>(),
      const std::function<void(uint64_t)>& on_bytes =
          std::function<void(uint64_t)>());

  DbSession& sess_;
  ConnectionSpec spec_;
};

}  // namespace uvcat
