#include "uvcat/db/native_backup.h"
#include "uvcat/fs_compat.h"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

extern char** environ;

namespace uvcat {


namespace {
std::string g_tool_dir;

std::string home_dir() {
  const char* h = std::getenv("HOME");
  return h ? h : "/home/zwy";
}

std::string redact(const std::vector<std::string>& argv) {
  std::ostringstream o;
  bool first = true;
  for (const auto& a : argv) {
    if (!first) o << ' ';
    first = false;
    // 命令行里不应出现密码；出现也打码
    if (a.rfind("--password=", 0) == 0 || a.rfind("-p", 0) == 0 && a.size() > 2)
      o << "<redacted>";
    else
      o << a;
  }
  return o.str();
}

bool file_size(const std::string& p, uint64_t* out) {
  if (uvcat::fs::is_directory(p)) {
    *out = uvcat::fs::directory_size(p);
    return true;
  }
  if (uvcat::fs::file_size(p, out)) return true;
  *out = 0;
  return false;
}

/// 额外参数按空白切成 argv 片段（支持单/双引号包裹），不进 shell
std::vector<std::string> split_extra_opts(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  char quote = 0;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (quote) {
      if (c == quote) quote = 0;
      else cur.push_back(c);
    } else if (c == '\'' || c == '"') {
      quote = c;
    } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      if (!cur.empty()) { out.push_back(cur); cur.clear(); }
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}

}  // namespace

void NativeBackupService::set_tool_dir(const std::string& dir) { g_tool_dir = dir; }

std::string NativeBackupService::tool_dir() {
  if (!g_tool_dir.empty()) return g_tool_dir;
  return home_dir() + "/.local/opt/db-tools/bin";
}

bool NativeBackupService::tool_available(const std::string& name) {
  std::string path = tool_dir() + "/" + name;
  return access(path.c_str(), X_OK) == 0;
}

NativeResult NativeBackupService::run_tool(
    const std::vector<std::string>& argv,
    const std::vector<std::pair<std::string, std::string>>& env,
    const std::string& output_path, int timeout_sec,
    const std::shared_ptr<JobControl>& control,
    const std::function<void(uint64_t)>& on_bytes) {
  NativeResult r;
  r.command = redact(argv);

  // 构造环境：父环境 + 覆盖
  std::vector<std::string> envs;
  for (char** e = environ; *e; ++e) envs.push_back(*e);
  // 补全工具所需库路径（服务自身可能没设）
  {
    const char* h = std::getenv("HOME");
    const std::string home = h ? h : "";
    std::string extra = home + "/.local/opt/libuvcpp/1.15.1/lib:"
                        + home + "/.local/opt/pg-client/lib:"
                        + home + "/.local/opt/sqlite-client/lib:"
                        + UVCAT_REPO_ROOT "/third_party/mysql-client/lib:"
                        + home + "/.local/opt/mongo-client/lib";
    const char* cur = std::getenv("LD_LIBRARY_PATH");
    if (cur && *cur) extra += std::string(":") + cur;
    envs.push_back("LD_LIBRARY_PATH=" + extra);
    envs.push_back("MARIADB_PLUGIN_DIR=" + std::string(
                   UVCAT_REPO_ROOT "/third_party/mysql-client/lib/libmariadb3/plugin"));
  }
  for (const auto& pair : env) {
    const std::string& k = pair.first;
    const std::string& v = pair.second;
    std::string kv = k + "=" + v;
    for (auto it = envs.begin(); it != envs.end();) {
      if (it->rfind(k + "=", 0) == 0) it = envs.erase(it);
      else ++it;
    }
    envs.push_back(kv);
  }
  std::vector<char*> envp;
  for (auto& e : envs) envp.push_back(const_cast<char*>(e.c_str()));
  envp.push_back(nullptr);

  std::vector<char*> argvp;
  for (const auto& a : argv) argvp.push_back(const_cast<char*>(a.c_str()));
  argvp.push_back(nullptr);

  int out_pipe[2];
  if (pipe(out_pipe) != 0) { r.error = "pipe 失败"; return r; }

  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 1, output_path.c_str(),
                                   O_WRONLY | O_CREAT | O_TRUNC, 0644);
  posix_spawn_file_actions_adddup2(&fa, out_pipe[1], 2);   // stderr → pipe

  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
  posix_spawnattr_setpgroup(&attr, 0);   // 子进程自成进程组，pgid == pid

