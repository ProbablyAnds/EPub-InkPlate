#pragma once
#include <string>

namespace ShelfContext {
struct State {
  bool results{};
  unsigned first{},page{};
  std::string anchor,anchorDigest,selected,selectedDigest,query,wakeName,wakeDigest;
  bool operator==(const State &) const = default;
};
bool load(const std::string &root,State &state);
bool save(const std::string &root,const State &state);
}
