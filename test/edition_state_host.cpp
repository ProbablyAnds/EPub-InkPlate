#include "models/edition_state.hpp"
#include "models/edition_digest.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using namespace EditionState;
static std::string read(const fs::path &path) {
  std::ifstream f(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(f),{}};
}
static void write(const fs::path &path, const std::string &bytes) {
  std::ofstream f(path,std::ios::binary);
  f.write(bytes.data(),bytes.size());
  f.close();
  assert(f);
}
int main(int argc, char **argv) {
  assert(argc == 2);
  fs::path root(argv[1]), cardB = root / "second-card";
  fs::create_directory(cardB);
  const auto first = root / "edition.epub", renamed = root / "renamed.epub";
  write(first,"edition 1");
  const auto key = Opds::fileDigest(first);
  assert(validDigest(key));
  Record r;
  r.basename = first.filename();
  r.anchor = {2,703};
  r.bookmarks = {{1,401},{2,703}};
  r.overrides = {-1,15,2,0,1,-1};
  assert(nextRecent(root,r.recent) && r.recent == legacyRecentSlots+1 && save(root,key,r));
  const auto a = root / "reader_state" / (key + ".a");
  const auto b = root / "reader_state" / (key + ".b");
  assert(fs::exists(a));
  fs::rename(first,renamed);
  assert(Opds::fileDigest(renamed) == key && lookup(root,key)->anchor == r.anchor);
  write(first,"edition 2");
  const auto different = Opds::fileDigest(first);
  assert(different != key && !lookup(root,different));
  r.basename = renamed.filename();
  Record stale = r;
  r.anchor = {3,230}; r.finished = true;
  assert(save(root,key,r) && !save(root,key,stale));
  const auto latest = read(b);
  for (size_t cut = 0; cut < latest.size(); ++cut) {
    write(b,latest.substr(0,cut));
    auto prev = lookup(root,key);
    assert(prev && prev->revision == stale.revision && prev->anchor == stale.anchor && !prev->finished);
  }
  for (size_t flip = 0; flip < latest.size(); ++flip) {
    auto corrupt = latest;
    corrupt[flip] ^= 0x40;
    write(b,corrupt);
    assert(lookup(root,key)->revision == stale.revision);
  }
  write(b,latest);
  auto restored = lookup(root,key);
  assert(restored && restored->anchor == r.anchor && restored->finished && restored->bookmarks == r.bookmarks &&
         restored->overrides == r.overrides && restored->basename == renamed.filename());
  assert(!lookup(cardB,key));
  Record elsewhere;
  elsewhere.basename = r.basename; elsewhere.anchor = {1,1};
  assert(save(cardB,key,elsewhere) && lookup(root,key)->anchor == r.anchor);
  for (int i = 0; i < 14; ++i) {
    Record book;
    book.basename = std::to_string(i) + ".epub";
    assert(nextRecent(root,book.recent) && save(root,Opds::digestText(book.basename),book));
  }
  auto latestBooks = recents(root);
  assert(latestBooks.size() == 15 && latestBooks.back().digest == key && latestBooks.front().sequence == legacyRecentSlots+15);
  Record imported;
  imported.basename = "earlier.epub";
  imported.recent = legacyRecentSlots;
  auto historical = Opds::digestText("legacy");
  assert(save(root,historical,imported) && recents(root).back().digest == historical);
  assert(!trustedLegacy(root,"edition.epub",different));
  write(root / "reader_state/legacy.map",key + "\tedition.epub\n");
  assert(trustedLegacy(root,"edition.epub",key) && !trustedLegacy(root,"edition.epub",different));
  write(root / "reader_state/legacy.map",key + "\tedition.epub\n" + different + "\tedition.epub\n");
  assert(!trustedLegacy(root,"edition.epub",key));
  assert(!save(root,"../escape",r));
  auto invalid = r;
  invalid.anchor.offset = -1;
  assert(!save(root,key,invalid));
  auto retry = r;
  const auto lastGood = read(b);
  fs::remove(a); fs::create_directory(a);
  assert(!save(root,key,retry) && read(b) == lastGood);
  std::cout << "PASS edition journal, torn writes at every byte, corruption, stale generation, aliases, "
               "same-size replacement, reimport, two cards, legacy conflicts, bookmarks, finish, style and 15 recents\n";
}
