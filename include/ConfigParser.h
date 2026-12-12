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

#ifndef INCLUDE_CONFIGPARSER_H
#define INCLUDE_CONFIGPARSER_H

#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Class ConfigParser

class ConfigParser {
public:
  // public types
  using map_type = std::map<std::string, std::string>;
  using pair_type = std::pair<std::string, std::string>;
  // Parse "foo=x,bar,baz=10" style configuration parameter
  // into a map (map_type).
  void parse_config_string(const std::string &text, map_type &output) const;
  // Print one warning to stderr that lists the keys of a parsed map that
  // are not in known, and the known keys; print nothing if there are none.
  // The source ignores unknown keys, so a typo or a key meant for another
  // source type would otherwise go unnoticed.
  void warn_unknown_keys(const map_type &parsed, std::string_view source,
                         std::initializer_list<std::string_view> known) const;

  // Default constructors
  ConfigParser() = default;
  ConfigParser(const ConfigParser &) = delete;
  ConfigParser operator=(const ConfigParser &) = delete;

private:
  // Split input string into a vector of multiple strings.
  std::vector<std::string> split_delimiter(const std::string &str) const;
  // Parse input as "key=value" split at the leftmost "="; if no "=" is present,
  // the value is null.
  pair_type split_equal_sign(const std::string &str) const;
};

//
// // Test code example
//
// #include "ConfigParser.h"
// #include <iostream>
//
// int main() {
//  std::string text{"alpha=100,beta,gamma=xyz"};
//  // std::string text{"="};
//
//  ConfigParser cp;
//  ConfigParser::map_type parsed_map;
//
//  cp.parse_config_string(text, parsed_map);
//  for (ConfigParser::pair_type pair: parsed_map) {
//      std::cout << pair.first << " => " << pair.second << "\n";
//  }
// }
//

#endif // INCLUDE_CONFIGPARSER_H