  pid_t pid = -1;
  int rc = posix_spawnp(&pid, argvp[0], &fa, &attr, argvp.data(), envp.data());
  posix_spawnattr_destroy(&attr);
  posix_spawn_file_actions_destroy(&fa);
  close(out_pipe[1]);

  if (rc != 0) {
    close(out_pipe[0]);
    r.error = std::string("启动失败: ") + std::strerror(rc) + " (" + argv[0] + ")";
    return r;
  }
  const pid_t child = pid;
  if (control) control->register_child(child);

  // 边读 stderr 边轮询子进程；支持暂停 / 取消 / 超时。
  std::string err_output;
  char buf[4096];
  auto deadline = time(nullptr) + timeout_sec;
  bool pipe_open = true;
  bool cancel_sent = false;
  time_t cancel_deadline = 0;
  int status = 0;
  while (true) {
    if (pipe_open) {
      struct pollfd pfd{out_pipe[0], POLLIN, 0};
      int pr = poll(&pfd, 1, 150);
      if (pr > 0) {
        ssize_t n = read(out_pipe[0], buf, sizeof buf);
        if (n > 0) {
          if (err_output.size() < 65536) err_output.append(buf, n);
        } else if (n == 0) {
          pipe_open = false;
        } else if (errno != EINTR && errno != EAGAIN) {
          pipe_open = false;
        }
      } else if (pr < 0 && errno != EINTR) {
        pipe_open = false;
      }
    } else {
      struct pollfd dummy;
      dummy.fd = -1;
      dummy.events = 0;
      dummy.revents = 0;
      poll(&dummy, 1, 100);
    }

    if (control && control->is_cancelled() && !cancel_sent) {
      cancel_sent = true;
      r.cancelled = true;
      r.error = "已取消";
      cancel_deadline = time(nullptr) + 2;
      ::kill(-child, SIGTERM);
      ::kill(-child, SIGCONT);
    }
    if (cancel_sent && time(nullptr) >= cancel_deadline)
      ::kill(-child, SIGKILL);

    if (!cancel_sent && r.error.empty() && time(nullptr) > deadline &&
        !(control && control->is_paused())) {
      ::kill(-child, SIGKILL);
      r.error = "超时";
    }

    int st = 0;
    pid_t wr = waitpid(child, &st, WNOHANG);
    if (wr == child) { status = st; break; }
    if (wr < 0 && errno != EINTR) break;

    if (on_bytes && !(control && (control->is_paused() || control->is_cancelled()))) {
      uint64_t sz = 0;
      if (file_size(output_path, &sz)) on_bytes(sz);
    }
  }
  close(out_pipe[0]);
  if (control) control->clear_child(child);

  // 保留 stderr 最后 2KB
  if (err_output.size() > 2048) err_output = err_output.substr(err_output.size() - 2048);
  r.stderr_tail = err_output;
  if (on_bytes && !r.cancelled && !(control && control->is_paused())) {
    uint64_t sz = 0;
    if (file_size(output_path, &sz)) on_bytes(sz);
  }

  if (!r.error.empty()) { r.ok = false; return r; }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    r.error = "退出码 " + std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    return r;
  }
  r.ok = true;
  r.output = output_path;
  file_size(output_path, &r.bytes);
  return r;
}

