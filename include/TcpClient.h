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

#ifndef INCLUDE_TCPCLIENT_H
#define INCLUDE_TCPCLIENT_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

/// A TCP client on a non-blocking POSIX socket. Every wait uses poll(), so
/// all operations have timeouts and can be cancelled. It knows nothing about
/// the protocol carried over the connection.
///
/// Threading: connect(), set_receive_buffer() and close() are for one
/// controlling thread. One thread may call read_exact() while other threads
/// call write_all() and shutdown().
class TcpClient {
public:
  enum class Result { Ok, Timeout, Closed, Cancelled, Error };

  TcpClient();
  ~TcpClient();
  TcpClient(const TcpClient &) = delete;
  TcpClient &operator=(const TcpClient &) = delete;

  /// Resolve host (name, IPv4 or IPv6 literal) and numeric port, and
  /// connect. Tries every address getaddrinfo() returns, in order, each
  /// within timeout. Name resolution itself has no timeout and cannot be
  /// cancelled. *cancel (may be nullptr) is checked at least every 100 ms
  /// while waiting for a connection; when it becomes true, connect() stops
  /// at once. On failure, returns false and sets error.
  bool connect(const std::string &host, const std::string &port,
               std::chrono::milliseconds timeout, std::string &error,
               const std::atomic_bool *cancel = nullptr);

  /// Request a socket receive buffer size in bytes; call after connect().
  /// Returns the size the kernel reports afterwards, or 0 on failure.
  int set_receive_buffer(int bytes);

  /// Read exactly len bytes into dst. Each wait for data lasts at most
  /// idle_timeout. Returns Ok, Timeout, Closed (shutdown or reset by the
  /// peer), Cancelled (*cancel became true, checked at least every 100 ms,
  /// or shutdown() was called), or Error. cancel may be nullptr.
  /// After a result other than Ok, an unknown part of the data may have
  /// been consumed, so the position in the stream is lost: the caller must
  /// treat any such result as the end of the connection.
  Result read_exact(void *dst, std::size_t len,
                    std::chrono::milliseconds idle_timeout,
                    const std::atomic_bool *cancel);

  using Deadline = std::chrono::steady_clock::time_point;

  /// As read_exact() above, but the whole read must also finish by
  /// deadline: each wait for data ends at idle_timeout or at the deadline,
  /// whichever comes first, and the read returns Timeout once the deadline
  /// has passed. Without it, a peer that sends one byte at a time keeps a
  /// read alive indefinitely. Deadline::max() means no deadline.
  Result read_exact(void *dst, std::size_t len,
                    std::chrono::milliseconds idle_timeout, Deadline deadline,
                    const std::atomic_bool *cancel);

  /// Write all len bytes from src, looping over partial writes. Each wait
  /// for buffer space lasts at most timeout. Concurrent calls are
  /// serialized. Returns Ok, Timeout, Closed, Cancelled or Error.
  Result write_all(const void *src, std::size_t len,
                   std::chrono::milliseconds timeout);

  /// As write_all(), but return Timeout at once, without sending, when
  /// another thread is inside write_all(). For a best-effort message that
  /// must not wait for that thread.
  Result try_write_all(const void *src, std::size_t len,
                       std::chrono::milliseconds timeout);

  /// Wake a read_exact() or write_all() blocked in another thread; they
  /// return Cancelled. Safe to call from any thread. Does not close the
  /// descriptor. The effect lasts until the next connect(): every later
  /// write_all() returns Cancelled without sending, so send any final
  /// message before calling it. read_exact() still returns bytes that are
  /// already buffered.
  void shutdown() noexcept;

  /// Close the descriptor. Call only when no other thread uses the object,
  /// that is, after the reader thread has been joined.
  void close() noexcept;

  bool is_open() const noexcept;

  /// Return "host:port (address)" of the connected peer. Not synchronized
  /// with connect(); call it from the controlling thread, or from another
  /// thread only after connect() has returned.
  std::string peer() const { return m_peer; }

  /// Return the message of the last failed operation (an Error or Closed
  /// result with a system error).
  std::string last_error() const;

private:
  static constexpr std::size_t rx_buffer_size = 65536;
  static constexpr std::chrono::milliseconds poll_slice{100};

  Result wait_fd(short events, std::chrono::milliseconds timeout,
                 const std::atomic_bool *cancel);
  Result write_locked(const void *src, std::size_t len,
                      std::chrono::milliseconds timeout);
  void set_error(const std::string &msg);

  std::atomic<int> m_fd{-1};
  std::atomic_bool m_shutdown{false};
  std::mutex m_write_mutex;
  std::vector<std::uint8_t> m_rxbuf;
  std::size_t m_rx_pos = 0;
  std::size_t m_rx_end = 0;
  std::string m_peer;
  mutable std::mutex m_error_mutex;
  std::string m_error;
};

#endif // INCLUDE_TCPCLIENT_H
