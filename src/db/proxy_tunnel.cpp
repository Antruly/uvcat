/**
 * HTTP CONNECT / SOCKS5 代理隧道实现 —— 见 include/uvcat/db/proxy_tunnel.h。
 */
#include "uvcat/db/proxy_tunnel.h"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <sstream>

namespace uvcat {

namespace {

bool is_safe_host(const std::string& h) {
  if (h.empty() || h.size() > 253) return false;
  for (unsigned char c : h) {
    if (std::isalnum(c) || c == '.' || c == '-' || c == '_' || c == ':' ||
        c == '[' || c == ']')
      continue;
    return false;
  }
  return true;
}

std::string base64_encode_simple(const std::string& in) {
  static const char* tab =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  size_t i = 0;
  while (i < in.size()) {
    const unsigned char a = static_cast<unsigned char>(in[i]);
    const unsigned char b = i + 1 < in.size() ? static_cast<unsigned char>(in[i + 1]) : 0;
    const unsigned char c = i + 2 < in.size() ? static_cast<unsigned char>(in[i + 2]) : 0;
    out.push_back(tab[a >> 2]);
    out.push_back(tab[((a & 3) << 4) | (b >> 4)]);
    out.push_back(i + 1 < in.size() ? tab[((b & 15) << 2) | (c >> 6)] : '=');
    out.push_back(i + 2 < in.size() ? tab[c & 63] : '=');
    i += 3;
  }
  return out;
}

bool send_all(int fd, const void* data, size_t n) {
  const char* p = static_cast<const char*>(data);
  size_t off = 0;
  while (off < n) {
    const ssize_t w = ::send(fd, p + off, n - off, 0);
    if (w <= 0) {
      if (w < 0 && errno == EINTR) continue;
      return false;
    }
    off += static_cast<size_t>(w);
  }
  return true;
}

bool recv_exact(int fd, void* data, size_t n) {
  char* p = static_cast<char*>(data);
  size_t off = 0;
  while (off < n) {
    const ssize_t r = ::recv(fd, p + off, n - off, 0);
    if (r <= 0) {
      if (r < 0 && errno == EINTR) continue;
      return false;
    }
    off += static_cast<size_t>(r);
  }
  return true;
}

int connect_host(const std::string& host, uint16_t port, std::string* err) {
  struct addrinfo hints;
  std::memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* res = nullptr;
  const std::string ps = std::to_string(port);
  const int gai = ::getaddrinfo(host.c_str(), ps.c_str(), &hints, &res);
  if (gai != 0) {
    if (err) *err = std::string("解析代理地址失败: ") + gai_strerror(gai);
    return -1;
  }
  int fd = -1;
  for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
    fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) continue;
    struct timeval tv;
    tv.tv_sec = 10;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
    ::close(fd);
    fd = -1;
  }
  ::freeaddrinfo(res);
  if (fd < 0 && err) *err = "无法连接代理服务器 " + host + ":" + ps;
  return fd;
}

}  // namespace

bool validate_proxy_spec(const ConnectionSpec& spec, std::string* err) {
  if (spec.proxy_type.empty()) return true;
  if (spec.proxy_type != "http" && spec.proxy_type != "socks5") {
    if (err) *err = "proxy.type 只支持 http / socks5";
    return false;
  }
  if (!is_safe_host(spec.proxy_host)) {
    if (err) *err = "proxy.host 不能为空且只允许主机名/IP 字符";
    return false;
  }
  if (spec.proxy_port == 0) {
    if (err) *err = "proxy.port 必须在 1..65535 之间";
    return false;
  }
  for (char c : spec.proxy_user)
    if (static_cast<unsigned char>(c) < 0x20) {
      if (err) *err = "proxy.user 不能包含控制字符";
      return false;
    }
  for (char c : spec.proxy_password)
    if (static_cast<unsigned char>(c) < 0x20) {
      if (err) *err = "proxy.password 不能包含控制字符";
      return false;
    }
  return true;
}

ProxyTunnel::~ProxyTunnel() { close(); }

bool ProxyTunnel::exited() const {
  return exited_.load(std::memory_order_acquire) ||
         (state_ && state_->exited.load(std::memory_order_acquire));
}

std::string ProxyTunnel::error_tail() const {
  if (!state_) return std::string();
  std::lock_guard<std::mutex> lk(state_->mu);
  if (state_->error.size() <= 500) return state_->error;
  return state_->error.substr(state_->error.size() - 500);
}

