// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
// Copyright (C) 2019-2026 Kenji Rikitake, JJ1BDX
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

#ifndef INCLUDE_STDERRLOG_H
#define INCLUDE_STDERRLOG_H

#include <cstdio>
#include <fmt/format.h>
#include <utility>

namespace StderrLog {

/// Print one line to stderr and ignore a write failure.
///
/// fmt::println() throws std::system_error when the write fails (stderr is
/// closed, or a pipe to it is broken and SIGPIPE is ignored). An exception
/// that leaves a std::thread function or a library callback calls
/// std::terminate(). Use this function for every message printed outside
/// the main thread; the message is lost if stderr is unusable.
template <typename... Args>
void println(fmt::format_string<Args...> format, Args &&...args) noexcept {
  try {
    fmt::println(stderr, format, std::forward<Args>(args)...);
  } catch (...) {
  }
}

} // namespace StderrLog

#endif // INCLUDE_STDERRLOG_H
