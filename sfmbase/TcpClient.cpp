// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
// Copyright (C) 2026 Kenji Rikitake, JJ1BDX
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "TcpClient.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <system_error>

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <fmt/format.h>

namespace {

using Clock = std::chrono::steady_clock;

// Linux suppresses SIGPIPE per call; macOS uses the SO_NOSIGPIPE socket
// option set in connect().
#ifdef MSG_NOSIGNAL
constexpr int send_flags = MSG_NOSIGNAL;
#else
constexpr int send_flags = 0;
#endif

std::string errno_message(int err) {
  return std::system_category().message(err);
}

// Format a socket address as "address:port", or "[address]:port" for IPv6.
std::string format_address(const sockaddr *addr, socklen_t addrlen) {
  char host[NI_MAXHOST];
  char serv[NI_MAXSERV];
  if (::getnameinfo(addr, addrlen, host, sizeof(host), serv, sizeof(serv),
                    NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
    return "(unknown address)";
  }
  if (addr->sa_family == AF_INET6) {
    return fmt::format("[{}]:{}", host, serv);
  }
  return fmt::format("{}:{}", host, serv);
}

// Wait for a non-blocking connect() on fd to finish within timeout. Returns
// true on success; otherwise sets err to an errno value (ECANCELED when
// *cancel became true, checked at least every 100 ms; cancel may be nullptr).
bool wait_connect(int fd, std::chrono::milliseconds timeout,
                  const std::atomic_bool *cancel, int &err) {
  constexpr std::chrono::milliseconds cancel_slice{100};
  const Clock::time_point deadline = Clock::now() + timeout;
  for (;;) {
    if (cancel != nullptr && cancel->load()) {
      err = ECANCELED;
      return false;
    }
    const std::chrono::milliseconds remaining =
        std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    const int wait_ms = static_cast<int>(
        std::clamp(remaining, std::chrono::milliseconds(0), cancel_slice)
            .count());
    pollfd pfd{fd, POLLOUT, 0};
    const int r = ::poll(&pfd, 1, wait_ms);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      err = errno;
      return false;
    }
    if (r == 0) {
      if (Clock::now() >= deadline) {
        err = ETIMEDOUT;
        return false;
      }
      continue;
    }
    int so_error = 0;
    socklen_t len = sizeof(so_error);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len) < 0) {
      err = errno;
      return false;
    }
    if (so_error != 0) {
      err = so_error;
      return false;
    }
    return true;
  }
}

// Prepare a new socket before connect(): close-on-exec, non-blocking, and
// on macOS no SIGPIPE. SO_NOSIGPIPE is set here because setsockopt() can
// fail on a connection the peer has already reset. Returns 0 or an errno
// value.
int prepare_socket(int fd) {
  const int flags = ::fcntl(fd, F_GETFL, 0);
  if (flags < 0 || ::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
      ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    return errno;
  }
#ifdef SO_NOSIGPIPE
  const int one = 1;
  if (::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0) {
    return errno;
  }
#endif
  return 0;
}

// Set the options of a connected socket. They only improve latency and
// dead-peer detection, so a failure is ignored.
void set_connected_options(int fd) {
  const int one = 1;
  (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  (void)::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
}

} // namespace

// class TcpClient

TcpClient::TcpClient() : m_rxbuf(rx_buffer_size) {}

TcpClient::~TcpClient() { close(); }

