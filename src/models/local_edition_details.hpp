#pragma once
#include <string>

namespace LocalEdition {
struct Details {std::string title, authors, publisher, date, series, edition;};
// Reads the bounded container and package only. Does not disturb the reader's open ZIP stream.
Details describe(const char *path);
}
