#pragma once
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace Opds {
enum class Provenance { Unknown, Browser, Catalog };
Provenance provenance(const std::string &root, std::string_view basename, std::string_view verifiedDigest);
// All edition identities are SHA-256 of the original bytes, regardless of intake limits.
std::string fileDigest(const std::string &path);
std::string fileDigest(const std::string &path, const std::function<bool()> &cancel);
std::string digestText(std::string_view text);
} // namespace Opds
