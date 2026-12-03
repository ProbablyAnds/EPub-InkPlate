#pragma once
#include <string>
#include "models/opds_import.hpp"
#include <vector>

namespace CatalogQueue {
constexpr size_t LIMIT = 16;
enum class State { Pending, Interrupted, Failed, IndexPending, Added, Duplicate };
struct Item {
  std::string profile, publication, title;
  std::vector<std::string> route;
  State state = State::Pending;
};
struct Journal {
  std::vector<Item> items;
  unsigned generation = 0;
  bool load(const std::string &root);
  bool save(const std::string &root);
  const char *add(const std::string &root, Item item);
};
// Route steps contain hashes and direction tokens, never private network URLs.
std::string publicationId(const std::string &profile, const Opds::Entry &entry);
std::string folderStep(const Opds::Entry &entry);
const char *resolve(const Opds::Transfer &, const Opds::Cancel &, const std::string &rootUrl,
                    const std::string &profile, const Item &item, Opds::Entry &entry);
const char *label(State state);
bool complete(State state);
} // namespace CatalogQueue