NativeResult NativeBackupService::run_tool_with_stdin(
    const std::vector<std::string>& argv,
    const std::vector<std::pair<std::string, std::string>>& env,
    const std::string& output_path, const std::string& stdin_data,
    int timeout_sec, const std::shared_ptr<JobControl>& control,
    const std::function<void(uint64_t)>& on_bytes) {
  NativeResult r;
  r.command = redact(argv);

  // 把 stdin 写进临时文件（必须可写路径；output_path 可能是 /dev/null）
  char tmpl[] = "/tmp/uvdb-stdin-XXXXXX";
  int tfd = mkstemp(tmpl);
  if (tfd < 0) { r.error = "mkstemp 失败"; return r; }
  if (write(tfd, stdin_data.data(), stdin_data.size()) < 0) {
    close(tfd); unlink(tmpl); r.error = "写临时文件失败"; return r;
  }
  close(tfd);
  const std::string tmp = tmpl;

  std::vector<std::string> envs;
  for (char** e = environ; *e; ++e) envs.push_back(*e);
  {
    const char* h = std::getenv("HOME");
    const std::string home = h ? h : "/home/zwy";
    std::string extra = home + "/.local/opt/db-tools/lib64:"
                        + home + "/.local/opt/odbc-client/lib:"
                        + home + "/.local/opt/pg-client/lib";
    const char* cur = std::getenv("LD_LIBRARY_PATH");
    if (cur && *cur) extra += std::string(":") + cur;
    envs.push_back("LD_LIBRARY_PATH=" + extra);
  }
  for (const auto& kv : env) {
    const std::string& k = kv.first;
    const std::string& v = kv.second;
    for (auto it = envs.begin(); it != envs.end();) {
      if (it->rfind(k + "=", 0) == 0) it = envs.erase(it);
      else ++it;
    }
    envs.push_back(k + "=" + v);
  }
  std::vector<char*> envp;
  for (auto& e : envs) envp.push_back(const_cast<char*>(e.c_str()));
  envp.push_back(nullptr);

  std::vector<char*> argvp;
  for (const auto& a : argv) argvp.push_back(const_cast<char*>(a.c_str()));
  argvp.push_back(nullptr);

  int err_pipe[2];
  if (pipe(err_pipe) != 0) { r.error = "pipe 失败"; return r; }

  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 0, tmp.c_str(), O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&fa, 1, output_path.c_str(),
                                   O_WRONLY | O_CREAT | O_TRUNC, 0644);
  posix_spawn_file_actions_adddup2(&fa, err_pipe[1], 2);

  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
  posix_spawnattr_setpgroup(&attr, 0);

  pid_t pid = -1;
  int rc = posix_spawnp(&pid, argvp[0], &fa, &attr, argvp.data(), envp.data());
  posix_spawnattr_destroy(&attr);
  posix_spawn_file_actions_destroy(&fa);
  close(err_pipe[1]);

  if (rc != 0) {
    close(err_pipe[0]);
    unlink(tmp.c_str());
    r.error = std::string("启动失败: ") + std::strerror(rc);
    return r;
  }
  const pid_t child = pid;
  if (control) control->register_child(child);

  std::string err_output;
  char buf[4096];
  auto deadline = time(nullptr) + timeout_sec;
  bool pipe_open = true;
  bool cancel_sent = false;
  time_t cancel_deadline = 0;
  int status = 0;
  while (true) {
    if (pipe_open) {
      struct pollfd pfd{err_pipe[0], POLLIN, 0};
      int pr = poll(&pfd, 1, 150);
      if (pr > 0) {
        ssize_t n = read(err_pipe[0], buf, sizeof buf);
        if (n > 0) {
          if (err_output.size() < 65536) err_output.append(buf, n);
        } else if (n == 0) {
          pipe_open = false;
        } else if (errno != EINTR && errno != EAGAIN) {
          pipe_open = false;
        }
      } else if (pr < 0 && errno != EINTR) {
        pipe_open = false;
      }
    } else {
      struct pollfd dummy;
      dummy.fd = -1;
      dummy.events = 0;
      dummy.revents = 0;
      poll(&dummy, 1, 100);
    }
    if (control && control->is_cancelled() && !cancel_sent) {
      cancel_sent = true;
      r.cancelled = true;
      r.error = "已取消";
      cancel_deadline = time(nullptr) + 2;
      ::kill(-child, SIGTERM);
      ::kill(-child, SIGCONT);
    }
    if (cancel_sent && time(nullptr) >= cancel_deadline)
      ::kill(-child, SIGKILL);
    if (!cancel_sent && r.error.empty() && time(nullptr) > deadline &&
        !(control && control->is_paused())) {
      ::kill(-child, SIGKILL);
      r.error = "超时";
    }
    int st = 0;
    pid_t wr = waitpid(child, &st, WNOHANG);
    if (wr == child) { status = st; break; }
    if (wr < 0 && errno != EINTR) break;
    if (on_bytes && !(control && (control->is_paused() || control->is_cancelled()))) {
      uint64_t sz = 0;
      if (file_size(output_path, &sz)) on_bytes(sz);
    }
  }
  close(err_pipe[0]);
  if (control) control->clear_child(child);
  unlink(tmp.c_str());

  if (err_output.size() > 2048) err_output = err_output.substr(err_output.size() - 2048);
  r.stderr_tail = err_output;
  if (!r.error.empty()) return r;
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    r.error = "退出码 " + std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    return r;
  }
  // tsql 的退出码不反映 T-SQL 错误；必须扫输出里的 "Msg NNNN (severity 16"
  // 或 "Error" 行。severity >= 11 才是错误。
  {
    static const char* kErrMarkers[] = {
      "Msg ", "terminating abnormally", "Error:", "错误", "failed",
    };
    bool has_error = false;
    for (const char* m : kErrMarkers) {
      if (err_output.find(m) != std::string::npos) {
        if (std::string(m) == "Msg ") {
          size_t p = err_output.find("Msg ");
          while (p != std::string::npos) {
            size_t sev = err_output.find("(severity ", p);
            if (sev != std::string::npos && sev < p + 40) {
              int s_val = std::atoi(err_output.c_str() + sev + 10);
              if (s_val >= 11) { has_error = true; break; }
            } else if (err_output.compare(p, 4, "Msg ") == 0 &&
                       err_output.find("Level ", p) != std::string::npos) {
              int lv = std::atoi(err_output.c_str() +
                                 err_output.find("Level ", p) + 6);
              if (lv >= 11) { has_error = true; break; }
            }
            p = err_output.find("Msg ", p + 4);
          }
          continue;
        }
        has_error = true;
        break;
      }
    }
    if (has_error) {
      r.error = "T-SQL 报错（见 stderr）";
      return r;
    }
  }
  r.ok = true;
  r.output = output_path;
  file_size(output_path, &r.bytes);
  return r;
}

