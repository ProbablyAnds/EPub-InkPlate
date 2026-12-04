#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Opds {
constexpr size_t MAX_FEED = 64 * 1024;
constexpr size_t PAGE_SIZE = 6;
constexpr size_t MAX_URL = 768;
constexpr size_t MAX_BOOK = 32 * 1024 * 1024;
constexpr size_t CARD_RESERVE = 2 * 1024 * 1024;

struct Entry {
  std::string title, author, id, acquisition, navigation, language, publisher, issued;
  uint64_t advertisedBytes = 0;
  bool multipleTargets = false;
};
enum class Shelf { Generic, KavitaRoot, Libraries, Library, Series };
struct Feed {
  std::vector<Entry> rows;
  std::string next, previous, searchTemplate, searchDescription;
  bool more = false;
  Shelf shelf = Shelf::Generic;
  std::string librariesLink;
  size_t librariesOffset = 0;
};
enum class Follow { None, Libraries, OnlyFolder, OnlyEdition };
Follow quickLink(const Feed &feed, bool openingRoot);

// Empty on invalid input, TLS downgrade, or an origin change.
std::string resolve(const std::string &base, const std::string &reference);
std::string essence(std::string type);
bool xmlType(const std::string &type);
const char *decode(char *bytes, size_t size, const std::string &url, size_t offset, Feed &out);
std::string searchUrl(const std::string &base, const std::string &pattern, const std::string &query);
std::string decodeSearch(char *bytes, size_t size, const std::string &url);
bool validateBook(const char *file);
} // namespace Opds
