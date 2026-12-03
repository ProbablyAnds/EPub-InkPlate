#include "controllers/clock.hpp"
#include "models/card_storage.hpp"
#include "models/card_writer.hpp"
#include "reader_paths.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
namespace fs = std::filesystem;
int main() {
  using namespace CardStorage;
  fs::path root(ReaderPaths::root()), books(ReaderPaths::books());
  assert(fs::create_directories(books));
  const fs::path path = books / "example.epub";
  std::ofstream(path) << "edition A";
  std::ofstream(books / "example.pars") << "personal";
  fs::path incomplete = root / "rr-import-v1";
  fs::create_directory(incomplete);
  auto first = "rr-" + std::string(24, 'a'),
       second = "rr-" + std::string(24, 'b');
  std::ofstream(incomplete / (first + ".part")) << "unfinished";
  std::ofstream(incomplete / (second + ".part")) << "complete";
  std::ofstream(incomplete / (second + ".txn")) << "recoverable";
  std::ofstream(incomplete / "private.part") << "leave this alone";
  assert(inspect().temporary.empty());
  std::ofstream(incomplete / "format") << "RibbitReader imports 1\n";
  auto s = capacity();
  assert(s.mounted && !s.complete && s.total > 0 && s.free <= s.total && s.books.empty());
  measure(s);
  measure(s);
  assert(s.mounted && s.complete && s.books.size() == 1 &&
         s.temporary.size() == 1);
  assert(s.booksBytes == 9 && s.temporaryBytes == 18 && s.free <= s.total);
  auto book = s.books.front();
  auto part = s.temporary.front();
  assert(identify(book) && identify(part));
  auto volume = volumeId(true);
  assert(volume.size() == 32 && volumeId(false) == volume);
  std::ofstream(path) << "edition B";
  assert(!removeVerified(book, volume));
  assert(fs::exists(path) && fs::exists(books / "example.pars"));
  assert(identify(book));
  assert(!removeVerified(book, std::string(32, 'f')));
  assert(removeVerified(book, volume));
  assert(fs::exists(books / "example.pars"));
  assert(!removeVerified(book, volume));
  assert(removeVerified(part, volume));
  assert(fs::is_regular_file(incomplete / (second + ".part")) &&
         fs::is_regular_file(incomplete / "private.part"));
  {
    CardWriter::Lease writer;
    CardWriter::Lease concurrent;
    assert(writer && !concurrent && CardWriter::busy());
  }
  assert(!CardWriter::busy());
  setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
  tzset();
  time_t time = 0;
  assert(Clock::parseLocal("2028-02-29 14:20", time));
  assert(!Clock::parseLocal("2027-02-29 14:20", time));
  assert(!Clock::parseLocal("2026-03-08 02:30", time));
  assert(!Clock::parseLocal("2026-11-01 01:30", time));
  assert(!Clock::parseLocal("2026-01-18 24:10", time));
  setenv("TZ", "SAST-2", 1);
  tzset();
  assert(Clock::parseLocal("2026-12-03 12:00", time));
  assert(Clock::setDateTime(time));
  char shown[8]{};
  Clock::localStatus(shown, sizeof(shown));
  assert(std::string(shown) == "12:00");
  std::cout << "PASS card capacity and classification, orphan admission, exact "
               "deletion, volume identity, writer exclusion, date and DST "
               "validation\n";
}
