#if INKPLATE_6PLUS || TOUCH_TRIAL || defined(RIBBIT_STORAGE_TEST)
#include "models/card_storage.hpp"
#include "models/edition_digest.hpp"
#include "reader_paths.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if EPUB_INKPLATE_BUILD
#include "esp_random.h"
#include "esp_vfs_fat.h"
#else
#include <random>
#include <sys/statvfs.h>
#endif

namespace CardStorage {
namespace {
std::string importDir() {
  return std::string(ReaderPaths::root()) + "/rr-import-v1";
}
bool safeName(const std::string &n) {
  return !n.empty() && n.size() <= 255 && n != "." && n != ".." &&
         n.find_first_of("/\\\r\n\t") == n.npos;
}
bool isBook(const std::string &n) {
  return safeName(n) && n.size() > 5 &&
         !strcasecmp(n.c_str() + n.size() - 5, ".epub");
}
bool isPart(const std::string &n) {
  if (!n.starts_with("rr-") || !n.ends_with(".part"))
    return false;
  auto id = n.substr(3, n.size() - 8);
  if (id.size() < 24 ||
      id.substr(0, 24).find_first_not_of("0123456789abcdef") != id.npos)
    return false;
  return id.size() == 24 ||
         (id.size() >= 26 && id.size() <= 27 && id[24] == '-' &&
          id.substr(25).find_first_not_of("0123456789") == id.npos);
}
std::string readSmall(const std::string &p) {
  FILE *f = fopen(p.c_str(), "rb");
  if (!f)
    return {};
  char buf[80];
  size_t n = fread(buf, 1, sizeof(buf), f);
  bool ok = n < sizeof(buf) && !ferror(f);
  fclose(f);
  return ok ? std::string(buf, n) : std::string{};
}
bool importMarker() {
  return readSmall(importDir() + "/format") == "RibbitReader imports 1\n";
}
bool orphan(const std::string &name) {
  if (!isPart(name) || !importMarker())
    return false;
  const auto stem = importDir() + "/" + name.substr(0, name.size() - 5);
  struct stat st{};
  for (const auto *ext : {".txn", ".ok"})
    if (!stat((stem + ext).c_str(), &st) || errno != ENOENT)
      return false;
  return true;
}
std::string path(const File &f) {
  return (f.kind == Kind::Book ? std::string(ReaderPaths::books())
                               : importDir()) +
         "/" + f.name;
}
bool scan(Snapshot &s, Kind kind) {
  auto folder =
      kind == Kind::Book ? std::string(ReaderPaths::books()) : importDir();
  DIR *d = opendir(folder.c_str());
  if (!d)
    return kind == Kind::Temporary && errno == ENOENT;
  bool checked = true;
  for (;;) {
    errno = 0;
    auto *e = readdir(d);
    if (!e) {
      checked = errno == 0;
      break;
    }
    std::string name = e->d_name;
    bool book = kind == Kind::Book;
    if (!(book ? isBook(name) : isPart(name)))
      continue;
    struct stat st{};
    if (stat((folder + "/" + name).c_str(), &st)) {
      checked = false;
      break;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0)
      continue;
    auto size = static_cast<uint64_t>(st.st_size);
    if (book)
      s.booksBytes += size;
    else
      s.temporaryBytes += size;
    if (book || orphan(name))
      (book ? s.books : s.temporary).push_back({name, size, kind, {}});
  }
  closedir(d);
  return checked;
}
} // namespace
Snapshot capacity() {
  Snapshot s;
#if EPUB_INKPLATE_BUILD
  s.mounted = esp_vfs_fat_info("/sdcard", &s.total, &s.free) == ESP_OK;
#else
  struct statvfs fs{};
  s.mounted = statvfs(ReaderPaths::root(), &fs) == 0;
  if (s.mounted) {
    s.total = uint64_t(fs.f_blocks) * fs.f_frsize;
    s.free = uint64_t(fs.f_bavail) * fs.f_frsize;
  }
#endif
  if (s.free > s.total)
    s.mounted = false;
  return s;
}
void measure(Snapshot &s) {
  if (!s.mounted) return;
  s.books.clear();
  s.temporary.clear();
  s.booksBytes = s.temporaryBytes = 0;
  s.complete = scan(s, Kind::Book) && scan(s, Kind::Temporary);
  std::sort(s.books.begin(), s.books.end(), [](auto &a, auto &b) {
    return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
  });
}
Snapshot inspect() {
  auto s = capacity();
  measure(s);
  return s;
}
std::string volumeId(bool create) {
  auto dir = std::string(ReaderPaths::root()) + "/reader_state";
  auto file = dir + "/volume.id";
  auto id = readSmall(file);
  if (id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos)
    return id;
  struct stat st{};
  if (!create || !stat(file.c_str(), &st) || errno != ENOENT)
    return {};
  if (mkdir(dir.c_str(), 0700) && errno != EEXIST)
    return {};
  uint8_t bytes[16];
#if EPUB_INKPLATE_BUILD
  esp_fill_random(bytes, sizeof(bytes));
#else
  std::random_device source;
  for (auto &v : bytes)
    v = source();
#endif
  id.clear();
  constexpr char digits[] = "0123456789abcdef";
  for (auto v : bytes) {
    id += digits[v >> 4];
    id += digits[v & 15];
  }
  int fd = open(file.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
  if (fd < 0)
    return {};
  bool ok =
      write(fd, id.data(), id.size()) == static_cast<ssize_t>(id.size()) &&
      fsync(fd) == 0;
  if (close(fd) || !ok) {
    unlink(file.c_str());
    return {};
  }
  return readSmall(file) == id ? id : std::string{};
}
bool identify(File &f) {
  if (!(f.kind == Kind::Book ? isBook(f.name) : orphan(f.name)))
    return false;
  struct stat st{};
  if (stat(path(f).c_str(), &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
      uint64_t(st.st_size) != f.size)
    return false;
  f.digest = Opds::fileDigest(path(f));
  return f.digest.size() == 64;
}
bool removeVerified(const File &f, const std::string &volume) {
  if (volume.empty() || volumeId(false) != volume || f.digest.size() != 64)
    return false;
  File live = f;
  return identify(live) && live.digest == f.digest &&
         unlink(path(f).c_str()) == 0;
}
std::string sizeLabel(uint64_t bytes) {
  char out[36];
  const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
  double value = bytes;
  unsigned i = 0;
  while (value >= 1024 && i < 4) {
    ++i;
    value /= 1024;
  }
  if (i)
    snprintf(out, sizeof(out), "%.1f %s", value, units[i]);
  else
    snprintf(out, sizeof(out), "%u B", unsigned(bytes));
  return out;
}
} // namespace CardStorage
#endif
