// Windows stubs for modules that depend on POSIX process control / raw
// sockets. The web service core, storage, backup archives and all database
// backends provided by libuvcpp work on Windows; these optional features
// return an explicit unsupported error instead of silently misbehaving.
#ifdef _WIN32

#include "uvcat/terminal.h"
#include "uvcat/db/native_backup.h"
#include "uvcat/db/proxy_tunnel.h"
#include "uvcat/db/ssh_tunnel.h"

#include <direct.h>
#include <string>

namespace uvcat {

// --- terminal ---------------------------------------------------------------
std::string terminal_default_cwd() {
  char buf[4096];
  if (_getcwd(buf, sizeof(buf))) return std::string(buf);
  return ".";
}

bool terminal_resolve_cwd(const std::string&, std::string* out,
                          std::string* error) {
  if (out) out->clear();
  if (error) *error = "Windows build does not support terminal commands";
  return false;
}

TerminalExecResult run_terminal_command(const std::string&, const std::string&,
                                        long long) {
  TerminalExecResult r;
  r.ok = false;
  r.exit_code = -1;
  r.code = "unsupported";
  r.error = "Windows build does not support terminal commands";
  return r;
}

// --- SSH tunnel -------------------------------------------------------------
bool validate_ssh_spec(const ConnectionSpec& spec, std::string* err) {
  if (!spec.has_ssh()) return true;
  if (err) *err = "Windows build does not support SSH tunnels";
  return false;
}

SshTunnel::SshTunnel(uint16_t local_port) : local_port_(local_port) {}
SshTunnel::~SshTunnel() { close(); }

std::shared_ptr<SshTunnel> SshTunnel::open(const ConnectionSpec& spec,
                                           std::string* err) {
  if (!validate_ssh_spec(spec, err) && err && err->empty())
    *err = "Windows build does not support SSH tunnels";
  return nullptr;
}

bool SshTunnel::spawn(const ConnectionSpec&, std::string*) { return false; }
void SshTunnel::monitor_loop() {}
void SshTunnel::append_stderr(const char*, size_t) {}

std::string SshTunnel::stderr_tail(size_t) const { return std::string(); }
void SshTunnel::close() {}

// --- Proxy tunnel -----------------------------------------------------------
bool validate_proxy_spec(const ConnectionSpec& spec, std::string* err) {
  if (spec.proxy_type.empty()) return true;
  if (err) *err = "Windows build does not support HTTP/SOCKS5 proxy tunnels";
  return false;
}

ProxyTunnel::~ProxyTunnel() { close(); }

std::shared_ptr<ProxyTunnel> ProxyTunnel::open(const ConnectionSpec& spec,
                                               const std::string&,
                                               uint16_t, std::string* err) {
  if (!validate_proxy_spec(spec, err) && err && err->empty())
    *err = "Windows build does not support HTTP/SOCKS5 proxy tunnels";
  return nullptr;
}

bool ProxyTunnel::exited() const {
  return exited_.load(std::memory_order_acquire);
}

std::string ProxyTunnel::error_tail() const { return std::string(); }
void ProxyTunnel::close() {}

// --- native tool backup / restore -------------------------------------------
namespace {
std::string& win_tool_dir() {
  static std::string dir;
  return dir;
}
}  // namespace

NativeResult NativeBackupService::backup(const std::string&,
                                         const NativeBackupOptions&) {
  NativeResult r;
  r.ok = false;
  r.error = "Windows build does not support external dump/restore tools";
  return r;
}

NativeResult NativeBackupService::restore(const std::string&, const std::string&,
                                          NativeFormat,
                                          const std::string&) {
  NativeResult r;
  r.ok = false;
  r.error = "Windows build does not support external dump/restore tools";
  return r;
}

void NativeBackupService::set_tool_dir(const std::string& dir) {
  win_tool_dir() = dir;
}

std::string NativeBackupService::tool_dir() { return win_tool_dir(); }

bool NativeBackupService::tool_available(const std::string&) { return false; }

}  // namespace uvcat

#endif  // _WIN32
