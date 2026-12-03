#pragma once
#include "models/opds.hpp"
#include "models/edition_digest.hpp"
#include <functional>

namespace Opds {
using Sink = std::function<const char *(const char *, size_t)>;
using Transfer = std::function<const char *(const std::string &, size_t, bool, const Sink &, std::string &)>;
using Cancel = std::function<bool()>;

struct Storage {
  std::string root, books;
  std::function<uint64_t()> available;
  std::function<bool(const std::string &)> idOccupied;
  std::function<bool()> atCapacity;
  std::function<std::string(bool)> volume;
};
const char *fetchFeed(const Transfer &, const std::string &url, size_t offset, Feed &out);
const char *importBook(const Storage &, const Transfer &, const std::string &profile, const Entry &,
                       std::string &filename, const Cancel &, const std::string &expected = {},
                       bool checkEdition = false, bool *existing = nullptr, bool compareAtCapacity = false,
                       const std::function<void()> &checking = {}, std::string *verifiedDigest = nullptr);
const char *advertisedSearch(const Transfer &, const Feed &, std::string &pattern);
// Resolve a previous commit by a safe request identity. Only verified local bytes count.
bool findPublication(const Storage &, const std::string &profile, const std::string &id, std::string &name,
                     std::string &checksum, bool *duplicate = nullptr, const Cancel &cancel = {},
                     const std::function<void()> &checking = {});
bool findByIdentity(const Storage &, const std::string &identity, std::string &name, std::string &checksum,
                    bool *duplicate = nullptr, const Cancel &cancel = {}, const std::function<void()> &checking = {});
// Recover verified import intents from this profile. Returns true if an indexed filename may be new.
bool recover(const Storage &);
bool ownsStorage(const std::string &root);
bool prepareStorage(const std::string &root);

} // namespace Opds
