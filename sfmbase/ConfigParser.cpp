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

// ConfigParser

#include "ConfigParser.h"

#include <algorithm>
#include <fmt/format.h>

// Split input string into a vector of multiple strings.

std::vector<std::string>
ConfigParser::split_delimiter(const std::string &str) const {
  std::vector<std::string> elements(0);
  std::string token;
  token.clear();
  for (char c : str) {
    // Delimiters: '&' or ','
    if ((c == '&') || (c == ',')) {
      if (!token.empty()) {
        elements.push_back(token);
      }
      token.clear();
    } else {
      token += c;
    }
  }
  if (!token.empty()) {
    elements.push_back(token);
  }
  return elements;
}

// Parse input as "key=value" split at the leftmost "="; if no "=" is present,
// the value is null.

ConfigParser::pair_type
ConfigParser::split_equal_sign(const std::string &str) const {
  std::string token;
  std::string key;
  std::string value;
  token.clear();
  key.clear();
  value.clear();
  bool found_equal = false;
  for (char c : str) {
    if ((c == '=') && (!found_equal)) {
      key = token;
      found_equal = true;
      token.clear();
    } else {
      token += c;
    }
  }
  if (!token.empty()) {
    if (!found_equal) {
      key = token;
    } else {
      value = token;
    }
  }
  return std::make_pair(key, value);
}

// Parse "foo=x,bar,baz=10" style configuration parameter
// into a map (map_type).

void ConfigParser::parse_config_string(const std::string &text,
                                       ConfigParser::map_type &output) const {
  const std::vector<std::string> tokens = split_delimiter(text);
  for (const std::string &str : tokens) {
    const pair_type element = split_equal_sign(str);
    if (element.first.size() > 0) {
      output.insert(element);
    }
  }
}

// Return text with each control character and each byte outside ASCII
// replaced by \xNN, so a key from the command line cannot change the
// terminal state when it is echoed.
static std::string printable(const std::string &text) {
  std::string out;
  for (const char ch : text) {
    const unsigned char uc = static_cast<unsigned char>(ch);
    if (uc >= 0x20 && uc < 0x7f) {
      out += ch;
    } else {
      out += fmt::format("\\x{:02x}", uc);
    }
  }
  return out;
}

void ConfigParser::warn_unknown_keys(
    const ConfigParser::map_type &parsed, std::string_view source,
    std::initializer_list<std::string_view> known) const {
  std::string unknown;
  for (const map_type::value_type &entry : parsed) {
    if (std::find(known.begin(), known.end(), entry.first) == known.end()) {
      const std::string shown = printable(entry.first);
      unknown += unknown.empty() ? shown : ", " + shown;
    }
  }
  if (unknown.empty()) {
    return;
  }
  std::string valid;
  for (const std::string_view key : known) {
    valid += valid.empty() ? std::string(key) : ", " + std::string(key);
  }
  fmt::println(stderr,
               "WARNING: {}: unknown configuration key(s) ignored: {} "
               "(valid keys: {})",
               source, unknown, valid);
}
