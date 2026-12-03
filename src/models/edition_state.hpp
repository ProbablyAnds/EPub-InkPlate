#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// -1 means inherit that field from the reader defaults.
struct ReadingStyle {
  int8_t font{-1}, fontSize{-1}, lineHeight{-1}, margin{-1}, showPictures{-1}, useFontsInBook{-1};
  bool operator==(const ReadingStyle &) const = default;
};

enum class ReadingScope { Book, Defaults, All };

namespace EditionState {
struct Anchor {
  int16_t spine{};
  int32_t offset{};
  bool operator==(const Anchor &) const = default;
};
struct Record {
  uint64_t revision{}, recent{};
  Anchor anchor{};
  bool finished{};
  std::string basename, fontFamily;
  ReadingStyle overrides;
  std::vector<Anchor> bookmarks;
};
struct Recent {
  std::string basename, digest;
  uint64_t sequence;
  bool finished;
};
constexpr size_t maxBookmarks = 256;
// rr2 retained ten recent entries. Real opens always sort after a late card migration.
constexpr uint64_t legacyRecentSlots = 10;
bool validDigest(std::string_view digest);
bool validStyle(const ReadingStyle &style, bool allowInheritance);
bool ensureDirectory(const std::string &root);
std::optional<Record> lookup(const std::string &root, std::string_view digest);
// Compare before writing the older slot. On failure the caller's revision stays unchanged.
bool save(const std::string &root, std::string_view digest, Record &record);
std::vector<Recent> recents(const std::string &root);
bool nextRecent(const std::string &root, uint64_t &sequence);
bool trustedLegacy(const std::string &root, std::string_view basename, std::string_view digest);
} // namespace EditionState