bool TcpClient::connect(const std::string &host, const std::string &port,
                        std::chrono::milliseconds timeout, std::string &error,
                        const std::atomic_bool *cancel) {
  close();
  m_shutdown.store(false);
  m_peer.clear();
  set_error(std::string());

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  // No AI_ADDRCONFIG: with it, getaddrinfo() can drop all IPv6 results,
  // ::1 included, on a host whose only IPv6 address is the loopback. An
  // unusable address family fails quickly in connect(), and the next
  // address is tried.
  hints.ai_flags = AI_NUMERICSERV;

  addrinfo *res_raw = nullptr;
  const int gai = ::getaddrinfo(host.c_str(), port.c_str(), &hints, &res_raw);
  if (gai != 0) {
    const std::string reason =
        (gai == EAI_SYSTEM) ? errno_message(errno) : ::gai_strerror(gai);
    error = fmt::format("cannot resolve {}:{}: {}", host, port, reason);
    return false;
  }
  const std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> res(
      res_raw, &::freeaddrinfo);

  std::string failures;
  for (const addrinfo *ai = res.get(); ai != nullptr; ai = ai->ai_next) {
    const std::string address = format_address(ai->ai_addr, ai->ai_addrlen);
    int err = 0;
    const int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
      err = errno;
    } else {
      err = prepare_socket(fd);
      if (err == 0 && ::connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
        // A non-blocking connect() interrupted by a signal continues
        // asynchronously, as with EINPROGRESS.
        if (errno == EINPROGRESS || errno == EINTR) {
          wait_connect(fd, timeout, cancel, err);
        } else {
          err = errno;
        }
      }
      if (err == 0) {
        set_connected_options(fd);
        m_fd.store(fd);
        m_peer = fmt::format("{}:{} ({})", host, port, address);
        return true;
      }
      ::close(fd);
    }
    if (err == ECANCELED) {
      error = fmt::format("connecting to {}:{} was cancelled", host, port);
      return false;
    }
    if (!failures.empty()) {
      failures += "; ";
    }
    failures += fmt::format("{}: {}", address, errno_message(err));
  }
  error = fmt::format("cannot connect to {}:{}: {}", host, port,
                      failures.empty() ? "no address" : failures);
  return false;
}

int TcpClient::set_receive_buffer(int bytes) {
  const int fd = m_fd.load();
  if (fd < 0) {
    return 0;
  }
  // macOS refuses a size above kern.ipc.maxsockbuf instead of clamping it;
  // the current size is reported in that case too.
  (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
  int granted = 0;
  socklen_t len = sizeof(granted);
  if (::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &granted, &len) < 0) {
    return 0;
  }
  return granted;
}

TcpClient::Result TcpClient::wait_fd(short events,
                                     std::chrono::milliseconds timeout,
                                     const std::atomic_bool *cancel) {
  const Clock::time_point deadline = Clock::now() + timeout;
  for (;;) {
    if (m_shutdown.load() || (cancel != nullptr && cancel->load())) {
      return Result::Cancelled;
    }
    const int fd = m_fd.load();
    if (fd < 0) {
      set_error("not connected");
      return Result::Error;
    }
    const std::chrono::milliseconds remaining =
        std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    const std::chrono::milliseconds slice =
        std::clamp(remaining, std::chrono::milliseconds(0),
                   std::chrono::milliseconds(poll_slice));
    pollfd pfd{fd, events, 0};
    const int r = ::poll(&pfd, 1, static_cast<int>(slice.count()));
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      set_error(fmt::format("poll: {}", errno_message(errno)));
      return Result::Error;
    }
    if (r == 0) {
      if (Clock::now() >= deadline) {
        return Result::Timeout;
      }
      continue;
    }
    if ((pfd.revents & POLLNVAL) != 0) {
      set_error("poll: invalid descriptor");
      return Result::Error;
    }
    // Readable, writable, hung up or failed: the next recv() or send()
    // reports which.
    return Result::Ok;
  }
}

TcpClient::Result TcpClient::read_exact(void *dst, std::size_t len,
                                        std::chrono::milliseconds idle_timeout,
                                        const std::atomic_bool *cancel) {
  return read_exact(dst, len, idle_timeout, Deadline::max(), cancel);
}