bool ProxyTunnel::handshake(int fd, const ConnectionSpec& spec,
                            const std::string& host, uint16_t port,
                            std::string* err) {
  if (spec.proxy_type == "http") {
    std::ostringstream req;
    req << "CONNECT " << host << ":" << port << " HTTP/1.1\r\n"
        << "Host: " << host << ":" << port << "\r\n";
    if (!spec.proxy_user.empty() || !spec.proxy_password.empty()) {
      const std::string cred = spec.proxy_user + ":" + spec.proxy_password;
      req << "Proxy-Authorization: Basic " << base64_encode_simple(cred)
          << "\r\n";
    }
    req << "\r\n";
    const std::string r = req.str();
    if (!send_all(fd, r.data(), r.size())) {
      if (err) *err = "向 HTTP 代理发送 CONNECT 失败";
      return false;
    }
    std::string resp;
    char buf[1024];
    while (resp.size() < 8192 && resp.find("\r\n\r\n") == std::string::npos) {
      const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
      if (n <= 0) {
        if (n < 0 && errno == EINTR) continue;
        break;
      }
      resp.append(buf, static_cast<size_t>(n));
    }
    if (resp.find("\r\n\r\n") == std::string::npos) {
      if (err) *err = "HTTP 代理响应不完整";
      return false;
    }
    const size_t eol = resp.find("\r\n");
    const std::string status = resp.substr(0, eol);
    // "HTTP/1.1 200 Connection established"
    const size_t sp = status.find(' ');
    int code = 0;
    if (sp != std::string::npos) {
      try { code = std::stoi(status.substr(sp + 1, 4)); } catch (...) { code = 0; }
    }
    if (code != 200) {
      if (err) *err = "HTTP 代理拒绝 CONNECT: " + status;
      return false;
    }
    return true;
  }
  // SOCKS5
  unsigned char greet[4] = {0x05, 0x01, 0x00, 0x00};
  size_t glen = 3;
  if (!spec.proxy_user.empty() || !spec.proxy_password.empty()) {
    greet[1] = 0x02;
    greet[2] = 0x00;
    greet[3] = 0x02;
    glen = 4;
  }
  if (!send_all(fd, greet, glen)) {
    if (err) *err = "向 SOCKS5 代理发送握手失败";
    return false;
  }
  unsigned char rep[2];
  if (!recv_exact(fd, rep, 2) || rep[0] != 0x05) {
    if (err) *err = "SOCKS5 代理握手响应非法";
    return false;
  }
  if (rep[1] == 0x02) {
    const std::string& u = spec.proxy_user;
    const std::string& p = spec.proxy_password;
    if (u.size() > 255 || p.size() > 255) {
      if (err) *err = "SOCKS5 用户名/口令过长";
      return false;
    }
    std::string auth;
    auth.push_back(0x01);
    auth.push_back(static_cast<char>(u.size()));
    auth += u;
    auth.push_back(static_cast<char>(p.size()));
    auth += p;
    if (!send_all(fd, auth.data(), auth.size())) {
      if (err) *err = "SOCKS5 发送认证失败";
      return false;
    }
    unsigned char ar[2];
    if (!recv_exact(fd, ar, 2) || ar[0] != 0x01) {
      if (err) *err = "SOCKS5 认证响应非法";
      return false;
    }
    if (ar[1] != 0x00) {
      if (err) *err = "SOCKS5 认证失败";
      return false;
    }
  } else if (rep[1] != 0x00) {
    if (err) *err = "SOCKS5 代理要求不支持的认证方式";
    return false;
  }
  if (host.size() > 255) {
    if (err) *err = "目标主机名过长";
    return false;
  }
  std::string req;
  req.push_back(0x05);
  req.push_back(0x01);  // CONNECT
  req.push_back(0x00);
  req.push_back(0x03);  // DOMAINNAME
  req.push_back(static_cast<char>(host.size()));
  req += host;
  req.push_back(static_cast<char>((port >> 8) & 0xff));
  req.push_back(static_cast<char>(port & 0xff));
  if (!send_all(fd, req.data(), req.size())) {
    if (err) *err = "SOCKS5 发送 CONNECT 失败";
    return false;
  }
  unsigned char hdr[4];
  if (!recv_exact(fd, hdr, 4) || hdr[0] != 0x05) {
    if (err) *err = "SOCKS5 CONNECT 响应非法";
    return false;
  }
  if (hdr[1] != 0x00) {
    if (err) *err = "SOCKS5 CONNECT 失败（rep=" +
                    std::to_string(static_cast<int>(hdr[1])) + "）";
    return false;
  }
  size_t skip = 0;
  if (hdr[3] == 0x01) skip = 4 + 2;
  else if (hdr[3] == 0x04) skip = 16 + 2;
  else if (hdr[3] == 0x03) {
    unsigned char l = 0;
    if (!recv_exact(fd, &l, 1)) return false;
    skip = static_cast<size_t>(l) + 2;
  } else {
    if (err) *err = "SOCKS5 返回未知地址类型";
    return false;
  }
  if (skip > 0) {
    std::vector<char> junk(skip);
    if (!recv_exact(fd, junk.data(), skip)) return false;
  }
  return true;
}

