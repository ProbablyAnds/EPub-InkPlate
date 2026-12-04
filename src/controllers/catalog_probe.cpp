#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
#include "../../test/ribbit_network_probe.hpp"
#include "controllers/catalog_transport.hpp"
#include "controllers/catalog_controller.hpp"
#include "controllers/catalog_profile.hpp"
#include "controllers/wifi.hpp"
#include "helpers/reader_selftest.hpp"
#include "screen.hpp"
#include "models/books_dir.hpp"
#include "models/page_locs.hpp"
#include "reader_paths.hpp"
#include <cstring>
#include "esp_timer.h"
#include <dirent.h>
#include <unistd.h>

namespace {
Opds::Storage testStorage() { return Catalog::storage(); }
bool isImportStem(const std::string &stem) {
  if (stem.size() < 27 || !stem.starts_with("rr-") ||
      stem.substr(3, 24).find_first_not_of("0123456789abcdef") != std::string::npos)
    return false;
  if (stem.size() == 27)
    return true;
  auto suffix = stem.substr(27);
  return suffix.size() >= 2 && suffix.size() <= 3 && suffix[0] == '-' && suffix[1] >= '1' && suffix[1] <= '9' &&
         suffix.substr(1).find_first_not_of("0123456789") == suffix.npos && atoi(suffix.c_str() + 1) <= 31;
}
} // namespace
const char *ribbitNetworkProbe(const char *url, const char *ca, const char *expected, const char *run, std::string &name,
                               void (*passed)(const char *)) {
  const auto pass = [&](const char *id) {
    if (passed)
      passed(id);
  };
  if (!ReaderPaths::fixtureProfile)
    return "network.profile";
  if (!url || !ca || !expected || !run || strlen(run) != 24 || strspn(run, "0123456789abcdef") != 24 ||
      strlen(url) > Opds::MAX_URL || strlen(ca) > 4096 || strlen(expected) != 64)
    return "network.config";
  pageLocs.stopControlTask();
  if (wifi.connected())
    return "network.ui_expect_offline";
  const std::string uiRoot = Opds::resolve(url, std::string("ui/root?run=") + run);
  if (uiRoot.empty()) return "network.ui_root";
  if (auto failure = catalogController.selectFixtureTitle(url, ca, uiRoot.c_str()))
    return failure;
  pass("ui-title");
  ReaderSelfTest::onlineBenchWork(true);
  if (!wifi.fixtureLanOnly())
    return "network.ui_route";
  pass("isolation");
  struct Disconnect {
    ~Disconnect() { wifi.stop(); }
  } disconnect;
  Opds::Cancel active = [] { return false; };
  auto get = Catalog::transport(ca, active, [](size_t) {});
  Opds::Feed root, shelf, more;
  if (auto error = Opds::fetchFeed(get, url, 0, root))
    return Catalog::diagnostic("network.root", error);
  if (root.rows.size() != 1 || root.rows[0].navigation.empty())
    return "network.root_rows";
  pass("root");
  {
    Opds::Feed redirected;
    if (auto error = Opds::fetchFeed(get, Opds::resolve(url, "redirect"), 0, redirected))
      return Catalog::diagnostic("network.redirect", error);
    if (redirected.rows.size() != 1 || redirected.rows[0].navigation != root.rows[0].navigation)
      return "network.redirect_target";
    pass("redirect");
    auto denied = Opds::fetchFeed(get, Opds::resolve(url, "hostile"), 0, redirected);
    if (!denied || strcmp(denied, "Redirect to another server refused."))
      return "network.redirect_origin";
    pass("redirect-origin");
    // A successful trusted fetch has already established reachability. Require
    // certificate rejection specifically when the private test CA is omitted.
    auto publicRoots = Catalog::transport(nullptr, active, [](size_t) {});
    auto untrusted = Opds::fetchFeed(publicRoots, url, 0, redirected);
    if (!untrusted)
      return "network.untrusted_accepted";
    if (!strstr(untrusted, "Certificate rejected") || !Catalog::rejectedUntrustedIssuer())
      return Catalog::diagnostic("network.untrusted", untrusted);
    pass("untrusted-ca");
  }
  if (auto error = Opds::fetchFeed(get, root.rows[0].navigation, 0, shelf))
    return Catalog::diagnostic("network.shelf", error);
  if (shelf.rows.size() != 2 || shelf.rows[1].author != "Willow Pike")
    return "network.shelf_rows";
  pass("collection");
  if (auto error = Opds::fetchFeed(get, shelf.next, 0, more))
    return Catalog::diagnostic("network.pagination", error);
  if (more.rows.size() != 3)
    return "network.page_rows";
  pass("pagination");
  auto storage = testStorage();
  std::string other;
  auto err = Opds::importBook(storage, get, url, more.rows[0], other, active);
  if (!err || strcmp(err, "Network transfer interrupted."))
    return "network.interruption";
  pass("interrupted");
  err = Opds::importBook(storage, get, url, more.rows[1], other, active);
  if (!err || strcmp(err, "The catalog denied access to this item."))
    return "network.denied";
  pass("denied");
  err = Opds::importBook(storage, get, url, more.rows[2], other, active);
  if (!err || strcmp(err, "EPUB is damaged, encrypted or unsupported."))
    return "network.invalid_epub";
  pass("damaged");
  auto tiny = storage;
  tiny.available = [] { return uint64_t(512); };
  err = Opds::importBook(tiny, get, url, shelf.rows[0], other, active);
  if (!err || strcmp(err, "Not enough free space on the card."))
    return "network.storage";
  pass("storage");
  unsigned checks = 0;
  err = Opds::importBook(storage, get, url, shelf.rows[0], other, [&] { return ++checks > 1; });
  if (!err || strcmp(err, "Download cancelled."))
    return "network.cancel";
  pass("cancel");
  ReaderSelfTest::onlineBenchWork(false);
  if (auto failure = catalogController.saveFixtureTitle(name))
    return failure;
  pass("ui-import");
  auto noTransfer = [](const std::string &, size_t, bool, const Opds::Sink &, std::string &) -> const char * {
    return "Unexpected duplicate fetch.";
  };
  const auto savedProfile = Catalog::homeProfile();
  if (savedProfile.url != uiRoot || savedProfile.key.empty() ||
      Opds::importBook(storage, noTransfer, savedProfile.key, shelf.rows[1], other, active, expected) || other != name)
    return "network.duplicate";
  pass("duplicate");
  if (Opds::fileDigest(storage.books + "/" + name) != expected)
    return "network.digest";
  pass("digest");
  wifi.stop();
  int16_t index = -1;
  if (!booksDir.refresh(name.data(), index) || booksDir.findByFilename(name.c_str()) < 0)
    return "network.index";
  pass("index");
  return nullptr;
}

