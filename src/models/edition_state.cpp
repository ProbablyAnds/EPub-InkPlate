#include "models/edition_state.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <limits>
#include <mutex>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace EditionState {
namespace {
using Bytes = std::vector<uint8_t>;
constexpr size_t maxImage = 4096;
constexpr uint8_t formatVersion = 1, locatorVersion = 2;
std::mutex writer;

bool validName(std::string_view name) {
  return !name.empty() && name.size() <= 255 && name != "." && name != ".." &&
    std::none_of(name.begin(), name.end(), [](unsigned char c) {
      return c < 32 || c == 127 || c == '/' || c == '\\';
    });
}
bool validAnchor(Anchor anchor) { return anchor.spine >= 0 && anchor.offset >= 0; }
uint32_t checksum(const Bytes &data, size_t size) {
  uint32_t crc = 0xffffffffu;
  for (size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int j = 0; j < 8; ++j) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}
void number(Bytes &out, uint64_t n, unsigned width) {
  for (unsigned i = 0; i < width; ++i) { out.push_back(uint8_t(n)); n >>= 8; }
}
void anchorBytes(Bytes &out, Anchor a) { number(out, a.spine, 2); number(out, a.offset, 4); }
void stringBytes(Bytes &out, std::string_view s) {
  number(out, s.size(), 1);
  out.insert(out.end(), s.begin(), s.end());
}
struct Cursor {
  const Bytes &data;
  size_t at{};
  bool ok{true};
  uint64_t read(unsigned width) {
    if (width > data.size() - at) { ok = false; return 0; }
    uint64_t n = 0;
    for (unsigned i = 0; i < width; ++i) n |= uint64_t(data[at++]) << (8 * i);
    return n;
  }
  std::string string() {
    auto n = read(1);
    if (n > data.size() - at) { ok = false; return {}; }
    std::string value(reinterpret_cast<const char *>(data.data() + at), n);
    at += n;
    return value;
  }
  Anchor anchor() { return {int16_t(read(2)), int32_t(read(4))}; }
};
bool validRecord(const Record &r) {
  return validAnchor(r.anchor) && validName(r.basename) && r.fontFamily.size() <= 127 &&
    validStyle(r.overrides, true) && r.bookmarks.size() <= maxBookmarks &&
    std::all_of(r.bookmarks.begin(), r.bookmarks.end(), validAnchor);
}
Bytes encode(const Record &r, std::string_view digest, uint64_t generation) {
  Bytes out{'R','R','E','D',formatVersion,locatorVersion};
  stringBytes(out, digest);
  number(out, generation, 8);
  number(out, r.recent, 8);
  number(out, r.finished, 1);
  anchorBytes(out, r.anchor);
  stringBytes(out, r.basename);
  stringBytes(out, r.fontFamily);
  const auto &s = r.overrides;
  for (int8_t v : {s.font,s.fontSize,s.lineHeight,s.margin,s.showPictures,s.useFontsInBook})
    out.push_back(uint8_t(v));
  number(out, r.bookmarks.size(), 2);
  for (auto a : r.bookmarks) anchorBytes(out, a);
  number(out, checksum(out, out.size()), 4);
  return out;
}
std::optional<Record> decode(const Bytes &data, std::string_view digest) {
  if (data.size() < 32 || std::memcmp(data.data(), "RRED", 4)) return {};
  Cursor c{data, 4};
  if (c.read(1) != formatVersion || c.read(1) != locatorVersion || c.string() != digest) return {};
  Record r;
  r.revision = c.read(8);
  r.recent = c.read(8);
  auto flags = c.read(1);
  if (!r.revision || flags > 1) return {};
  r.finished = flags;
  r.anchor = c.anchor();
  r.basename = c.string();
  r.fontFamily = c.string();
  auto &s = r.overrides;
  for (auto field : {&s.font,&s.fontSize,&s.lineHeight,&s.margin,&s.showPictures,&s.useFontsInBook})
    *field = int8_t(c.read(1));
  const auto count = c.read(2);
  if (!c.ok || count > maxBookmarks || count * 6 + 4 != data.size() - c.at) return {};
  r.bookmarks.reserve(count);
  for (size_t i = 0; i < count; ++i) r.bookmarks.push_back(c.anchor());
  if (c.read(4) != checksum(data, data.size() - 4) || !validRecord(r)) return {};
  return r;
}
enum class Status { Missing, Invalid, Unreadable, Valid };
struct Slot { Status status{Status::Missing}; std::optional<Record> record; };
std::string directory(const std::string &root) { return root + "/reader_state"; }
std::string filename(const std::string &root, std::string_view digest, int slot) {
  return directory(root) + "/" + std::string(digest) + (slot ? ".b" : ".a");
}
Slot readSlot(const std::string &root, std::string_view digest, int slot) {
  FILE *f = std::fopen(filename(root, digest, slot).c_str(), "rb");
  if (!f) return {errno == ENOENT ? Status::Missing : Status::Unreadable, {}};
  Bytes bytes;
  uint8_t chunk[256];
  size_t n;
  while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0 && bytes.size() <= maxImage)
    bytes.insert(bytes.end(), chunk, chunk + n);
  const bool error = std::ferror(f);
  if (std::fclose(f) || error) return {Status::Unreadable, {}};
  auto record = bytes.size() <= maxImage ? decode(bytes, digest) : std::nullopt;
  return {record ? Status::Valid : Status::Invalid, std::move(record)};
}
int newest(const Slot (&slots)[2]) {
  if (!slots[0].record) return slots[1].record ? 1 : -1;
  if (!slots[1].record) return 0;
  return slots[1].record->revision > slots[0].record->revision ? 1 : 0;
}
bool enumerate(const std::string &root, std::vector<Recent> &list) {
  DIR *dir = opendir(directory(root).c_str());
  if (!dir) return errno == ENOENT;
  std::set<std::string> seen;
  bool ok = true;
  while (true) {
    errno = 0;
    auto *entry = readdir(dir);
    if (!entry) { if (errno) ok = false; break; }
    std::string name(entry->d_name);
    if (name.size() != 66 || (name.substr(64) != ".a" && name.substr(64) != ".b")) continue;
    name.resize(64);
    if (validDigest(name)) seen.insert(std::move(name));
  }
  if (closedir(dir)) ok = false;
  for (const auto &digest : seen) {
    Slot slots[]{readSlot(root, digest, 0), readSlot(root, digest, 1)};
    if (slots[0].status == Status::Unreadable || slots[1].status == Status::Unreadable) ok = false;
    int idx = newest(slots);
    if (idx < 0) continue;
    const auto &r = *slots[idx].record;
    if (r.recent) list.push_back({r.basename,digest,r.recent,r.finished});
  }
  std::sort(list.begin(), list.end(), [](const Recent &a, const Recent &b) {
    return a.sequence == b.sequence ? a.digest < b.digest : a.sequence > b.sequence;
  });
  return ok;
}
} // namespace

