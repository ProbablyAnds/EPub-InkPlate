#include "models/opds_import.hpp"
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <string_view>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(ESP_PLATFORM) || defined(RIBBIT_CATALOG_TEST)
#include "models/edition_hash.hpp"
namespace {
bool primaryRecord(std::string_view rec) {
  return rec.starts_with("1 ") || rec.starts_with("B ") || rec.starts_with("C ");
}
bool matchesRecord(std::string_view rec, const std::string &identity) {
  return rec.size() == 131 && (primaryRecord(rec) || rec.starts_with("2 ")) && rec[66] == ' ' &&
         rec.substr(2, 64) == identity;
}
bool exists(const std::string &p) {
  struct stat s{};
  return stat(p.c_str(), &s) == 0 || errno != ENOENT;
}
bool record(const std::string &path, const std::string &content) {
  int fd = open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
  if (fd < 0)
    return false;
  bool ok = write(fd, content.data(), content.size()) == static_cast<ssize_t>(content.size()) && fsync(fd) == 0;
  return close(fd) == 0 && ok;
}
std::string readRecord(const std::string &path) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f)
    return {};
  char buf[200];
  size_t n = fread(buf, 1, sizeof(buf), f);
  bool ok = n < sizeof(buf) && !ferror(f);
  fclose(f);
  return ok ? std::string(buf, n) : std::string();
}
bool collides(const Opds::Storage &storage, const std::string &stem) {
  for (auto ext : {".epub", ".locs", ".pars", ".toc"})
    if (exists(storage.books + "/" + stem + ext))
      return true;
  return storage.idOccupied(stem + ".epub");
}
std::string findContent(const Opds::Storage &storage, const std::string &checksum, off_t size = -1,
                        const Opds::Cancel &cancel = {}) {
  DIR *dir = opendir(storage.books.c_str());
  if (!dir)
    return {};
  std::string result;
  while (auto *entry = readdir(dir)) {
    if (cancel && cancel())
      break;
    std::string name = entry->d_name;
    if (name.size() <= 5 || strcasecmp(name.c_str() + name.size() - 5, ".epub"))
      continue;
    auto path = storage.books + "/" + name;
    struct stat info{};
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || (size >= 0 && size != info.st_size))
      continue;
    if (Opds::fileDigest(path, cancel) == checksum) {
      result = std::move(name);
      break;
    }
  }
  closedir(dir);
  return result;
}
std::string publicationStem(const std::string &identity, unsigned suffix) {
  return "rr-" + identity.substr(0, 24) + (suffix ? "-" + std::to_string(suffix) : "");
}

} // namespace
namespace Opds {
bool ownsStorage(const std::string &root) {
  return readRecord(root + "/rr-import-v1/format") == "RibbitReader imports 1\n";
}
bool prepareStorage(const std::string &root) {
  constexpr std::string_view magic = "RibbitReader imports 1\n";
  auto dir = root + "/rr-import-v1", marker = dir + "/format";
  if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
    return false;
  if (ownsStorage(root))
    return true;
  // The creating writer can lose power between mkdir and its first marker flush.
  // Reclaim only an empty reserved directory, or its own incomplete marker.
  DIR *entries = opendir(dir.c_str());
  if (!entries)
    return false;
  bool clean = true, partial = false;
  while (auto *e = readdir(entries)) {
    std::string_view name = e->d_name;
    if (name == "." || name == "..")
      continue;
    if (name != "format") {
      clean = false;
      break;
    }
    partial = true;
  }
  closedir(entries);
  if (!clean)
    return false;
  if (!partial)
    return record(marker, std::string(magic));
  struct stat st{};
  if (stat(marker.c_str(), &st) || !S_ISREG(st.st_mode) || st.st_size < 0 || size_t(st.st_size) >= magic.size())
    return false;
  auto prior = readRecord(marker);
  if (prior.size() != size_t(st.st_size) || !magic.starts_with(prior))
    return false;
  int fd = open(marker.c_str(), O_WRONLY | O_TRUNC);
  if (fd < 0)
    return false;
  bool ok = write(fd, magic.data(), magic.size()) == static_cast<ssize_t>(magic.size()) && fsync(fd) == 0;
  return close(fd) == 0 && ok && ownsStorage(root);
}
bool recover(const Storage &s) {
  const auto dir = s.root + "/rr-import-v1";
  if (readRecord(dir + "/format") != "RibbitReader imports 1\n")
    return false;
  DIR *d = opendir(dir.c_str());
  if (!d)
    return false;
  std::vector<std::string> pending;
  while (auto *e = readdir(d)) {
    std::string n = e->d_name;
    if (n.starts_with("rr-") && n.ends_with(".txn") && n.size() <= 34 && pending.size() < 200)
      pending.push_back(n.substr(0, n.size() - 4));
  }
  closedir(d);
  bool changed = false;
  for (const auto &stem : pending) {
    auto base = dir + "/" + stem;
    auto rec = readRecord(base + ".txn");
    if (rec.size() != 131 || !primaryRecord(rec) || rec[66] != ' ')
      continue;
    const auto identity = rec.substr(2, 64), sum = rec.substr(67);
    if (identity.find_first_not_of("0123456789abcdef") != identity.npos ||
        sum.find_first_not_of("0123456789abcdef") != sum.npos)
      continue;
    auto prefix = "rr-" + identity.substr(0, 24);
    if (stem != prefix && !(stem.starts_with(prefix + "-") && stem.size() <= prefix.size() + 3 &&
                            stem.substr(prefix.size() + 1).find_first_not_of("0123456789") == stem.npos))
      continue;
    auto final = s.books + "/" + stem + ".epub";
    if (!exists(final)) {
      if (s.atCapacity() || collides(s, stem) || fileDigest(base + ".part") != sum ||
          rename((base + ".part").c_str(), final.c_str()) != 0)
        continue;
    } else if (fileDigest(final) != sum)
      continue;
    if (!exists(base + ".ok") && rename((base + ".txn").c_str(), (base + ".ok").c_str()) == 0)
      changed = true;
  }
  return changed;
}
const char *fetchFeed(const Transfer &transfer, const std::string &url, size_t offset, Feed &out) {
  std::string xml, final;
  auto error = transfer(
      url, MAX_FEED, false,
      [&](const char *p, size_t n) -> const char * {
        if (n > MAX_FEED - xml.size())
          return "Catalog exceeds the reader limits.";
        xml.append(p, n);
        return nullptr;
      },
      final);
  return error ? error : decode(xml.data(), xml.size(), final, offset, out);
}

const char *advertisedSearch(const Transfer &get, const Feed &page, std::string &pattern) {
  pattern = page.searchTemplate;
  if (!pattern.empty())
    return nullptr;
  if (page.searchDescription.empty())
    return "This catalog does not advertise compatible search.";
  std::string xml, final;
  auto err = get(
      page.searchDescription, 16384, false,
      [&](const char *p, size_t n) -> const char * {
        if (n > 16384 - xml.size())
          return "Search description exceeds limit.";
        xml.append(p, n);
        return nullptr;
      },
      final);
  if (err)
    return err;
  pattern = decodeSearch(xml.data(), xml.size(), final);
  return pattern.empty() ? "This catalog search is unsupported." : nullptr;
}
bool findPublication(const Storage &s, const std::string &profile, const std::string &id, std::string &name,
                     std::string &checksum, bool *duplicate, const Cancel &cancel, const std::function<void()> &checking) {
  return findByIdentity(s, digestText(profile + '\0' + id), name, checksum, duplicate, cancel, checking);
}
bool findByIdentity(const Storage &s, const std::string &identity, std::string &name, std::string &checksum,
                    bool *duplicate, const Cancel &cancel, const std::function<void()> &checking) {
  const auto dir = s.root + "/rr-import-v1";
  if (identity.size() != 64 || identity.find_first_not_of("0123456789abcdef") != identity.npos ||
      readRecord(dir + "/format") != "RibbitReader imports 1\n")
    return false;
  const auto prefix = "1 " + identity + " ";
  for (int suffix = 31; suffix >= 0; --suffix) {
    if (cancel && cancel())
      return false;
    auto stem = publicationStem(identity, suffix);
    auto record = readRecord(dir + "/" + stem + ".ok");
    bool alias = record.starts_with("2 " + identity + " ");
    if (!matchesRecord(record, identity))
      continue;
    if (checking)
      checking();
    auto wanted = record.substr(prefix.size());
    auto candidate = stem + ".epub";
    if (fileDigest(s.books + "/" + candidate, cancel) != wanted)
      candidate = findContent(s, wanted, -1, cancel);
    if (!candidate.empty()) {
      if (duplicate)
        *duplicate = alias;
      name = std::move(candidate);
      checksum = std::move(wanted);
      return true;
    }
  }
  return false;
}
const char *importBook(const Storage &s, const Transfer &transfer, const std::string &profile,
                       const Entry &entry, std::string &name, const Cancel &cancel, const std::string &expected,
                       bool checkEdition, bool *existing, bool compareAtCapacity,
                       const std::function<void()> &checking, std::string *verifiedDigest) {
  if (existing)
    *existing = false;
  if (verifiedDigest)
    verifiedDigest->clear();
  name.clear();
  if (entry.id.empty() || entry.acquisition.empty())
    return "No direct EPUB download.";
  if (cancel())
    return "Download cancelled.";
  const auto volume = s.volume ? s.volume(true) : std::string{};
  const auto sameCard = [&] { return !s.volume || (!volume.empty() && s.volume(false) == volume); };
  if (!sameCard())
    return "Card identity is unavailable.";
  const std::string dir = s.root + "/rr-import-v1";
  const std::string marker = dir + "/format";
  if (!prepareStorage(s.root))
    return "Import folder is unavailable.";
  const auto identity = digestText(profile + '\0' + entry.id);
  // Record names contain only locally-generated hex and a numeric collision suffix.
  std::vector<std::pair<std::string, std::string>> editions;
  for (unsigned suffix = 0; suffix < 32; ++suffix) {
    auto stem = publicationStem(identity, suffix);
    auto final = s.books + "/" + stem + ".epub";
    auto base = dir + "/" + stem;
    auto intent = base + ".txn";
    auto manifest = base + ".ok";
    auto part = base + ".part";
    auto saved = readRecord(manifest);
    auto pending = readRecord(intent);
    auto rec = !saved.empty() ? saved : pending;
    auto prefix = "1 " + identity + " ";
    if (!rec.empty()) {
      if (!matchesRecord(rec, identity))
        continue;
      auto wanted = rec.substr(prefix.size());
      if (!expected.empty() && expected != wanted)
        continue;
      std::string local = stem + ".epub";
      if (!saved.empty() && fileDigest(final, cancel) != wanted) {
        local = findContent(s, wanted, -1, cancel);
        if (local.empty())
          continue;
      } else if (exists(final)) {
        if (fileDigest(final, cancel) != wanted)
          continue;
      } else if (!pending.empty() && fileDigest(part, cancel) == wanted && !collides(s, stem)) {
        if (s.atCapacity() || rename(part.c_str(), final.c_str()))
          return "Cannot finish interrupted import.";
      } else
        continue;
      if (saved.empty() && rename(intent.c_str(), manifest.c_str()))
        return "Cannot record completed import.";
      if (checkEdition) {
        editions.emplace_back(local, wanted);
        continue;
      }
      if (verifiedDigest)
        *verifiedDigest = wanted;
      name = local;
      if (existing)
        *existing = true;
      return nullptr;
    }
    if (exists(intent) || exists(manifest) || collides(s, stem))
      continue;
    if (!compareAtCapacity && s.atCapacity())
      return "Library limit reached (200 books).";
    uint64_t available = s.available();
    if (available <= CARD_RESERVE)
      return "Not enough free space on the card.";
    auto limit = static_cast<size_t>(std::min<uint64_t>(MAX_BOOK, available - CARD_RESERVE));
    // Only this importer writes inside its marked directory, and there is one worker.
    if (exists(part) && unlink(part.c_str()))
      return "Cannot clear interrupted download.";
    int fd = open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
      return "Cannot create download on the card.";
    EditionHash hash;
    size_t total = 0;
    std::string resolved;
    auto error = transfer(
        entry.acquisition, limit, true,
        [&](const char *p, size_t n) -> const char * {
          if (cancel())
            return "Download cancelled.";
          if (n > limit - total || write(fd, p, n) != static_cast<ssize_t>(n))
            return "Insufficient card space or write error.";
          hash.update(p, n);
          total += n;
          return nullptr;
        },
        resolved);
    if (!error && checking)
      checking();
    if (!error && fsync(fd))
      error = "Cannot flush download to card.";
    if (close(fd) && !error)
      error = "Cannot close download on card.";
    if (!error && cancel())
      error = "Download cancelled.";
    auto sum = hash.finish();
    if (!error && !expected.empty() && sum != expected)
      error = "Download checksum mismatch.";
    if (!error && checkEdition) {
      for (const auto &[localName, checksum] : editions)
        if (checksum == sum) {
          if (unlink(part.c_str()))
            return "Cannot finish checking edition.";
          if (verifiedDigest)
            *verifiedDigest = sum;
          name = localName;
          if (existing)
            *existing = true;
          return nullptr;
        }
    }
    if (!error && !validateBook(part.c_str()))
      error = "EPUB is damaged, encrypted or unsupported.";
    if (!error && cancel())
      error = "Download cancelled.";
    if (error) {
      if (sameCard())
        unlink(part.c_str());
      return error;
    }
    if (!sameCard())
      return "Card changed before publication.";
    auto localMatch = findContent(s, sum, total, cancel);
    if (!localMatch.empty()) {
      if (!sameCard())
        return "Card changed before publication.";
      if (cancel()) {
        unlink(part.c_str());
        return "Download cancelled.";
      }
      if (!record(manifest, "2 " + identity + " " + sum))
        return "Cannot record duplicate receipt.";
      if (unlink(part.c_str()))
        return "Cannot finish checking edition.";
      if (existing)
        *existing = true;
      if (verifiedDigest)
        *verifiedDigest = sum;
      name = std::move(localMatch);
      return nullptr;
    }
    if (!sameCard())
      return "Card changed before publication.";
    if (cancel()) {
      unlink(part.c_str());
      return "Download cancelled.";
    }
    if (s.atCapacity() || s.available() < CARD_RESERVE) {
      unlink(part.c_str());
      return s.atCapacity() ? "Library limit reached (200 books)." : "Not enough free space on the card.";
    }
    if (fileDigest(part, cancel) != sum || readRecord(marker) != "RibbitReader imports 1\n")
      return "Card changed or unreadable before publication.";
    if (!sameCard())
      return "Card changed before publication.";
    if (cancel()) {
      unlink(part.c_str());
      return "Download cancelled.";
    }
    if (!record(intent, (profile == "local-browser-v1" ? "B " : "C ") + identity + " " + sum))
      return "Cannot record import on card.";
    if (collides(s, stem))
      continue;
    if (s.atCapacity() || rename(part.c_str(), final.c_str()))
      return "Cannot move download into Library.";
    if (rename(intent.c_str(), manifest.c_str()))
      return "Cannot record completed import.";
    if (verifiedDigest)
      *verifiedDigest = sum;
    name = stem + ".epub";
    return nullptr;
  }
  return "Cannot reserve an unused book filename.";
}
} // namespace Opds
#endif