NativeResult NativeBackupService::backup(const std::string& schema,
                                         const NativeBackupOptions& opt) {
  const std::string backend = sess_.backend();
  const std::string tdir = tool_dir();
  // 每个连接可自定义备份工具路径（完整可执行文件）；为空则用服务器工具目录里的同名工具
  auto tool_path = [&](const std::string& name) -> std::string {
    return opt.dump_tool.empty() ? (tdir + "/" + name) : opt.dump_tool;
  };
  auto have = [&](const std::string& name) -> bool {
    return access(tool_path(name).c_str(), X_OK) == 0;
  };
  auto missing = [&](const char* tool) {
    NativeResult r;
    r.error = std::string("缺少工具 ") + tool + "（" + tool_path(tool) +
              " 不可执行；默认目录 " + tdir + "）";
    return r;
  };
  auto on_bytes = [&opt](uint64_t bytes) {
    if (!opt.on_progress) return;
    TaskProgress p;
    p.percent = -1;
    p.phase = "backup";
    p.processed_bytes = bytes;
    p.total_bytes = 0;
    p.message = "正在执行原生备份工具，已写入 " + std::to_string(bytes) + " 字节";
    opt.on_progress(p);
  };

  // ---------- MySQL / MariaDB ----------
  if (backend == "mysql" || backend == "mariadb") {
    if (!have("mysqldump")) return missing("mysqldump");
    std::vector<std::string> argv = {tool_path("mysqldump"),
      "--host=" + spec_.host, "--port=" + std::to_string(spec_.effective_port()),
      "--user=" + spec_.user,
      "--single-transaction", "--routines", "--triggers", "--events",
      "--default-character-set=utf8mb4", "--hex-blob",
      schema};
    if (!opt.with_data) argv.push_back("--no-data");
    if (!opt.with_schema) argv.push_back("--no-create-info");
    if (!opt.with_routines) argv.push_back("--skip-routines");
    for (const auto& t : opt.tables) { argv.push_back("--tables"); argv.push_back(t); }
    for (const auto& tok : split_extra_opts(opt.extra_opts)) argv.push_back(tok);
    return run_tool(argv, {{"MYSQL_PWD", spec_.password}}, opt.output,
                    opt.timeout_sec, opt.control, on_bytes);
  }

  // ---------- PostgreSQL ----------
  if (backend == "postgres") {
    if (!have("pg_dump")) return missing("pg_dump");
    const bool custom = (opt.format == NativeFormat::PgCustom);
    // pg_dump 的 --dbname 是**数据库名**，不是 schema 名
    const std::string dbname = spec_.database.empty() ? schema : spec_.database;
    const bool schema_is_namespace = (!spec_.database.empty() && spec_.database != schema);
    std::vector<std::string> argv = {tool_path("pg_dump"),
      "--host=" + spec_.host, "--port=" + std::to_string(spec_.effective_port()),
      "--username=" + spec_.user, "--dbname=" + dbname,
      "--no-password"};
    if (schema_is_namespace) argv.push_back("--schema=" + schema);
    if (custom) {
      argv.push_back("--format=custom");
      argv.push_back("--file=" + opt.output);
    } else {
      argv.push_back("--clean");
      argv.push_back("--if-exists");
    }
    if (!opt.with_data) argv.push_back("--schema-only");
    if (!opt.with_schema) argv.push_back("--data-only");
    for (const auto& t : opt.tables) { argv.push_back("--table=" + t); }
    for (const auto& tok : split_extra_opts(opt.extra_opts)) argv.push_back(tok);
    // 自定义格式自己写文件，stdout 为空 → 用 /dev/null 承载
    const std::string out = custom ? "/dev/null" : opt.output;
    auto r = run_tool(argv, {{"PGPASSWORD", spec_.password}}, out,
                      opt.timeout_sec, opt.control, on_bytes);
    if (r.ok) {
      r.output = opt.output;
      file_size(opt.output, &r.bytes);   // custom 写的是 --file，不是 stdout
    }
    return r;
  }

  // ---------- SQLite ----------
  if (backend == "sqlite") {
    NativeResult r;
    std::ifstream in(spec_.database.c_str(), std::ios::binary);
    if (!in) { r.error = "打不开 " + spec_.database; return r; }
    std::ofstream out(opt.output.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) { r.error = "无法写入 " + opt.output; return r; }
    uint64_t total = 0;
    file_size(spec_.database, &total);
    uint64_t done = 0;
    std::vector<char> buf(65536);
    while (in) {
      if (opt.control && !opt.control->checkpoint()) {
        r.cancelled = true;
        r.error = "已取消";
        out.close();
        in.close();
        ::unlink(opt.output.c_str());
        return r;
      }
      in.read(&buf[0], static_cast<std::streamsize>(buf.size()));
      std::streamsize n = in.gcount();
      if (n <= 0) break;
      out.write(&buf[0], n);
      if (!out) {
        r.error = "写入失败: " + opt.output;
        out.close();
        in.close();
        ::unlink(opt.output.c_str());
        return r;
      }
      done += static_cast<uint64_t>(n);
      if (opt.on_progress) {
        TaskProgress p;
        p.phase = "backup";
        p.percent = total > 0 ? static_cast<int>(done * 100 / total) : -1;
        if (p.percent > 99 && done < total) p.percent = 99;
        p.processed_bytes = done;
        p.total_bytes = total;
        p.tables_done = 0;
        p.tables_total = 1;
        p.message = "正在复制 SQLite 文件";
        opt.on_progress(p);
      }
    }
    out.close();
    if (opt.control && opt.control->is_cancelled()) {
      r.cancelled = true;
      r.error = "已取消";
      ::unlink(opt.output.c_str());
      return r;
    }
    r.ok = true; r.output = opt.output;
    r.bytes = done;
    return r;
  }

  // ---------- SQL Server ----------
  // FreeTDS 的 ODBC 驱动**执行不了 BACKUP DATABASE**（会静默失败、不生成文件），
  // 所以必须走 sqlcmd。没有 sqlcmd 时退回 ODBC 并明确告知不可靠。
  if (backend == "sqlserver") {
    const std::string sql =
        "BACKUP DATABASE [" + schema + "] TO DISK = N'" + opt.output +
        "' WITH FORMAT, INIT, COMPRESSION";
    if (have("tsql")) {
      // tsql 从 stdin 读 T-SQL（FreeTDS 原生客户端，支持 BACKUP/RESTORE；
      // 微软的 sqlcmd 在我们的环境里 SQLAllocHandle 失败）
      const std::string in = sql + "\nGO\n";
      std::vector<std::string> argv = {tool_path("tsql"),
        "-H", spec_.host, "-p", std::to_string(spec_.effective_port()),
        "-U", spec_.user, "-P", spec_.password};
      auto r = run_tool_with_stdin(argv, {}, "/dev/null", in, opt.timeout_sec,
                                   opt.control, on_bytes);
      r.command = "tsql: " + sql;
      // .bak 在服务器侧，客户端量不到大小
      r.output = opt.output;
      r.bytes = 0;
      return r;
    }
    // 回退：ODBC 执行（已知不可靠）
    NativeResult r;
    r.command = sql + "  [ODBC 回退，FreeTDS 可能静默失败]";
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { r.error = rs.error; return r; }
    r.ok = true; r.output = opt.output;
    r.stderr_tail = "无 sqlcmd，用 ODBC 执行 BACKUP；FreeTDS 下可能不生成文件，请核对服务器侧";
    return r;
  }

  // ---------- MongoDB ----------
  if (backend == "mongodb") {
    if (!have("mongodump")) return missing("mongodump");
    const bool archive = (opt.format == NativeFormat::MongoArchive);
    std::vector<std::string> argv = {tool_path("mongodump"),
      "--host=" + spec_.host + ":" + std::to_string(spec_.effective_port()),
      "--db=" + schema};
    if (!spec_.user.empty()) {
      argv.push_back("--username=" + spec_.user);
      argv.push_back("--authenticationDatabase=admin");
    }
    if (archive) {
      argv.push_back("--archive=" + opt.output);
    } else {
      argv.push_back("--out=" + opt.output);
    }
    for (const auto& c : opt.tables) { argv.push_back("--collection=" + c); }
    for (const auto& tok : split_extra_opts(opt.extra_opts)) argv.push_back(tok);
    const std::string out = archive ? opt.output : "/dev/null";
    auto r = run_tool(argv, {{"MONGO_PASSWORD", spec_.password}}, out,
                      opt.timeout_sec, opt.control, on_bytes);
    if (r.ok) r.output = opt.output;
    return r;
  }

  // ---------- Oracle（expdp） ----------
  if (backend == "oracle") {
    if (!have("expdp")) return missing("expdp");
    NativeResult r;
    r.error = "Oracle Data Pump 需要服务器侧 DIRECTORY 对象与 expdp 客户端；"
              "当前实现保留入口但未启用（需 EXPDP 二进制与目录授权）";
    return r;
  }

  // ---------- Redis（RDB） ----------
  if (backend == "redis") {
    NativeResult r;
    ResultSet rs = sess_.query("BGSAVE");
    if (!rs.ok) { r.error = "BGSAVE 失败: " + rs.error; return r; }
    r.error = "Redis BGSAVE 已触发；RDB 文件位于服务器侧，需要文件系统访问才能取出"
              "（可配合 CONFIG GET dir / dbfilename 定位）";
    return r;
  }

  NativeResult r;
  r.error = "该后端不支持官方格式备份: " + backend;
  return r;
}

