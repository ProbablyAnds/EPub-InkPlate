#include "models/edition_digest.hpp"
#include "models/edition_hash.hpp"
#include <array>
#include <cstdio>
#include <charconv>
#include <cstring>

namespace Opds {
Provenance provenance(const std::string &root, std::string_view basename, std::string_view verifiedDigest) {
  if (!basename.starts_with("rr-") || !basename.ends_with(".epub") || basename.size() < 32 ||
      basename.size() > 35 || verifiedDigest.size() != 64 ||
      verifiedDigest.find_first_not_of("0123456789abcdef") != verifiedDigest.npos)
    return Provenance::Unknown;
  auto stem = basename.substr(0, basename.size() - 5);
  auto shortId = stem.substr(3, 24);
  if (shortId.find_first_not_of("0123456789abcdef") != shortId.npos)
    return Provenance::Unknown;
  if (stem.size() > 27) {
    if (stem[27] != '-' || stem.size() < 29 || stem[28] == '0')
      return Provenance::Unknown;
    auto part = stem.substr(28);
    unsigned value = 0;
    auto [end, err] = std::from_chars(part.data(), part.data() + part.size(), value);
    if (err != std::errc{} || end != part.data() + part.size() || value < 1 || value > 31)
      return Provenance::Unknown;
  }
  auto dir = root + "/rr-import-v1/";
  auto read = [](const std::string &path, char *buf, size_t cap) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
      return size_t(0);
    auto n = fread(buf, 1, cap, f);
    bool ok = n < cap && !ferror(f);
    fclose(f);
    return ok ? n : 0;
  };
  char bytes[140];
  auto n = read(dir + "format", bytes, sizeof(bytes));
  if (std::string_view(bytes, n) != "RibbitReader imports 1\n")
    return Provenance::Unknown;
  n = read(dir + std::string(stem) + ".ok", bytes, sizeof(bytes));
  std::string_view record(bytes, n);
  if (n != 131 || record[1] != ' ' || record[66] != ' ' || record.substr(2, 24) != shortId ||
      record.substr(2, 64).find_first_not_of("0123456789abcdef") != record.npos ||
      record.substr(67) != verifiedDigest)
    return Provenance::Unknown;
  return bytes[0] == 'B' ? Provenance::Browser : bytes[0] == 'C' ? Provenance::Catalog : Provenance::Unknown;
}
std::string fileDigest(const std::string &path) { return fileDigest(path, {}); }
std::string fileDigest(const std::string &path, const std::function<bool()> &cancel) {
  auto *file = fopen(path.c_str(), "rb");
  if (!file)
    return {};
  EditionHash hash;
  std::array<char, 2048> buffer;
  size_t received;
  while ((!cancel || !cancel()) && (received = fread(buffer.data(), 1, buffer.size(), file)) != 0)
    hash.update(buffer.data(), received);
  const bool ok = !ferror(file) && feof(file);
  return fclose(file) == 0 && ok ? hash.finish() : std::string();
}
std::string digestText(std::string_view text) {
  EditionHash hash;
  hash.update(text.data(), text.size());
  return hash.finish();
}
} // namespace Opds
