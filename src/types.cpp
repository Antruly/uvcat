#include "uvcat/types.h"
#include <sstream>
#include <iomanip>

namespace uvcat {

namespace {
/// URL 用户名/密码中需要转义的字符
std::string url_encode(const std::string& s) {
  std::ostringstream out;
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out << c;
    } else {
      out << '%' << std::hex << std::uppercase
          << std::setw(2) << std::setfill('0') << static_cast<int>(c);
    }
  }
  return out.str();
}
}  // namespace

std::string ConnectionSpec::to_dsn() const {
  std::ostringstream dsn;
  dsn << to_string(kind) << "://";

  if (!user.empty()) {
    dsn << url_encode(user);
    if (!password.empty()) {
      dsn << ':' << url_encode(password);
    }
    dsn << '@';
  }

  // SQLite 用文件路径而非 host:port
  if (kind == DbKind::SQLite) {
    dsn << database;
    return dsn.str();
  }

  dsn << host;
  if (kind != DbKind::MongoDB && effective_port()) {
    dsn << ':' << effective_port();
  }
  if (!database.empty()) {
    dsn << '/' << database;
  }
  // ? 参数：MySQL 的 charset + SSL
  std::ostringstream opts;
  if (kind == DbKind::MySQL || kind == DbKind::MariaDB) {
    if (!charset.empty()) opts << "&charset=" << charset;
    if (!ssl_mode.empty()) opts << "&sslmode=" << ssl_mode;
    if (!ssl_ca.empty()) opts << "&ssl-ca=" << ssl_ca;
    if (!ssl_cert.empty()) opts << "&ssl-cert=" << ssl_cert;
    if (!ssl_key.empty()) opts << "&ssl-key=" << ssl_key;
  } else if (kind == DbKind::PostgreSQL) {
    if (!ssl_mode.empty()) opts << "&sslmode=" << ssl_mode;
  }
  std::string o = opts.str();
  if (!o.empty()) {
    // 去掉开头的 &
    dsn << '?' << o.substr(1);
  }
  return dsn.str();
}

}  // namespace uvcat