NativeResult NativeBackupService::restore(const std::string& schema,
                                          const std::string& input,
                                          NativeFormat format,
                                          const std::string& restore_tool_override) {
  const std::string backend = sess_.backend();
  const std::string tdir = tool_dir();
  // 每个连接可自定义还原工具路径（完整可执行文件）；为空则用服务器工具目录里的同名工具
  auto tool_path = [&](const std::string& name) -> std::string {
    return restore_tool_override.empty() ? (tdir + "/" + name) : restore_tool_override;
  };
  auto have = [&](const std::string& name) -> bool {
    return access(tool_path(name).c_str(), X_OK) == 0;
  };

  // MySQL：mysql < dump.sql
  if (backend == "mysql" || backend == "mariadb") {
    NativeResult r;
    if (!have("mysql")) {
      r.error = "缺少 mysql 客户端（用于还原 .sql）";
      return r;
    }
    pid_t pid;
    int in_fd = open(input.c_str(), O_RDONLY);
    if (in_fd < 0) { r.error = "打不开 " + input; return r; }
    std::vector<std::string> argv = {tool_path("mysql"),
      "--host=" + spec_.host, "--port=" + std::to_string(spec_.effective_port()),
      "--user=" + spec_.user, schema};
    std::vector<char*> argvp;
    for (auto& a : argv) argvp.push_back(const_cast<char*>(a.c_str()));
    argvp.push_back(nullptr);

    std::vector<std::string> envs;
    for (char** e = environ; *e; ++e) envs.push_back(*e);
    envs.push_back("MYSQL_PWD=" + spec_.password);
    std::vector<char*> envp;
    for (auto& e : envs) envp.push_back(const_cast<char*>(e.c_str()));
    envp.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in_fd, 0);
    int rc = posix_spawnp(&pid, argvp[0], &fa, nullptr, argvp.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    close(in_fd);
    if (rc != 0) { r.error = "启动失败: " + std::string(std::strerror(rc)); return r; }
    int status = 0;
    waitpid(pid, &status, 0);
    r.ok = (WIFEXITED(status) && WEXITSTATUS(status) == 0);
    if (!r.ok) r.error = "mysql 退出码 " + std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    r.output = input;
    return r;
  }

  // PostgreSQL：pg_restore（custom）或 psql（plain）
  if (backend == "postgres") {
    NativeResult r;
    if (format == NativeFormat::PgCustom) {
      if (!have("pg_restore")) { r.error = "缺少 pg_restore"; return r; }
      const std::string dbname = spec_.database.empty() ? schema : spec_.database;
      std::vector<std::string> argv = {tool_path("pg_restore"),
        "--host=" + spec_.host, "--port=" + std::to_string(spec_.effective_port()),
        "--username=" + spec_.user, "--dbname=" + dbname,
        "--clean", "--if-exists", "--no-password", input};
      auto res = run_tool(argv, {{"PGPASSWORD", spec_.password}}, "/dev/null", 3600);
      res.output = input;
      return res;
    }
    r.error = "plain 格式请用 psql -f；本接口支持 PgCustom";
    return r;
  }

  // SQLite：复制回来
  if (backend == "sqlite") {
    NativeResult r;
    std::error_code ec;
    uvcat::fs::copy_file(input, spec_.database);
    if (ec) { r.error = ec.message(); return r; }
    r.ok = true; r.output = spec_.database;
    return r;
  }

  // SQL Server：RESTORE（同样必须走 sqlcmd）
  if (backend == "sqlserver") {
    // RESTORE 需要 MOVE：备份里保存的是**源库**的逻辑文件名，
    // 直接还原到不同库会因物理文件路径冲突失败。
    // 先查逻辑名，再拼 MOVE 子句。
    // FILELISTONLY 也走 tsql（ODBC/FreeTDS 对 RESTORE 系列同样静默失败）
    std::string logical_data = schema, logical_log = schema + "_log";
    if (have("tsql")) {
      const std::string fl_sql =
          "SET NOCOUNT ON\nRESTORE FILELISTONLY FROM DISK = N'" + input + "'\nGO\n";
      std::vector<std::string> fl_argv = {tool_path("tsql"),
        "-H", spec_.host, "-p", std::to_string(spec_.effective_port()),
        "-U", spec_.user, "-P", spec_.password};
      auto fl_r = run_tool_with_stdin(fl_argv, {}, "/tmp/uvdb-fl.txt",
                                      fl_sql, 60);
      if (fl_r.ok) {
        std::ifstream f("/tmp/uvdb-fl.txt");
        std::string line;
        while (std::getline(f, line)) {
          // 跳过 tsql 的提示行与表头
          if (line.empty()) continue;
          if (line.rfind("locale ", 0) == 0) continue;
          if (line.rfind("using ", 0) == 0) continue;
          if (line.find('\t') == std::string::npos) continue;
          std::vector<std::string> cols;
          std::string cur;
          for (char c : line) {
            if (c == '\t') { cols.push_back(cur); cur.clear(); }
            else if (c != '\r') cur.push_back(c);
          }
          cols.push_back(cur);
          if (cols.size() < 3) continue;
          // 第一列可能带 "1> 2> 3> " 前缀
          std::string name = cols[0];
          auto sp = name.rfind("> ");
          if (sp != std::string::npos) name = name.substr(sp + 2);
          if (cols[2] == "D") logical_data = name;
          else if (cols[2] == "L") logical_log = name;
        }
        f.close();
        unlink("/tmp/uvdb-fl.txt");
      }
    }
    // 必须：
    //   1. 在 master 上执行（不能在被还原的库上）
    //   2. 先切 SINGLE_USER 踢掉所有连接（否则 "database is in use"）
    const std::string sql =
        "USE master\nGO\n"
        "IF DB_ID('" + schema + "') IS NOT NULL "
        "ALTER DATABASE [" + schema + "] SET SINGLE_USER WITH ROLLBACK IMMEDIATE\nGO\n"
        "RESTORE DATABASE [" + schema + "] FROM DISK = N'" + input + "' "
        "WITH REPLACE, RECOVERY, "
        "MOVE N'" + logical_data + "' TO N'/var/opt/mssql/data/" + schema + ".mdf', "
        "MOVE N'" + logical_log + "' TO N'/var/opt/mssql/data/" + schema + "_log.ldf'\nGO\n"
        "ALTER DATABASE [" + schema + "] SET MULTI_USER";
    if (have("tsql")) {
      const std::string in = sql + "\nGO\n";
      std::vector<std::string> argv = {tool_path("tsql"),
        "-H", spec_.host, "-p", std::to_string(spec_.effective_port()),
        "-U", spec_.user, "-P", spec_.password};
      auto r = run_tool_with_stdin(argv, {}, "/dev/null", in, 3600);
      r.command = "tsql: " + sql;
      // 把生成 SQL 附在 stderr 前，便于对照（成功时也无害）
      r.output = input;
      return r;
    }
    NativeResult r;
    r.error = "RESTORE DATABASE 需要 tsql（FreeTDS ODBC 不支持）";
    return r;
  }

  // MongoDB：mongorestore
  if (backend == "mongodb") {
    if (!have("mongorestore")) {
      NativeResult r; r.error = "缺少 mongorestore"; return r;
    }
    std::vector<std::string> argv = {tool_path("mongorestore"),
      "--host=" + spec_.host + ":" + std::to_string(spec_.effective_port()),
      "--nsInclude=" + schema + ".*", "--drop"};
    if (format == NativeFormat::MongoArchive) argv.push_back("--archive=" + input);
    else argv.push_back(input);
    if (!spec_.user.empty()) {
      argv.push_back("--username=" + spec_.user);
      argv.push_back("--authenticationDatabase=admin");
    }
    auto res = run_tool(argv, {{"MONGO_PASSWORD", spec_.password}}, "/dev/null", 3600);
    res.output = input;
    return res;
  }

  NativeResult r;
  r.error = "该后端不支持此官方格式还原: " + backend;
  return r;
}

}  // namespace uvcat
