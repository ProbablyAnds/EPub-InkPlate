#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace CardStorage {
enum class Kind { Book, Temporary };
struct File {
  std::string name;
  uint64_t size = 0;
  Kind kind = Kind::Book;
  std::string digest;
};
struct Snapshot {
  bool mounted = false, complete = false;
  uint64_t total = 0, free = 0, booksBytes = 0, temporaryBytes = 0;
  std::vector<File> books, temporary;
};
Snapshot inspect();
Snapshot capacity();
void measure(Snapshot &volume);
std::string volumeId(bool create);
bool identify(File &file);
bool removeVerified(const File &file, const std::string &volume);
std::string sizeLabel(uint64_t bytes);
} // namespace CardStorage
