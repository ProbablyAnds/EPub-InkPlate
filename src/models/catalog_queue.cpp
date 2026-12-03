#include "models/catalog_queue.hpp"
#if defined(ESP_PLATFORM) || defined(RIBBIT_CATALOG_TEST)
#include "models/edition_digest.hpp"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

namespace CatalogQueue {
namespace {
bool hex(std::string_view v) { return v.size() == 64 && v.find_first_not_of("0123456789abcdef") == v.npos; }
bool step(std::string_view v) {
  return v == "N" || v == "L" || v == "P" || v == "S" || (v.size() == 65 && v[0] == 'D' && hex(v.substr(1)));
}
bool titleOk(const std::string &v) {
  return !v.empty() && v.size() <= 180 &&
         std::none_of(v.begin(), v.end(), [](unsigned char c) { return c < 32 || c == 127; });
}
std::string path(const std::string &root, unsigned n) {
  return root + (n % 2 ? "/rr-import-v1/queue-v1-b" : "/rr-import-v1/queue-v1-a");
}
bool number(std::string_view s, unsigned &n) {
  auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), n);
  return !s.empty() && error == std::errc{} && end == s.data() + s.size();
}
std::string_view take(std::string_view &s, char sep) {
  auto at = s.find(sep);
  auto part = s.substr(0, at);
  s.remove_prefix(at == s.npos ? s.size() : at + 1);
  return part;
}
bool read(const std::string &name, Journal &journal, bool &missing) {
  auto *f = fopen(name.c_str(), "rb");
  if (!f) {
    missing = errno == ENOENT;
    return false;
  }
  std::string data;
  char buf[512];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) && data.size() < 24576)
    data.append(buf, n);
  bool ok = !ferror(f) && feof(f);
  fclose(f);
  if (!ok || data.size() > 24576)
    return false;
  std::string_view body(data);
  if (take(body, '\n') != "RibbitReader queue 1")
    return false;
  auto checksum = take(body, '\n');
  if (!hex(checksum) || Opds::digestText(std::string(body)) != checksum)
    return false;
  if (!number(take(body, '\n'), journal.generation) || !journal.generation)
    return false;
  while (!body.empty()) {
    auto row = take(body, '\n');
    unsigned state;
    Item i;
    i.profile = take(row, '\t');
    i.publication = take(row, '\t');
    if (!hex(i.profile) || !hex(i.publication) || !number(take(row, '\t'), state) ||
        state > static_cast<unsigned>(State::Duplicate))
      return false;
    i.state = static_cast<State>(state);
    auto route = take(row, '\t');
    i.title = row;
    if (!titleOk(i.title))
      return false;
    while (!route.empty()) {
      auto s = take(route, ',');
      if (!step(s) || i.route.size() >= 14)
        return false;
      i.route.emplace_back(s);
    }
    if (journal.items.size() >= LIMIT)
      return false;
    journal.items.push_back(std::move(i));
  }
  return true;
}
} // namespace
std::string publicationId(const std::string &profile, const Opds::Entry &e) {
  return Opds::digestText(profile + '\0' + e.id);
}
std::string folderStep(const Opds::Entry &e) { return "D" + Opds::digestText(e.id.empty() ? e.title : e.id); }
const char *resolve(const Opds::Transfer &get, const Opds::Cancel &cancel, const std::string &rootUrl,
                    const std::string &profile, const Item &q, Opds::Entry &result) {
  if (Opds::digestText(profile) != q.profile)
    return "Choose the original catalog profile.";
  auto matches = [&](const Opds::Entry &e) {
    return !e.id.empty() && publicationId(profile, e) == q.publication;
  };
  std::string url = rootUrl;
  size_t offset = 0;
  Opds::Feed page;
  for (size_t i = 0; i <= q.route.size(); ++i) {
    if (cancel())
      return "Download cancelled.";
    if (auto error = Opds::fetchFeed(get, url, offset, page))
      return error;
    for (const auto &entry : page.rows)
      if (matches(entry)) {
        result = entry;
        return nullptr;
      }
    if (i == q.route.size())
      break;
    auto &step = q.route[i];
    if (step == "L" && page.more) {
      offset += Opds::PAGE_SIZE;
      continue;
    }
    offset = 0;
    if (step == "N" && !page.next.empty())
      url = page.next;
    else if (step == "P" && !page.previous.empty())
      url = page.previous;
    else if (step.starts_with("D")) {
      auto row = std::find_if(page.rows.begin(), page.rows.end(),
                              [&](const auto &e) { return !e.navigation.empty() && folderStep(e) == step; });
      if (row == page.rows.end())
        return "Collection changed. Select the title again.";
      url = row->navigation;
    } else if (step == "S") {
      // Reissue the advertised search using only the safe saved title. Results
      // can reorder; the stable publication ID must still match before intake.
      std::string pattern;
      if (auto error = Opds::advertisedSearch(get, page, pattern))
        return error;
      auto term = q.title.substr(0, 96);
      while (!term.empty() && term.size() < q.title.size() &&
             (static_cast<unsigned char>(q.title[term.size()]) & 0xc0) == 0x80)
        term.pop_back();
      url = Opds::searchUrl(url, pattern, term);
      if (url.empty())
        return "Cannot refresh catalog search.";
      std::vector<std::string> visited;
      for (unsigned maxPages = 0; maxPages < 16; ++maxPages) {
        if (cancel())
          return "Download cancelled.";
        auto key = Opds::digestText(url + '\0' + std::to_string(offset));
        if (std::find(visited.begin(), visited.end(), key) != visited.end())
          return "Catalog navigation loop.";
        visited.push_back(std::move(key));
        if (auto error = Opds::fetchFeed(get, url, offset, page))
          return error;
        for (const auto &entry : page.rows)
          if (matches(entry)) {
            result = entry;
            return nullptr;
          }
        if (page.more)
          offset += Opds::PAGE_SIZE;
        else if (!page.next.empty()) {
          url = page.next;
          offset = 0;
        } else
          break;
      }
      return "Publication not found. Refresh its queue entry from the catalog.";
    } else
      return "Catalog navigation changed. Select the title again.";
  }
  return "Catalog item moved. Find the title again.";
}
bool Journal::load(const std::string &root) {
  struct stat info{};
  if (stat(root.c_str(), &info) != 0 || !S_ISDIR(info.st_mode))
    return false;
  Journal a, b;
  bool am = false, bm = false, av = false, bv = false;
  const bool owned = Opds::ownsStorage(root);
  if (owned) {
    av = read(path(root, 0), a, am);
    bv = read(path(root, 1), b, bm);
  }
  if (!av && !bv) {
    if (owned && !am && !bm)
      return false;
    // Earlier reader snapshots kept these two checksummed banks at the root.
    // Preserve those files and migrate the next successful write into our directory.
    Journal oldA, oldB;
    bool oldAm = false, oldBm = false;
    av = read(root + "/rr-queue-v1-a", oldA, oldAm);
    bv = read(root + "/rr-queue-v1-b", oldB, oldBm);
    if (!av && !bv) {
      if (!oldAm || !oldBm)
        return false;
      *this = {};
      return true;
    }
    a = std::move(oldA);
    b = std::move(oldB);
  }
  *this = av && (!bv || a.generation > b.generation) ? std::move(a) : std::move(b);
  return true;
}
bool Journal::save(const std::string &root) {
  auto next = generation + 1;
  if (!next || items.size() > LIMIT)
    return false;
  std::string body = std::to_string(next) + "\n";
  for (const auto &i : items) {
    if (!hex(i.profile) || !hex(i.publication) || !titleOk(i.title) || i.route.size() > 14)
      return false;
    body += i.profile + "\t" + i.publication + "\t" + std::to_string(static_cast<unsigned>(i.state)) + "\t";
    for (size_t k = 0; k < i.route.size(); ++k) {
      if (!step(i.route[k]))
        return false;
      if (k)
        body += ',';
      body += i.route[k];
    }
    body += "\t" + i.title + "\n";
  }
  std::string data = "RibbitReader queue 1\n" + Opds::digestText(body) + "\n" + body;
  auto dest = path(root, next);
  if (!Opds::prepareStorage(root))
    return false;
  // Only these two bank names inside the checked import directory are ours.
  // The opposite generation survives a partial write, including a torn header.
  int fd = open(dest.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
  if (fd < 0)
    return false;
  bool ok = write(fd, data.data(), data.size()) == static_cast<ssize_t>(data.size()) && fsync(fd) == 0;
  if (close(fd))
    ok = false;
  Journal checked;
  bool missing = false;
  if (!ok || !read(dest, checked, missing) || checked.generation != next)
    return false;
  generation = next;
  return true;
}
const char *Journal::add(const std::string &root, Item item) {
  if (!load(root))
    return "Cannot read saved queue.";
  for (auto &old : items)
    if (old.profile == item.profile && old.publication == item.publication) {
      if (!complete(old.state)) {
        auto previous = old;
        old.route = std::move(item.route);
        old.state = State::Pending;
        if (!save(root)) {
          old = std::move(previous);
          return "Cannot update saved queue.";
        }
      }
      return nullptr;
    }
  if (items.size() >= LIMIT) {
    auto first = std::find_if(items.begin(), items.end(), [](const Item &i) { return complete(i.state); });
    if (first == items.end())
      return "Queue limit reached. Remove a pending entry.";
    // The verified receipt remains in the import journal after leaving this list.
    items.erase(first);
  }
  if (item.title.find("://") != item.title.npos || item.title.find("apikey=") != item.title.npos ||
      item.title.find("token=") != item.title.npos)
    item.title = "Catalog item";
  for (char &c : item.title)
    if (static_cast<unsigned char>(c) < 32 || c == 127)
      c = ' ';
  items.push_back(std::move(item));
  if (save(root))
    return nullptr;
  items.pop_back();
  load(root);
  return "Cannot save queue on the card.";
}
bool complete(State s) { return s == State::Added || s == State::Duplicate; }
const char *label(State s) {
  switch (s) {
  case State::Pending:
    return "Waiting";
  case State::Interrupted:
    return "Interrupted";
  case State::Failed:
    return "Failed";
  case State::IndexPending:
    return "Saved / index pending";
  case State::Added:
    return "Added";
  case State::Duplicate:
    return "Already in Library";
  }
  return "";
}
} // namespace CatalogQueue
#endif
