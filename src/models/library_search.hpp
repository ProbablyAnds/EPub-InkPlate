#pragma once

#include <algorithm>
#include <string_view>

namespace LibrarySearch {
inline bool contains(std::string_view text, std::string_view query) {
  if (query.empty()) return true;
  auto fold = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
  return std::search(text.begin(), text.end(), query.begin(), query.end(),
                     [fold](char a, char b) { return fold(a) == fold(b); }) != text.end();
}
}