const char *ribbitNetworkReconnects(const char *url, const char *ca, void (*snapshot)(unsigned)) {
  if (!ReaderPaths::fixtureProfile || !url || !ca || !snapshot)
    return "network.stress_profile";
  const int64_t deadline = esp_timer_get_time() + 240000000;
  const unsigned before = wifi.verifiedLanJoins();
  for (unsigned i = 1; i <= 10; ++i) {
    if (esp_timer_get_time() >= deadline)
      return "network.stress_deadline";
    if (!wifi.startSta([&] { return esp_timer_get_time() >= deadline; }))
      return "network.stress_wifi";
    struct Disconnect {
      ~Disconnect() { wifi.stop(); }
    } disconnect;
    auto get = Catalog::transport(ca, [&] { return esp_timer_get_time() >= deadline; }, [](size_t) {});
    Opds::Feed feed;
    if (i == 1)
      snapshot(0);
    if (auto error = Opds::fetchFeed(get, url, 0, feed)) {
      snapshot(11);
      return Catalog::diagnostic("network.stress", error);
    }
    if (i == 1)
      snapshot(12);
    if (feed.rows.size() != 1 || !wifi.fixtureLanOnly())
      return "network.stress_route";
    wifi.stop();
    wifi_mode_t mode = WIFI_MODE_NULL;
    auto status = esp_wifi_get_mode(&mode);
    if (!(status == ESP_ERR_WIFI_NOT_INIT || (status == ESP_OK && mode == WIFI_MODE_NULL)))
      return "network.stress_radio";
    if (i == 1 || i == 10)
      snapshot(i);
  }
  return wifi.verifiedLanJoins() == before + 10 ? nullptr : "network.stress_count";
}