TcpClient::Result TcpClient::read_exact(void *dst, std::size_t len,
                                        std::chrono::milliseconds idle_timeout,
                                        Deadline deadline,
                                        const std::atomic_bool *cancel) {
  std::uint8_t *out = static_cast<std::uint8_t *>(dst);
  while (len > 0) {
    // Checked on every pass, so that a stream of arriving data does not
    // delay cancellation.
    if (cancel != nullptr && cancel->load()) {
      return Result::Cancelled;
    }
    // Serve buffered bytes first.
    if (m_rx_pos < m_rx_end) {
      const std::size_t n = std::min(len, m_rx_end - m_rx_pos);
      std::memcpy(out, m_rxbuf.data() + m_rx_pos, n);
      m_rx_pos += n;
      out += n;
      len -= n;
      continue;
    }
    if (m_shutdown.load()) {
      return Result::Cancelled;
    }
    const int fd = m_fd.load();
    if (fd < 0) {
      set_error("not connected");
      return Result::Error;
    }
    // A request at least as large as the buffer goes straight to dst;
    // a smaller one refills the buffer, which may also hold the start of
    // the next message.
    const bool direct = len >= rx_buffer_size;
    const ssize_t r = direct ? ::recv(fd, out, len, 0)
                             : ::recv(fd, m_rxbuf.data(), rx_buffer_size, 0);
    if (r > 0) {
      const std::size_t got = static_cast<std::size_t>(r);
      if (direct) {
        out += got;
        len -= got;
      } else {
        m_rx_pos = 0;
        m_rx_end = got;
      }
      continue;
    }
    if (r == 0) {
      if (m_shutdown.load()) {
        return Result::Cancelled;
      }
      // An orderly close has no system error; drop an older message so that
      // the caller does not report it with this result.
      set_error(std::string());
      return Result::Closed;
    }
    const int err = errno;
    if (err == EINTR) {
      continue;
    }
    if (err == EAGAIN || err == EWOULDBLOCK) {
      // Data arriving slowly restarts the idle timeout on every wait; the
      // deadline bounds the whole read.
      std::chrono::milliseconds wait = idle_timeout;
      if (deadline != Deadline::max()) {
        const Clock::time_point now = Clock::now();
        if (now >= deadline) {
          return Result::Timeout;
        }
        wait = std::min(
            wait, std::chrono::ceil<std::chrono::milliseconds>(deadline - now));
      }
      const Result w = wait_fd(POLLIN, wait, cancel);
      if (w != Result::Ok) {
        return w;
      }
      continue;
    }
    if (m_shutdown.load()) {
      return Result::Cancelled;
    }
    if (err == ECONNRESET) {
      set_error(fmt::format("recv: {}", errno_message(err)));
      return Result::Closed;
    }
    set_error(fmt::format("recv: {}", errno_message(err)));
    return Result::Error;
  }
  return Result::Ok;
}

TcpClient::Result TcpClient::write_all(const void *src, std::size_t len,
                                       std::chrono::milliseconds timeout) {
  std::lock_guard<std::mutex> lock(m_write_mutex);
  return write_locked(src, len, timeout);
}

TcpClient::Result TcpClient::try_write_all(const void *src, std::size_t len,
                                           std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(m_write_mutex, std::try_to_lock);
  if (!lock.owns_lock()) {
    return Result::Timeout;
  }
  return write_locked(src, len, timeout);
}

// The write loop; the caller holds m_write_mutex.
TcpClient::Result TcpClient::write_locked(const void *src, std::size_t len,
                                          std::chrono::milliseconds timeout) {
  const std::uint8_t *in = static_cast<const std::uint8_t *>(src);
  while (len > 0) {
    if (m_shutdown.load()) {
      return Result::Cancelled;
    }
    const int fd = m_fd.load();
    if (fd < 0) {
      set_error("not connected");
      return Result::Error;
    }
    const ssize_t r = ::send(fd, in, len, send_flags);
    if (r > 0) {
      const std::size_t sent = static_cast<std::size_t>(r);
      in += sent;
      len -= sent;
      continue;
    }
    const int err = (r == 0) ? EIO : errno;
    if (err == EINTR) {
      continue;
    }
    if (err == EAGAIN || err == EWOULDBLOCK) {
      const Result w = wait_fd(POLLOUT, timeout, nullptr);
      if (w != Result::Ok) {
        return w;
      }
      continue;
    }
    if (m_shutdown.load()) {
      return Result::Cancelled;
    }
    set_error(fmt::format("send: {}", errno_message(err)));
    if (err == EPIPE || err == ECONNRESET) {
      return Result::Closed;
    }
    return Result::Error;
  }
  return Result::Ok;
}

void TcpClient::shutdown() noexcept {
  m_shutdown.store(true);
  const int fd = m_fd.load();
  if (fd >= 0) {
    // Makes a blocked poll() return; ENOTCONN after a peer close is
    // harmless.
    ::shutdown(fd, SHUT_RDWR);
  }
}

void TcpClient::close() noexcept {
  const int fd = m_fd.exchange(-1);
  if (fd >= 0) {
    ::close(fd);
  }
  m_rx_pos = 0;
  m_rx_end = 0;
}

bool TcpClient::is_open() const noexcept { return m_fd.load() >= 0; }

std::string TcpClient::last_error() const {
  std::lock_guard<std::mutex> lock(m_error_mutex);
  return m_error;
}

void TcpClient::set_error(const std::string &msg) {
  std::lock_guard<std::mutex> lock(m_error_mutex);
  m_error = msg;
}