std::shared_ptr<ProxyTunnel> ProxyTunnel::open(const ConnectionSpec& spec,
                                               const std::string& target_host,
                                               uint16_t target_port,
                                               std::string* err) {
  if (!validate_proxy_spec(spec, err)) return nullptr;
  if (target_host.empty() || target_port == 0) {
    if (err) *err = "代理目标地址为空";
    return nullptr;
  }
  // 监听本地随机端口
  const int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (lfd < 0) {
    if (err) *err = "创建本地监听 socket 失败";
    return nullptr;
  }
  int one = 1;
  ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(lfd, reinterpret_cast<struct sockaddr*>(&addr), sizeof addr) != 0 ||
      ::listen(lfd, 16) != 0) {
    ::close(lfd);
    if (err) *err = "绑定本地代理端口失败";
    return nullptr;
  }
  socklen_t alen = sizeof addr;
  ::getsockname(lfd, reinterpret_cast<struct sockaddr*>(&addr), &alen);
  const uint16_t lport = ntohs(addr.sin_port);

  // 预握手：验证代理可达且认证正确
  {
    std::string herr;
    const int pfd = connect_host(spec.proxy_host, spec.proxy_port, &herr);
    if (pfd < 0) {
      ::close(lfd);
      if (err) *err = herr;
      return nullptr;
    }
    const bool ok = handshake(pfd, spec, target_host, target_port, &herr);
    ::close(pfd);
    if (!ok) {
      ::close(lfd);
      if (err) *err = herr;
      return nullptr;
    }
  }

  std::shared_ptr<ProxyTunnel> t(new ProxyTunnel());
  t->state_ = std::make_shared<State>();
  t->state_->spec = spec;
  t->state_->target_host = target_host;
  t->state_->target_port = target_port;
  t->state_->listen_fd.store(lfd);
  t->local_port_ = lport;
  auto st = t->state_;
  t->accept_thread_ = std::thread([st, lport]() { accept_loop(st, lport); });
  return t;
}

void ProxyTunnel::accept_loop(std::shared_ptr<State> st, uint16_t /*port*/) {
  for (;;) {
    if (st->stop.load(std::memory_order_acquire)) break;
    const int lfd = st->listen_fd.load();
    if (lfd < 0) break;
    const int cfd = ::accept(lfd, nullptr, nullptr);
    if (cfd < 0) {
      if (errno == EINTR) continue;
      if (st->stop.load()) break;
      {
        std::lock_guard<std::mutex> lk(st->mu);
        st->error = "代理隧道监听已退出: " + std::string(std::strerror(errno));
      }
      st->exited.store(true);
      break;
    }
    {
      std::lock_guard<std::mutex> lk(st->mu);
      st->active_fds.push_back(cfd);
    }
    std::thread([st, cfd]() { serve_client(st, cfd); }).detach();
  }
}

void ProxyTunnel::serve_client(std::shared_ptr<State> st, int client_fd) {
  auto cleanup = [st, client_fd](int pfd) {
    if (pfd >= 0) ::close(pfd);
    ::close(client_fd);
    std::lock_guard<std::mutex> lk(st->mu);
    for (auto it = st->active_fds.begin(); it != st->active_fds.end(); ++it)
      if (*it == client_fd) { st->active_fds.erase(it); break; }
  };
  std::string herr;
  const int pfd = connect_host(st->spec.proxy_host, st->spec.proxy_port, &herr);
  if (pfd < 0) {
    std::lock_guard<std::mutex> lk(st->mu);
    st->error = herr;
    cleanup(-1);
    return;
  }
  if (!handshake(pfd, st->spec, st->target_host, st->target_port, &herr)) {
    std::lock_guard<std::mutex> lk(st->mu);
    st->error = herr;
    cleanup(pfd);
    return;
  }
  // 双向转发
  for (;;) {
    struct pollfd fds[2];
    fds[0].fd = client_fd;
    fds[0].events = POLLIN;
    fds[0].revents = 0;
    fds[1].fd = pfd;
    fds[1].events = POLLIN;
    fds[1].revents = 0;
    const int pr = ::poll(fds, 2, 1000);
    if (pr < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (st->stop.load()) break;
    bool done = false;
    for (int i = 0; i < 2; ++i) {
      if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
      char buf[65536];
      const ssize_t n = ::recv(fds[i].fd, buf, sizeof buf, 0);
      if (n <= 0) { done = true; break; }
      const int outfd = i == 0 ? pfd : client_fd;
      if (!send_all(outfd, buf, static_cast<size_t>(n))) { done = true; break; }
    }
    if (done) break;
  }
  cleanup(pfd);
}

void ProxyTunnel::close() {
  if (closed_) return;
  closed_ = true;
  if (state_) {
    state_->stop.store(true);
    const int lfd = state_->listen_fd.exchange(-1);
    if (lfd >= 0) {
      ::shutdown(lfd, SHUT_RDWR);
      ::close(lfd);
    }
    std::vector<int> fds;
    {
      std::lock_guard<std::mutex> lk(state_->mu);
      fds = state_->active_fds;
    }
    for (int fd : fds) ::shutdown(fd, SHUT_RDWR);
  }
  if (accept_thread_.joinable()) accept_thread_.join();
}

}  // namespace uvcat