const char *ribbitNetworkCleanup() {
  if (!ReaderPaths::fixtureProfile)
    return "network.cleanup.profile";
  std::string root = ReaderPaths::root();
  auto dir = root + "/rr-import-v1";
  DIR *d = opendir(dir.c_str());
  if (!d)
    return errno == ENOENT ? nullptr : "network.cleanup.folder";
  std::vector<std::string> files;
  while (auto *de = readdir(d)) {
    std::string item = de->d_name;
    if (item == "." || item == ".." || item == "format")
      continue;
    if (item == "queue-v1-a" || item == "queue-v1-b") {
      files.push_back(item);
      continue;
    }
    auto dot = item.rfind('.');
    if (dot == item.npos || !isImportStem(item.substr(0, dot)) ||
        (item.substr(dot) != ".txn" && item.substr(dot) != ".ok" && item.substr(dot) != ".part")) {
      closedir(d);
      return "network.cleanup.unexpected_file";
    }
    files.push_back(item);
  }
  closedir(d);
  for (const auto &item : files) {
    if (item == "queue-v1-a" || item == "queue-v1-b") {
      if (unlink((dir + "/" + item).c_str()))
        return "network.cleanup.queue";
      continue;
    }
    auto stem = item.substr(0, item.find('.'));
    for (auto ext : {".epub", ".toc", ".toc.new", ".toc.bak", ".pars", ".locs", ".locs.new", ".locs.bak"}) {
      if (unlink((std::string(ReaderPaths::books()) + "/" + stem + ext).c_str()) && errno != ENOENT)
        return "network.cleanup.book";
    }
    if (unlink((dir + "/" + item).c_str()))
      return "network.cleanup.record";
  }
  if (unlink((dir + "/format").c_str()) && errno != ENOENT)
    return "network.cleanup.marker";
  return rmdir(dir.c_str()) ? "network.cleanup.rmdir" : nullptr;
}

const char *ribbitDiscardFixtureDownload(const std::string &name, const std::string &digest) {
  // A fresh acquisition must exercise HTTPS on every connect. Remove only
  // the exact fixture EPUB just read back and its own generated receipt/sidecars.
  if (!ReaderPaths::fixtureProfile || !name.ends_with(".epub") ||
      !isImportStem(name.substr(0, name.size() - 5)) || !EditionState::validDigest(digest))
    return "native.cleanup.scope";
  const std::string root = ReaderPaths::root(), books = ReaderPaths::books();
  const auto stem = name.substr(0, name.size() - 5);
  if (!Opds::ownsStorage(root) || Opds::fileDigest(books + "/" + name) != digest)
    return "native.cleanup.digest";
  for (auto ext : {".epub", ".toc", ".toc.new", ".toc.bak", ".pars", ".locs", ".locs.new", ".locs.bak"})
    if (unlink((books + "/" + stem + ext).c_str()) && errno != ENOENT) return "native.cleanup.file";
  if (unlink((root + "/rr-import-v1/" + stem + ".ok").c_str())) return "native.cleanup.receipt";
  int16_t ignored = -1;
  return booksDir.refresh(nullptr, ignored) && booksDir.findByFilename(name.c_str()) < 0
           ? nullptr : "native.cleanup.index";
}
#endif