bool validDigest(std::string_view digest) {
  return digest.size() == 64 && std::all_of(digest.begin(), digest.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}
bool validStyle(const ReadingStyle &s, bool inherit) {
  auto range = [inherit](int v, int lo, int hi) { return (inherit && v == -1) || (v >= lo && v <= hi); };
  return range(s.font,0,127) && ((inherit && s.fontSize == -1) || s.fontSize == 8 ||
    s.fontSize == 10 || s.fontSize == 12 || s.fontSize == 15) && range(s.lineHeight,0,2) &&
    range(s.margin,0,2) && range(s.showPictures,0,1) && range(s.useFontsInBook,0,1);
}
bool ensureDirectory(const std::string &root) {
  auto path = directory(root);
  if (mkdir(path.c_str(), 0700) == 0) return true;
  struct stat st{};
  return errno == EEXIST && !stat(path.c_str(), &st) && S_ISDIR(st.st_mode);
}
std::optional<Record> lookup(const std::string &root, std::string_view digest) {
  if (!validDigest(digest)) return {};
  Slot slots[]{readSlot(root, digest, 0), readSlot(root, digest, 1)};
  int idx = newest(slots);
  return idx < 0 ? std::nullopt : std::move(slots[idx].record);
}
bool save(const std::string &root, std::string_view digest, Record &r) {
  if (!validDigest(digest) || !validRecord(r) || r.revision == UINT64_MAX) return false;
  std::scoped_lock lock(writer);
  if (!ensureDirectory(root)) return false;
  Slot slots[]{readSlot(root, digest, 0), readSlot(root, digest, 1)};
  if (slots[0].status == Status::Unreadable || slots[1].status == Status::Unreadable) return false;
  int idx = newest(slots);
  if (idx < 0) {
    // A first write may have been interrupted. Recover in the unused slot and preserve the fragment.
    if (r.revision || (slots[0].status != Status::Missing && slots[1].status != Status::Missing)) return false;
  } else if (r.revision != slots[idx].record->revision) return false;
  int target = idx >= 0 ? 1 - idx : (slots[0].status == Status::Missing ? 0 : 1);
  const auto bytes = encode(r, digest, r.revision + 1);
  FILE *f = std::fopen(filename(root, digest, target).c_str(), "wb");
  if (!f) return false;
  bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size() &&
            !std::fflush(f) && !fsync(fileno(f));
  if (std::fclose(f)) ok = false;
  if (!ok) return false;
  auto verified = readSlot(root, digest, target).record;
  if (!verified || verified->revision != r.revision + 1) return false;
  ++r.revision;
  return true;
}
std::vector<Recent> recents(const std::string &root) {
  std::vector<Recent> list;
  enumerate(root, list);
  return list;
}
bool nextRecent(const std::string &root, uint64_t &sequence) {
  std::vector<Recent> list;
  if (!enumerate(root, list) || (!list.empty() && list.front().sequence == UINT64_MAX)) return false;
  sequence = 1 + (list.empty() ? legacyRecentSlots : std::max(legacyRecentSlots,list.front().sequence));
  return true;
}
bool trustedLegacy(const std::string &root, std::string_view basename, std::string_view digest) {
  if (!validName(basename) || !validDigest(digest)) return false;
  // rr2 published a completed digest receipt for accepted OPDS imports.
  if (basename.starts_with("rr-") && basename.ends_with(".epub") && basename.size() <= 39) {
    auto stem = basename.substr(0,basename.size() - 5);
    auto path = root + "/rr-import-v1/" + std::string(stem) + ".ok";
    FILE *receipt = std::fopen(path.c_str(),"rb");
    if (receipt) {
      char body[132];
      size_t n = std::fread(body,1,sizeof(body),receipt);
      bool ok = !std::ferror(receipt);
      if (std::fclose(receipt)) ok = false;
      std::string_view s(body,n);
      if (ok && n == 131 && s.starts_with("1 ") && s[66] == ' ' &&
          validDigest(s.substr(2,64)) && stem.substr(3,24) == s.substr(2,24) && s.substr(67) == digest)
        return true;
    }
  }
  FILE *f = std::fopen((directory(root) + "/legacy.map").c_str(), "rb");
  if (!f) return false;
  char line[324];
  bool matched = false, conflict = false;
  while (std::fgets(line, sizeof(line), f)) {
    std::string_view s(line);
    if (!s.ends_with('\n')) { conflict = true; break; }
    s.remove_suffix(1);
    if (s.size() < 66 || s[64] != '\t' || s.substr(65) != basename) continue;
    if (s.substr(0, 64) == digest) matched = true;
    else conflict = true;
  }
  bool ok = !std::ferror(f);
  if (std::fclose(f)) ok = false;
  return ok && matched && !conflict;
}
} // namespace EditionState
