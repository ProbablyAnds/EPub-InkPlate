#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS

#include "helpers/reader_selftest.hpp"
#include "helpers/reader_busy.hpp"
#include "controllers/original_touch.hpp"
#include "controllers/reader_settings.hpp"
#include "helpers/original_6plus_setup.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/back_lit.hpp"
#include "controllers/book_param_controller.hpp"
#include "helpers/goto_deep_sleep.hpp"
#include "esp_sleep.h"
#include "controllers/book_controller.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/web_server.hpp"
#include "controllers/wifi.hpp"
#include "controllers/catalog_controller.hpp"
#include "controllers/catalog_profile.hpp"
#include "controllers/catalog_transport.hpp"
#include "controllers/native_tunnel.hpp"
#include "controllers/settings_store.hpp"
#include "helpers/native_provision.hpp"
#include "helpers/catalog_key_qualification.hpp"
#include "models/opds_import.hpp"
#include "config.hpp"
#include "driver/rtc_io.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "soc/rtc.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/soc.h"
#include "models/nvs_mgr.hpp"
#include "reader_paths.hpp"
#include "controllers/reader_overlay.hpp"
#include "controllers/device_pages.hpp"
#include "viewers/reader_shell.hpp"
#include "models/card_storage.hpp"
#include "models/card_writer.hpp"
#include "reader_trace.hpp"
#include <atomic>
#include "screen.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "../../test/ribbit_network_probe.hpp"
#include "../../test/ribbit_fixture_ca.hpp"
#include "../../test/ribbit_history_probe.hpp"
#include "../../test/ribbit_resume_probe.hpp"

namespace ReaderSelfTest {
namespace {
enum class Mode { Normal, Owner, OwnerPanel, Legacy, Demo, Start, Missing, Resume, TouchLoop, Network, Downloaded, Native, NativePrep, NativeResume, NativeSleep, NativeWake, Keyboard, Storage, Capacity, Sleep, Wake, IdleTimers, IdleWake, IdleSample, Feedback, ResumeUI, Publisher, FontResume, Cleanup };
Mode mode = Mode::Normal;
char runId[25]{};
constexpr uart_port_t port = UART_NUM_0;
bool readerUart = false;
bool verifyDemoBoard = false;
bool applyNativeProfile = false, privateLoginDisplay = false;
bool deferNodeRevocation = false, standaloneNodeRevocation = false;
bool stressNetwork = false, emptyShelfBoot = false;
enum class ProbeRoute { None, Automatic, RelayOnly };
ProbeRoute probeRoute = ProbeRoute::None;
bool mounted = false, libraryReady = false;
enum class IdlePhase { Inactive, AwaitingLight, Sleeping, TenExpired };
IdlePhase idlePhase = IdlePhase::Inactive;
int64_t idleSelectedUs = 0, idleStartedUs = 0;
uint32_t idlePriorWakes = 0;
const char *idleError = nullptr;
std::string fixtureAuthKey;
enum class NativeFault { None, Cancel, Short };
NativeFault nativeFault = NativeFault::None;
std::atomic<bool> observingOnline{false};

void event(const char *step, const char *status, const char *value = "-") {
  if (mode == Mode::Normal) return;
  std::printf("\nRR1 %s %s %s %s\n", runId, step, status, value);
  std::fflush(stdout);
}

void onlineMarker(const char *kind, const char *label) {
  static std::mutex ordering;
  std::lock_guard lock(ordering);
  char value[70];
  snprintf(value, sizeof(value), "%s,%s,%lld", kind, label, esp_timer_get_time() / 1000);
  event("online-journey", "OBSERVED", value);
}

void beginOnline(const char *scope) {
  onlineMarker("begin", scope);
  observingOnline = true;
}

void endOnline(const char *scope) {
  observingOnline = false;
  onlineMarker("end", scope);
}

void measurements(const char *phase) {
  char value[140];
  const auto internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  const auto external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  snprintf(value, sizeof(value), "%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lld",
           static_cast<unsigned long>(heap_caps_get_free_size(internal)),
           static_cast<unsigned long>(heap_caps_get_minimum_free_size(internal)),
           static_cast<unsigned long>(heap_caps_get_largest_free_block(internal)),
           static_cast<unsigned long>(heap_caps_get_free_size(external)),
           static_cast<unsigned long>(heap_caps_get_minimum_free_size(external)),
           static_cast<unsigned long>(heap_caps_get_largest_free_block(external)),
           static_cast<unsigned long>(uxTaskGetStackHighWaterMark(nullptr)), esp_timer_get_time()/1000);
  event(phase, "METRIC", value);
}

void releaseSerial() {
  if (readerUart) uart_driver_delete(port);
  readerUart = false;
}

[[noreturn]] void returnToOwner() {
  // Every boot starts in the owner profile unless a fresh USB request arrives.
  bool sdPadParked = true;
  if (libraryReady && fixtureProfile()) {
    pageLocs.stopControlTask();
    booksDir.closeDb();
  }
  if (mounted) {
    Original6Plus::tracePins("park");
    Original6Plus::traceAck("park");
    eventMgr.parkTouch();
    touch_screen.shutdown();
    Original6Plus::tracePins("touch-off");
    front_light.disable();
    Original6Plus::tracePins("light-off");
    sd_card.deepSleep();
    // Match InkPlatePlatform::restart() on the original 6PLUS. SD MISO is
    // also the ESP32 MTDI strap. Board setup releases this pad before SD use.
    sdPadParked = rtc_gpio_isolate(GPIO_NUM_12) == ESP_OK;
    Original6Plus::tracePins("card-idle");
    e_ink.turn_off();
    Original6Plus::tracePins("display-off");
    Original6Plus::traceAck("display-off");
  }
  // The host issues a single EN pulse only after file activity and peripherals are quiet.
  // A lost cable simply returns to normal reading. No test profile survives reset.
  if (sdPadParked) event("reset-ready", "READY");
  else event("reset-ready", "FAIL", "sd-pad-isolation");
  vTaskDelay(pdMS_TO_TICKS(12000));
  esp_restart();
  __builtin_unreachable();
}

bool line(std::string &out, size_t limit, unsigned timeoutMs) {
  const int64_t deadline = esp_timer_get_time() + int64_t(timeoutMs) * 1000;
  out.clear();
  while (esp_timer_get_time() < deadline) {
    uint8_t c;
    if (uart_read_bytes(port, &c, 1, pdMS_TO_TICKS(20)) != 1) continue;
    if (c == '\n' && !out.empty()) return true;
    if (c == '\r' || c == '\n') continue;
    if (c < 32 || c > 126 || out.size() >= limit) return false;
    out.push_back(char(c));
  }
  return false;
}

std::string path(const char *name) { return std::string(ReaderPaths::root()) + "/" + name; }
bool writeNew(const char *name, const void *bytes, size_t size) {
  const int fd = open(path(name).c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0) return false;
  bool ok = write(fd, bytes, size) == static_cast<ssize_t>(size) && fsync(fd) == 0;
  return close(fd) == 0 && ok;
}
extern const uint8_t fixtureA[] asm("_binary_rr_a_epub_start");
extern const uint8_t fixtureAEnd[] asm("_binary_rr_a_epub_end");
extern const uint8_t fixtureB[] asm("_binary_rr_b_epub_start");
extern const uint8_t fixtureBEnd[] asm("_binary_rr_b_epub_end");
bool writeFixtureA() { return writeNew("books/rr-a.epub", fixtureA, fixtureAEnd - fixtureA); }
bool writeFixtureB() { return writeNew("books/rr-b.epub", fixtureB, fixtureBEnd - fixtureB); }

bool matchesRun(const char *record) {
  FILE *f = fopen(path(record).c_str(), "rb");
  if (!f) return false;
  char bytes[25]{};
  size_t n = fread(bytes, 1, sizeof(bytes), f);
  bool ok = n == 24 && !memcmp(bytes, runId, 24) && !ferror(f);
  fclose(f);
  return ok;
}

bool ownsDirectory() { return matchesRun("owner.rr"); }

bool removeOptional(const std::string &name) { return unlink(name.c_str()) == 0 || errno == ENOENT; }
bool cleanupCapacity() {
  struct stat capacityMarker;
  if (stat(path("capacity.rr").c_str(), &capacityMarker) == 0) {
    for (int i = 3; i <= 201; ++i) {
      for (const char *ext : {"epub", "locs", "pars", "toc"}) {
        char name[48];
        snprintf(name, sizeof(name), "books/rr-size-%03d.%s", i, ext);
        if (!removeOptional(path(name))) return false;
      }
    }
    if (!removeOptional(path("capacity.rr"))) return false;
  }
  return true;
}
bool cleanup() {
  // The random run directory was created exclusively. Remove only files our
  // local or network tests named. An unknown file causes rmdir to fail closed.
  if (!ownsDirectory()) return false;
  for (const char *stem : {"rr-a", "rr-b", "rr-upload", "rr-z-qualification", "rr-publisher", "rr-resume-probe"}) {
    for (const char *ext : {".epub", ".locs", ".locs.bak", ".locs.new", ".pars", ".toc", ".toc.bak", ".toc.new"})
      if (!removeOptional(path(("books/" + std::string(stem) + ext).c_str()))) return false;
  }
  if (!cleanupCapacity()) return false;
  if (!removeOptional(path("publisher.part"))) return false;
  if (!removeOptional(path("idle.rr"))) return false;
  const auto journal=path("reader_state");
  if (DIR *states=opendir(journal.c_str())) {
    std::vector<std::string> own;
    bool safe=true;
    while (auto *entry=readdir(states)) {
      std::string n=entry->d_name;
      if (n=="." || n=="..") continue;
      if (n=="volume.id" || n=="shelf.context.a" || n=="shelf.context.b" ||
          (n.size()==66 && EditionState::validDigest(n.substr(0,64)) &&
          (n.ends_with(".a") || n.ends_with(".b")))) own.push_back(n);
      else safe=false;
    }
    closedir(states);
    if (!safe) return false;
    for (auto &n:own) if (!removeOptional(journal+"/"+n)) return false;
    if (rmdir(journal.c_str())) return false;
  } else if (errno!=ENOENT) return false;
  for (const char *file : {"books_dir.db","new_dir.db","books_dir.db.previous","books_dir.db.previous.tmp","books_dir.db.swap","config.txt","config.txt.new","config.txt.bak","rr-queue-v1-a","rr-queue-v1-b","download.rr","native.rr"})
    if (!removeOptional(path(file))) return false;
  if (rmdir(ReaderPaths::books()) && errno != ENOENT) return false;
  DIR *dir = opendir(ReaderPaths::root());
  if (!dir) return false;
  bool safe = true;
  while (dirent *entry = readdir(dir)) {
    if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..") &&
        strcmp(entry->d_name, "owner.rr")) safe = false;
  }
  closedir(dir);
  return safe && removeOptional(path("owner.rr")) && rmdir(ReaderPaths::root()) == 0;
}

void tap(int x, int y) {
  appController.inputEvent({EventMgr::EventKind::TAP, uint16_t(x), uint16_t(y), 0});
  appController.finishTransitions();
}
void reachShelf() {
  appController.setController(AppController::Ctrl::DIR);
  appController.finishTransitions();
  if (booksDirController.showingDetails()) tap(78,72);
  if (booksDirController.showingResults()) tap(78,72);
  if (!booksDirController.showingShelf()) bootFailure("fixture-library-entry");
}

bool enterSearch(const char *query, int64_t *submitLatencyMs = nullptr) {
  tap(379,164);
  const char *rows[]={"qwertyuiop","asdfghjkl","zxcvbnm"};
  for (;*query;++query) {
    bool found=false;
    for (int row=0;row<3;++row) {
      const auto *key=strchr(rows[row],std::tolower(static_cast<unsigned char>(*query)));
      if (!key) continue;
      int x=(758-int(strlen(rows[row]))*68)/2+int(key-rows[row])*68+32;
      tap(x,621+row*84);
      found=true;break;
    }
    if (!found) return false;
  }
  const auto start=esp_timer_get_time();
  tap(691,873);
  if (submitLatencyMs) *submitLatencyMs = (esp_timer_get_time() - start) / 1000;
  return true;
}

bool fixtureBookOpen() {
  return appController.current() == AppController::Ctrl::BOOK &&
         path("books/rr-b.epub") == bookController.currentFilename();
}

bool waitPages() {
  const int64_t end = esp_timer_get_time() + 60000000;
  while (esp_timer_get_time()<end) {
    if (bookController.pendingPreparation()) bookController.pollPreparation();
    if (pageLocs.isComputationCompleted() && !bookController.pendingPreparation())
      return bookController.hasRenderedPassage();
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return false;
}

void emitPage(const char *step, const PageId &id, uint32_t fingerprint) {
  char value[80];
  snprintf(value, sizeof(value), "%d,%ld,%08lx", int(id.itemrefIndex), long(id.offset),
           static_cast<unsigned long>(fingerprint));
  event(step, "PASS", value);
}

bool radioOff() {
  wifi_mode_t mode = WIFI_MODE_NULL;
  auto err = esp_wifi_get_mode(&mode);
  return err == ESP_ERR_WIFI_NOT_INIT || (err == ESP_OK && mode == WIFI_MODE_NULL);
}
void offline() {
  if (!radioOff()) bootFailure("offline-radio");
  if (emptyShelfBoot) {
    if (!booksDir.isAvailable() || booksDir.getBookCount() != 0 ||
        appController.current() != AppController::Ctrl::DIR) bootFailure("empty-shelf");
    event("shelf-empty", "OBSERVED", "0");
    int16_t index = -1;
    if (!writeFixtureA()) bootFailure("one-book-create");
    if (!booksDir.refresh(nullptr,index)) {
      char code[12];snprintf(code,sizeof(code),"%d",errno);
      event("one-book-index","FAIL",code);returnToOwner();
    }
    if (booksDir.getBookCount()!=1) bootFailure("one-book-count");
    if (booksDir.findByFilename("rr-a.epub")!=0) bootFailure("one-book-alias");
    event("shelf-single", "OBSERVED", "1");
    if (!writeFixtureB() || !booksDir.refresh(nullptr, index)) bootFailure("fixture-add-second");
  }
  if (booksDir.getBookCount() != 2) bootFailure("fixture-count");
  event("fixture-count", "PASS", "2");
  const int w = Screen::getWidth(), h = Screen::getHeight();
  enterSearch("pond");
  if (!booksDirController.showingResults() || booksDirController.resultCount() != 2) bootFailure("search-title");
  const size_t resultPage = booksDirController.currentResultPage();
  tap(w / 2, 438);
  tap(112, 660);
  if (!fixtureBookOpen()) bootFailure("search-title");
  event("search-title", "PASS", "rr-b");
  if (!waitPages()) bootFailure("pagination");
  const PageId first = bookController.getCurrentPageId();
  const auto firstHash = screen.pageFingerprint();
  if (!(first == PageId{0, 0}) || !firstHash) bootFailure("first-page");
  emitPage("first-page", first, firstHash);
  tap(w - 32, h / 2);
  const PageId second = bookController.getCurrentPageId();
  const auto secondHash = screen.pageFingerprint();
  if (!(second == PageId{1, 0}) || !secondHash || secondHash == firstHash)
    bootFailure("forward-page");
  measurements("render-resources");
  emitPage("forward-page", second, secondHash);
  tap(32, h / 2);
  if (!(bookController.getCurrentPageId() == first) || screen.pageFingerprint() != firstHash)
    bootFailure("back-page");
  emitPage("back-page", first, firstHash);
  tap(w / 2, h / 2);
  tap(100, 886);
  if (!booksDirController.showingResults() || booksDirController.currentResultPage() != resultPage ||
      booksDirController.resultCount() != 2) bootFailure("back-results");
  event("back-results", "PASS");
  tap(78, 72);
  enterSearch("mArSh");
  if (!booksDirController.showingResults() || booksDirController.resultCount() != 1)
    bootFailure("author-result-count");
  tap(w / 2, 336);
  if (!booksDirController.showingDetails()) {
    if (booksDirController.showingMissing()) bootFailure("author-edition-missing");
    bootFailure("author-row");
  }
  tap(112, 660);
  if (!fixtureBookOpen()) {
    if (booksDirController.showingDetails()) bootFailure("author-details-button");
    if (booksDirController.showingMissing()) bootFailure("author-file-changed");
    if (appController.current()!=AppController::Ctrl::BOOK) bootFailure("author-open-controller");
    bootFailure("author-wrong-edition");
  }
  // The EPUB and controller exist before a cold author reopen presents its
  // passage. A tap during that interval is deliberately consumed as busy input.
  if (!waitPages() || !(bookController.logicalAnchor() == first)) bootFailure("author-open-passage");
  event("search-author", "PASS", "rr-b");
  tap(w - 32, h / 2);
  if (!bookController.hasRenderedPassage() || !(bookController.getCurrentPageId() == second) ||
      !(bookController.logicalAnchor() == second) || screen.pageFingerprint() != secondHash)
    bootFailure("save-turn-frame");
  const auto record = EditionState::lookup(ReaderPaths::root(),bookController.activeBook()->getEditionDigest());
  if (!record || record->anchor != EditionState::Anchor{second.itemrefIndex,second.offset} ||
      !bookController.checkpoint()) bootFailure("save-edition-journal");
  booksDirController.saveLastBook(bookController.getCurrentPageId(), true);
  uint32_t id{}, expectedId{};
  NVSMgr::NVSData last{};
  if (!booksDir.getBookId(booksDir.findByFilename("rr-b.epub"),expectedId)) bootFailure("save-cache-book");
  const bool cached = nvsMgr.getLast(id,last);
  if (!cached || id != expectedId || !last.wasShown || last.itemrefIndex != second.itemrefIndex || last.offset != second.offset) {
    nvs_stats_t stats{};
    const auto err = nvs_get_stats("nvs",&stats);
    char detail[80];
    std::snprintf(detail,sizeof(detail),"%u,%u,%u,%d,%ld,%d,%zu,%zu",unsigned(cached),unsigned(id == expectedId),
                  unsigned(last.wasShown),int(last.itemrefIndex),long(last.offset),int(err),stats.free_entries,stats.namespace_count);
    event("save-nvs-readback","FAIL",detail);
    returnToOwner();
  }
  emitPage("save", second, screen.pageFingerprint());
  returnToOwner();
}
void resume() {
  if (!radioOff()) bootFailure("resume-radio");
  NVSMgr::NVSData persisted{};
  uint32_t savedId, expectedId;
  auto index = booksDir.findByFilename("rr-b.epub");
  if (index < 0 || !booksDir.getBookId(index, expectedId)) bootFailure("resume-fixture-index");
  if (!nvsMgr.getLast(savedId, persisted)) bootFailure("resume-nvs-missing");
  if (savedId != expectedId || !persisted.wasShown) bootFailure("resume-nvs-book");
  char observed[40];
  snprintf(observed, sizeof(observed), "%d,%ld", int(persisted.itemrefIndex), long(persisted.offset));
  event("resume-nvs", "OBSERVED", observed);
  if (persisted.itemrefIndex != 1 || persisted.offset != 0) bootFailure("resume-nvs-position");
  if (appController.current() != AppController::Ctrl::BOOK) bootFailure("resume-controller");
  if (!fixtureBookOpen()) bootFailure("resume-filename");
  if (!waitPages()) bootFailure("resume-page-map");
  const PageId id = bookController.getCurrentPageId();
  snprintf(observed, sizeof(observed), "%d,%ld", int(id.itemrefIndex), long(id.offset));
  event("resume-render-position", "OBSERVED", observed);
  if (!(id == PageId{1, 0})) bootFailure("resume-render-position");

  emitPage("resume", id, screen.pageFingerprint());
  returnToOwner();
}
int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

void receiveNetwork(bool demo, std::string &url, std::string &digest, std::string &pem) {
  event(demo ? "demo-params" : "network-params", "READY");
  std::string hex, clock;
  if (!line(clock, 16, 10000) || clock.size() != 10 ||
      clock.find_first_not_of("0123456789") != std::string::npos) bootFailure("network-time");
  timeval tv{static_cast<time_t>(std::strtoll(clock.c_str(), nullptr, 10)), 0};
  if (tv.tv_sec < 1704067200 || settimeofday(&tv, nullptr) != 0) bootFailure("network-time");
  if (!line(url, 384, 10000) || !line(digest, 64, 5000) || !line(hex, 5000, 5000) ||
      !url.starts_with("https://") || digest.size() != 64 || hex.empty() || hex.size() % 2)
    bootFailure("network-params");
  for (size_t i = 0; i < hex.size(); i += 2) {
    int a = hexValue(hex[i]), b = hexValue(hex[i + 1]);
    if (a < 0 || b < 0) bootFailure("network-params");
    pem.push_back(char(a * 16 + b));
  }
  // Raw credentials travel only over the selected physical serial link, never in logs or storage.
  std::string ssid, pwd;
  if (!line(ssid, 65, 5000) || !line(pwd, 129, 5000)) bootFailure("network-params");
  auto decode = [](const std::string &encoded, std::string &value) {
    if (encoded == "-") return true;
    if (encoded.size() % 2) return false;
    for (size_t i = 0; i < encoded.size(); i += 2) {
      int a = hexValue(encoded[i]), b = hexValue(encoded[i+1]);
      if (a < 0 || b < 0 || (a == 0 && b == 0)) return false;
      value.push_back(char(a * 16 + b));
    }
    return true;
  };
  std::string station, password;
  if (!decode(ssid, station) || !decode(pwd, password)) bootFailure("network-params");
  if (demo) {
    if (!catalogController.setDemo(url, pem, station, password)) bootFailure("demo");
  } else if (!station.empty() && !wifi.setTestStation(station, password)) bootFailure("network-params");
}

void emitDownloadedPage(const char *step,const char *label,const std::string &registeredDigest) {
  const auto book=bookController.activeBook();
  if (!fixtureProfile() || !ownsDirectory() ||
      (mode!=Mode::Network && mode!=Mode::Downloaded && mode!=Mode::Native && mode!=Mode::NativeResume) ||
      !book || book->getEditionDigest()!=registeredDigest || !bookController.hasRenderedPassage())
    bootFailure("download-frame-scope");
  const auto *pixels=screen.fixturePortraitPixels();
  if (!pixels) bootFailure("download-frame-buffer");
  const size_t bytes=size_t(Screen::getWidth())*(Screen::getHeight()/8);
  auto *snapshot=static_cast<uint8_t *>(heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if (!snapshot) bootFailure("download-frame-buffer");
  // Keep the original displayed page. Sending serial chunks can take seconds.
  const auto id=bookController.getCurrentPageId();
  const auto fingerprint=screen.pageFingerprint();
  memcpy(snapshot,pixels,bytes);
  ReaderTrace::captureFixtureScreen(label,snapshot);
  heap_caps_free(snapshot);
  emitPage(step,id,fingerprint);
}

void saveDownloadedPassage(const std::string &name, const std::string &digest, const char *marker) {
  const auto registered = name + '\n' + digest;
  const auto filename = path(("books/" + name).c_str());
  if (!radioOff() || !writeNew(marker, registered.data(), registered.size()) ||
      !booksDirController.openShelfBook(name.c_str())) bootFailure("download-save");
  appController.finishTransitions();
  if (!waitPages() || appController.current()!=AppController::Ctrl::BOOK ||
      bookController.currentFilename()!=filename || !BookController::shelfState(filename).recent)
    bootFailure("download-save");
  const auto firstDownloaded=bookController.logicalAnchor();
  tap(screen.getWidth()-32,screen.getHeight()/2);
  if (bookController.logicalAnchor()==firstDownloaded || !bookController.checkpoint())
    bootFailure("download-passage-save");
  booksDirController.saveLastBook(bookController.getCurrentPageId(), true);
  emitDownloadedPage("download-save","download-source",digest);
  returnToOwner();
}

void network() {
  std::string url, digest, pem, name;
  receiveNetwork(false, url, digest, pem);
  if (!ownsDirectory() || !SettingsStore::claimFixture()) bootFailure("network-ui-profile");
  catalogStage("params-accepted");
  reachShelf();
  catalogStage("shelf-ready");
  const auto reportConnectRetries = [] {
    const auto counts = Catalog::retryCounts();
    char value[48];
    snprintf(value, sizeof(value), "%u,%u,%u", counts.attempted, counts.recovered, counts.exhausted);
    event("connect-retries", "OBSERVED", value);
    snprintf(value, sizeof(value), "%u,%u,%u", counts.initialTimeout, counts.peerReset, counts.peerEof);
    event("connect-reasons", "OBSERVED", value);
  };
  beginOnline("lan");
  const char *err = ribbitNetworkProbe(url.c_str(), pem.c_str(), digest.c_str(), runId, name,
      [](const char *step) { event("network-check", "OBSERVED", step); });
  endOnline("lan");
  if (err) {
    reportConnectRetries();
    // The network probe returns a fixed diagnostic identifier; redact any other text.
    bool fixed = strlen(err) < 80 && strspn(err, "abcdefghijklmnopqrstuvwxyz0123456789-_.") == strlen(err);
    bool unavailable = !strcmp(err, "network.wifi_profile") || !strcmp(err, "network.wifi_associate");
    event("catalog", unavailable ? "BLOCKED" : "FAIL", fixed ? err : "catalog-failed");
    returnToOwner();
  }
  if (stressNetwork) {
    const char *reason = ribbitNetworkReconnects(url.c_str(), pem.c_str(), [](unsigned cycle) {
      switch (cycle) {
        case 0: measurements("first-join"); break;
        case 12: measurements("first-get"); break;
        case 11: measurements("stress-failure"); break;
        case 1: measurements("reconnect-1"); break;
        case 10: measurements("reconnect-10"); break;
      }
    });
    if (reason) {
      reportConnectRetries();
      event("reconnect-10", "FAIL", reason);
      returnToOwner();
    }
    event("reconnect-cycles", "OBSERVED", "10");
  }
  reportConnectRetries();
  if (!wifi.verifiedLanJoins()) bootFailure("catalog-route");
  char joins[16];
  snprintf(joins, sizeof(joins), "%u", wifi.verifiedLanJoins());
  event("catalog-lan-only-joins", "OBSERVED", joins);
  measurements("catalog-resources");
  event("catalog", "PASS");
  if (name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
    bootFailure("download-open");
  auto filename = path(("books/" + name).c_str());
  const auto cardDigest = Opds::fileDigest(filename);
  if (!EditionState::validDigest(digest) || cardDigest!=digest) bootFailure("download-sha256");
  event("download-sha256", "OBSERVED", cardDigest.c_str());
  if (!booksDirController.openShelfBook(name.c_str())) bootFailure("download-open");
  appController.finishTransitions();
  if (appController.current() != AppController::Ctrl::BOOK || filename != bookController.currentFilename())
    bootFailure("download-open");
  event("download-open", "PASS");
  appController.setController(AppController::Ctrl::DIR);
  appController.finishTransitions();
  pageLocs.stopControlTask();

  if (!startWebServerHeadless(WebServerMode::STA)) bootFailure("upload-start");
  if (!wifi.fixtureLanOnly()) {
    stopWebServer();
    bootFailure("upload-route");
  }
  event("upload-lan-only", "OBSERVED", "1");
  auto ip = wifi.getIpAddress();
  int32_t httpPort = 80;
  config.get(Config::Ident::PORT, &httpPort);
  char endpoint[56];
  snprintf(endpoint,sizeof(endpoint),IPSTR ":%ld,%s",IP2STR(&ip),long(httpPort),UploadSession::displayCode().c_str());
  event("upload", "READY", endpoint);
  std::string ack;
  const std::string prefix="UPLOADED "+std::string(runId)+" ";
  bool ok=line(ack,110,110000) && ack.starts_with(prefix) && EditionState::validDigest(ack.substr(prefix.size()));
  stopWebServer();
  if (!ok) bootFailure("upload");
  // Independently read the published third edition from the card and open it offline.
  bool indexed=false;
  for (int i=0;i<booksDir.getBookCount();++i) {
    auto row=booksDir.getBookData(i); if (!row) continue;
    auto file=std::string(ReaderPaths::books())+"/"+row->filename;
    if (Opds::fileDigest(file)!=ack.substr(prefix.size())) continue;
    if (!booksDirController.openShelfBook(row->filename)) break;
    appController.finishTransitions();
    indexed=radioOff() && appController.current()==AppController::Ctrl::BOOK &&
            file==bookController.currentFilename() && waitPages();
    break;
  }
  if (!indexed) bootFailure("upload-offline-open");
  event("upload","PASS");
  tap(379,512);
  tap(100,886);
  if (!booksDirController.showingShelf() || appController.current()!=AppController::Ctrl::DIR)
    bootFailure("upload-return-library");
  pageLocs.stopControlTask();
  if (!startWebServerHeadless(WebServerMode::AP)) bootFailure("temporary-ap-start");
  wifi_config_t ap{};
  if (esp_wifi_get_config(WIFI_IF_AP,&ap)!=ESP_OK || ap.ap.authmode!=WIFI_AUTH_WPA2_PSK ||
      ap.ap.ssid_len<8 || strnlen(reinterpret_cast<char *>(ap.ap.password),sizeof(ap.ap.password))<12 ||
      !UploadSession::status().active || !UploadSession::advanceFixtureTime(901)) bootFailure("temporary-ap-policy");
  memset(&ap,0,sizeof(ap));
  auto deadline=esp_timer_get_time()+6000000;
  while (!radioOff() && esp_timer_get_time()<deadline) vTaskDelay(pdMS_TO_TICKS(40));
  if (!radioOff() || UploadSession::status().active) bootFailure("temporary-ap-expiry");
  stopWebServer();
  event("temporary-ap-expiry","PASS");
  saveDownloadedPassage(name, digest, "download.rr");
}

void downloaded() {
  if (mode == Mode::NativeResume) {
    if (!radioOff() || NativeTunnel::active()) bootFailure("native-cold-reset");
    // Only the USB observer sees EN and the ROM before this app starts.
    char cause[12];
    snprintf(cause, sizeof(cause), "%d", int(esp_reset_reason()));
    event("native-reset-cause", "OBSERVED", cause);
  }
  FILE *f = fopen(path(mode == Mode::NativeResume ? "native.rr" : "download.rr").c_str(), "rb");
  if (!f) bootFailure("download-resume");
  char marker[194]{}; // Up to 128 basename bytes, newline, 64 hex digits, terminator.
  const size_t n=fread(marker,1,sizeof(marker),f);
  const bool ok=!ferror(f) && n<sizeof(marker);
  fclose(f);
  if (!ok) bootFailure("download-resume-marker");
  const std::string registered(marker,n);
  const auto split=registered.find('\n');
  if (!split || split==std::string::npos || split>128) bootFailure("download-resume-marker");
  const auto name=registered.substr(0,split), expected=registered.substr(split+1);
  if (name=="." || name==".." || name.find_first_of("/\\")!=name.npos || name.find('\0')!=name.npos ||
      !EditionState::validDigest(expected)) bootFailure("download-resume-marker");
  if (!radioOff()) bootFailure("download-resume-radio");
  if (appController.current() != AppController::Ctrl::BOOK) bootFailure("download-resume-controller");
  if (path(("books/" + name).c_str()) != bookController.currentFilename())
    bootFailure("download-resume-edition");
  if (!waitPages()) bootFailure("download-resume-layout");
  const auto cardDigest = Opds::fileDigest(bookController.currentFilename());
  if (cardDigest!=expected) bootFailure("download-resume-sha256");
  event("download-resume-sha256", "OBSERVED", cardDigest.c_str());
  if (mode == Mode::NativeResume) {
    const auto anchor = bookController.logicalAnchor();
    const auto pixels = screen.pageFingerprint();
    reachShelf();
    if (!enterSearch("test") || !booksDirController.showingResults() || booksDirController.resultCount() != 1)
      bootFailure("native-shelf-search");
    tap(Screen::getWidth()/2,336);
    if (!booksDirController.showingDetails()) bootFailure("native-shelf-detail");
    tap(112,660);
    if (!radioOff() || NativeTunnel::active() || appController.current() != AppController::Ctrl::BOOK ||
        path(("books/" + name).c_str()) != bookController.currentFilename() || !waitPages() ||
        !(bookController.logicalAnchor() == anchor) || screen.pageFingerprint() != pixels)
      bootFailure("native-shelf-passage");
    event("native-shelf-reopen", "PASS", "same-passage-radio-off");
  }
  emitDownloadedPage("download-resume","download-restored",expected);
  returnToOwner();
}

#include "../../test/ribbit_native_probe.hpp"

void receivePublisher() {
  constexpr unsigned maximum = 64 * 1024;
  const auto temp = path("publisher.part"), target = path("books/rr-publisher.epub");
  struct stat existing;
  if (!ownsDirectory() || stat(target.c_str(),&existing)==0 || errno!=ENOENT)
    bootFailure("publisher-owned-path");
  event("publisher-intake","READY");
  std::string header;
  unsigned length = 0;
  char expected[65]{}, extra;
  if (!line(header,82,10000) || sscanf(header.c_str(),"EPUB %u %64[0-9a-f]%c",&length,expected,&extra)!=2 ||
      !length || length>maximum || !EditionState::validDigest(expected)) bootFailure("publisher-size");
  const int fd = open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);
  if (fd<0) bootFailure("publisher-create");
  std::array<uint8_t,1024> buffer{};
  unsigned offset = 0;
  while (offset<length) {
    char count[16];
    snprintf(count,sizeof(count),"%u",offset);
    event("publisher-chunk","READY",count);
    const unsigned want = std::min<unsigned>(buffer.size(),length-offset);
    const int received = uart_read_bytes(port,buffer.data(),want,pdMS_TO_TICKS(8000));
    if (received!=static_cast<int>(want) || write(fd,buffer.data(),want)!=static_cast<ssize_t>(want)) break;
    offset+=want;
  }
  const bool synced = offset==length && fsync(fd)==0;
  if (close(fd)!=0 || !synced) bootFailure("publisher-transfer");
  const auto digest = Opds::fileDigest(temp);
  if (digest!=expected || rename(temp.c_str(),target.c_str())!=0) bootFailure("publisher-card");
  event("publisher-card","PASS",digest.c_str());
}

void qualifyPublisher() {
  const bool resumed = mode==Mode::FontResume;
  if (!radioOff()) bootFailure("publisher-radio");
  if (!resumed) {
    reachShelf();
    if (!enterSearch("typeproof") || !booksDirController.showingResults() || booksDirController.resultCount()!=1)
      bootFailure("publisher-search");
    tap(Screen::getWidth()/2,336);
    if (!booksDirController.showingDetails()) bootFailure("publisher-detail");
    tap(112,660);
  }
  if (appController.current()!=AppController::Ctrl::BOOK ||
      path("books/rr-publisher.epub")!=bookController.currentFilename() || !waitPages())
    bootFailure(resumed ? "publisher-resume-edition" : "publisher-read");
  pageLocs.stopControlTask();
  auto *book = bookController.activeBook();
  const auto digest = Opds::fileDigest(bookController.currentFilename());
  if (!book || !EditionState::validDigest(digest) || digest!=book->getEditionDigest())
    bootFailure("publisher-edition");
  event("publisher-edition","PASS",digest.c_str());
  if (book->getBookFormatParams()->useFontsInBook!=1 || book->getUniqueIdentifier()!="urn:ribbit:publisher-typeproof" ||
      book->getFileObfuscation("OPS/type.otf")!=EPub::ObfuscationType::IDPF) bootFailure("publisher-idpf");
  // Require the face already registered by the rendered chapter's CSS.
  auto &fonts = book->getFonts();
  const auto index = fonts.getFontIndex("RRPublisher",FaceStyle::NORMAL);
  if (index<0 || !fonts.getFont(index)->isReady()) bootFailure("publisher-face");
  auto *glyph = fonts.getFont(index)->getGlyph(U'R',12);
  if (!glyph || !glyph->index || !glyph->dim.width || !glyph->dim.height) bootFailure("publisher-glyph");
  uint32_t size = 0;
  auto raw = book->retrieveFile("type.otf",size);
  if (!raw || size<=1040 || size>65536) bootFailure("publisher-font-size");
  book->decrypt(raw.get(),size,EPub::ObfuscationType::IDPF);
  const auto face = Opds::digestText({reinterpret_cast<const char *>(raw.get()),size});
  raw.reset();
  event("publisher-decoded","PASS",face.c_str());
  if (!resumed) {
    if (!(bookController.logicalAnchor()==PageId{0,0})) bootFailure("publisher-opening");
    tap(Screen::getWidth()-32,Screen::getHeight()/2);
  }
  if (!(bookController.logicalAnchor()==PageId{1,0}) || !screen.pageFingerprint() ||
      !bookController.checkpoint() || !radioOff()) bootFailure("publisher-passage");
  emitPage(resumed ? "publisher-resume" : "publisher-save",bookController.logicalAnchor(),screen.pageFingerprint());
  returnToOwner();
}

void capacity() {
  // Leave room for 201 cluster-rounded books/sidecars, cover DB and its compaction copy.
  if (Catalog::storage().available() < 64u * 1024 * 1024) {
    event("capacity-space", "BLOCKED", "fixture-reserve");
    returnToOwner();
  }
  if (!radioOff() || !writeNew("capacity.rr", runId, 24)) bootFailure("capacity-start");
  reachShelf();
  pageLocs.stopControlTask();
  enterSearch("zz");
  if (!booksDirController.showingResults() || booksDirController.resultCount()) bootFailure("zero-matches");
  tap(78, 72);
  enterSearch("");
  if (booksDirController.showingResults() || appController.current() != AppController::Ctrl::DIR)
    bootFailure("empty-query");
  event("empty-and-zero-matches", "OBSERVED", "0");
  // Distinct legal ZIP comments give these equal-title files distinct edition digests.
  std::vector<uint8_t> edition(fixtureA,fixtureAEnd);
  const size_t zipSize=edition.size();
  if (zipSize<22 || memcmp(edition.data()+zipSize-22,"PK\x05\x06",4) ||
      edition[zipSize-2] || edition.back()) bootFailure("capacity-fixture-zip");
  edition[zipSize-2]=2;
  edition.resize(zipSize+2);
  for (unsigned count = 3; count <= 201; ++count) {
    edition[zipSize]=uint8_t(count);
    edition[zipSize+1]=uint8_t(count>>8);
    char filename[64];
    snprintf(filename, sizeof(filename), "books/rr-size-%03u.epub", count);
    if (!writeNew(filename, edition.data(),edition.size())) bootFailure("capacity-write");
    if (count < 199) continue;
    const auto start = esp_timer_get_time();
    int16_t idx = -1;
    if (!booksDir.refresh(nullptr, idx) || booksDir.getBookCount() != int(count)) bootFailure("capacity-count");
    char step[20], observed[80];
    snprintf(step, sizeof(step), "shelf-%u", count);
    snprintf(observed, sizeof(observed), "%u,%lld", count, (esp_timer_get_time() - start)/1000);
    event(step, "PASS", observed);
    if (count == 200) {
      int64_t submitLatencyMs = 0;
      const auto interaction = esp_timer_get_time();
      enterSearch("pOnD", &submitLatencyMs);
      if (!booksDirController.showingResults() || booksDirController.resultCount() != count)
        bootFailure("capacity-search");
      snprintf(observed, sizeof(observed), "%u,%lld,%lld", count, submitLatencyMs,
               (esp_timer_get_time() - interaction) / 1000);
      event("search-200", "PASS", observed);
      tap(78, 72);
    }
  }
  if (const char *err = runFixtureHistoryTest(waitPages)) {
    event("recent-11", "FAIL", err);
    returnToOwner();
  }
  event("recent-11", "PASS");
  if (!cleanupCapacity()) bootFailure("capacity-cleanup");
  event("capacity-cleanup", "PASS");
  returnToOwner();
}

void qualifyStorage() {
  reachShelf();
  if (!ownsDirectory() || !radioOff() || !writeNew("books/rr-z-qualification.epub",fixtureA,fixtureAEnd-fixtureA))
    bootFailure("storage-fixture");
  int16_t ordinal=-1;
  if (!booksDir.refresh(nullptr,ordinal)) bootFailure("storage-index");
  tap(475,977);
  if (appController.current()!=AppController::Ctrl::SYSTEM) bootFailure("storage-navigation");
  const auto initial=CardStorage::inspect();
  if (!initial.mounted || !initial.complete || initial.books.size()!=3 ||
      initial.books.back().name!="rr-z-qualification.epub" || !initial.total || initial.free>initial.total)
    bootFailure("storage-snapshot");
  tap(355,512);tap(100,378);tap(560,960);tap(150,960);
  if (access(path("books/rr-z-qualification.epub").c_str(),F_OK)) bootFailure("storage-cancel");
  tap(560,960);tap(560,960);
  if (access(path("books/rr-z-qualification.epub").c_str(),F_OK)==0 || errno!=ENOENT ||
      booksDir.getBookCount()!=2) bootFailure("storage-remove");
  tap(155,961);tap(49,79);tap(370,692);tap(564,962);
  if (booksDir.getBookCount()!=2 || !booksDir.isAvailable()) bootFailure("storage-rescan");
  tap(66,79);tap(67,972);
  if (appController.current()!=AppController::Ctrl::DIR || !radioOff()) bootFailure("storage-return");
  auto captured=CardStorage::inspect();
  if (!captured.complete || captured.books.size()!=2 || initial.booksBytes-captured.booksBytes!=uint64_t(fixtureAEnd-fixtureA))
    bootFailure("storage-accounting");
  event("storage-ui","PASS");
  auto at = [](int x,int y) { tap(ReaderShell::x(x),ReaderShell::y(y)); };
  at(663,975);at(605,316);
  if (appController.current()!=AppController::Ctrl::SETTINGS) bootFailure("display-navigation");
  at(548,432);
  if (Screen::getWidth()!=1024 || Screen::getHeight()!=758) bootFailure("landscape-layout");
  // Refuse one allocation on this disposable fixture. The previous canvas and
  // durable setting must still be usable, and the same control must allow retry.
  int8_t stored = -1;
  screen.refuseNextFixtureModeAllocation();
  at(542,640);
  if (!config.get(Config::Ident::PIXEL_RESOLUTION, &stored) || stored!=int8_t(Screen::PixelResolution::ONE_BIT) ||
      screen.getPixelResolution()!=Screen::PixelResolution::ONE_BIT || !screen.lastUpdateSucceeded())
    bootFailure("display-mode-allocation");
  for (unsigned cycle=0; cycle<2; ++cycle) {
    for (bool gray : {true,false}) {
      const auto before = screen.completedFullUpdates();
      const auto wanted = gray ? Screen::PixelResolution::THREE_BITS : Screen::PixelResolution::ONE_BIT;
      at(gray ? 542 : 172,640);
      const auto waves = screen.completedFullUpdates() - before;
      const bool read = config.get(Config::Ident::PIXEL_RESOLUTION, &stored);
      if (!read || stored!=int8_t(wanted) || screen.getPixelResolution()!=wanted || !waves || !screen.lastUpdateSucceeded()) {
        char evidence[48];
        snprintf(evidence,sizeof(evidence),"%u,%d,%d,%d,%u,%u",cycle+1,int(wanted),int(stored),
                 int(screen.getPixelResolution()),unsigned(waves),unsigned(screen.lastUpdateSucceeded()));
        event("display-mode-cycle","FAIL",evidence);returnToOwner();
      }
    }
  }
  event("display-mode-cycles","PASS","1,4");
  at(170,430);
  if (screen.getPixelResolution()!=Screen::PixelResolution::ONE_BIT || Screen::getWidth()!=758 || Screen::getHeight()!=1024)
    bootFailure("portrait-layout");
  at(688,968);
  const auto full = screen.completedFullUpdates();
  at(385,375);
  if (screen.completedFullUpdates()<=full) bootFailure("display-manual-clean");
  event("display-ui","PASS");
  returnToOwner();
}
void qualifyIdleTimers() {
  if (!ownsDirectory() || !radioOff()) bootFailure("idle-profile");
  const bool afterDeepSleep = mode == Mode::IdleWake;
  if (afterDeepSleep) {
    int8_t previous = -1;
    if (esp_reset_reason() != ESP_RST_DEEPSLEEP ||
        esp_sleep_get_wakeup_causes() != BIT(ESP_SLEEP_WAKEUP_TIMER) ||
        !matchesRun("idle.rr") || !config.get(Config::Ident::TIMEOUT,&previous) || previous != 10)
      bootFailure("idle-auto-wake");
    event("idle-auto-wake","PASS","timer,radio-off");
  }
  reachShelf();
  devicePages.open(DevicePages::View::Power);
  appController.finishTransitions();
  if (!devicePages.powerPage()) bootFailure("idle-power-page");
  tap(afterDeepSleep ? 660 : 233,350);
  int8_t minutes = -1;
  if (!config.get(Config::Ident::TIMEOUT,&minutes) || minutes != (afterDeepSleep ? 0 : 10))
    bootFailure(afterDeepSleep ? "idle-never-setting" : "idle-10-setting");
  if (afterDeepSleep && (uart_set_wakeup_threshold(port,3)!=ESP_OK || esp_sleep_enable_uart_wakeup(port)!=ESP_OK))
    bootFailure("idle-usb-wake-arm");
  // Return to AppController::start. Only the production inactivity dispatcher starts sleep.
  idleSelectedUs = esp_timer_get_time();
  idlePhase = IdlePhase::AwaitingLight;
}
void controlsAndSleep() {
  if (!radioOff() || !fixtureBookOpen() || !waitPages()) bootFailure("controls-book");
  EventMgr::SensorProbe sensor{};
  const bool sensorReady = eventMgr.probeFixtureSensor(sensor);
  char sample[64];
  snprintf(sample, sizeof(sample), "%lu,%lu,%lu", (unsigned long)sensor.checkedAxes,
           (unsigned long)sensor.irqAxes, (unsigned long)sensor.stackFree);
  event("touch-sensor-check", "OBSERVED", sample);
  if (!sensorReady || sensor.checkedAxes != 3 || !sensor.stackFree) bootFailure("touch-sensor-axes");
  if (!eventMgr.verifyFixtureGestures()) bootFailure("touch-gesture-vectors");
  const auto workerStack = eventMgr.touchTaskStackMargin();
  if (!workerStack) bootFailure("touch-worker-stack");
  snprintf(sample, sizeof(sample), "%lu", (unsigned long)workerStack);
  event("touch-gesture-vectors", "PASS", sample);
  const int w = Screen::getWidth(), h = Screen::getHeight();
  const auto light = backLit.requestedLevel();
  appController.inputEvent({EventMgr::EventKind::PINCH_ENLARGE, 0, 0, 8});
  const auto afterEnlarge = backLit.requestedLevel();
  appController.inputEvent({EventMgr::EventKind::PINCH_REDUCE, 0, 0, 8});
  const auto afterReduce = backLit.requestedLevel();
  if (light != 20 || afterEnlarge != light || afterReduce != light) bootFailure("frontlight-off-slider-pinch");
  snprintf(sample, sizeof(sample), "%u,%u,%u", unsigned(light), unsigned(afterEnlarge), unsigned(afterReduce));
  event("frontlight-off-slider-pinch", "PASS", sample);
  if (bookController.currentFontSize() != 12) bootFailure("text-baseline");
  const auto before = screen.pageFingerprint();
  tap(w / 2, h / 2);
  vTaskDelay(pdMS_TO_TICKS(4250));
  readerOverlay.expire();
  if (readerOverlay.visible() || screen.pageFingerprint()!=before) bootFailure("toolbar-auto-hide");
  tap(379,512);tap(658,886);
  if (!readerOverlay.lightVisible()) bootFailure("frontlight-slider");
  appController.inputEvent({EventMgr::EventKind::SLIDER_DOWN,505,730,0});
  appController.inputEvent({EventMgr::EventKind::SLIDER_MOVE,523,730,0});
  vTaskDelay(pdMS_TO_TICKS(4250));
  readerOverlay.expire();
  if (!readerOverlay.lightVisible()) bootFailure("frontlight-held-timeout");
  appController.inputEvent({EventMgr::EventKind::SLIDER_UP,523,730,0});
  if (backLit.requestedLevel()!=24) bootFailure("frontlight-slider-brighter");
  tap(505,730);
  if (backLit.requestedLevel()!=20) bootFailure("frontlight-slider-dimmer");
  event("frontlight-slider","PASS","20,24,20");
  tap(379,512);
  tap(379,512);
  tap(519,886);
  tap(143,206);
  tap(642,475);
  tap(556,962);
  if (!fixtureBookOpen() || !waitPages() || bookController.currentFontSize() != 15)
    bootFailure("text-size");
  auto anchor=bookController.logicalAnchor();
  tap(379,512);tap(239,886);tap(550,187);tap(350,830);tap(135,955);
  auto bookmarks=bookController.bookmarks();
  if (std::find(bookmarks.begin(),bookmarks.end(),anchor)==bookmarks.end() ||
      !(bookController.logicalAnchor()==anchor)) bootFailure("bookmark-save");
  const auto hash = screen.pageFingerprint();
  if (!hash || hash == before) bootFailure("text-render");
  event("text-size", "PASS", "12,15");
  if (const char *err = catalogController.settingsProbe(true)) bootFailure(err);
  event("settings-ui-save", "PASS");
  if (!waitPages() || !fixtureBookOpen() || hash != screen.pageFingerprint()) bootFailure("settings-book-return");
  if (eventMgr.stayingOn()) bootFailure("sleep-pending-work");
  if (!catalogController.demoSleepProbe(true)) bootFailure("demo-sleep-save");
  if (esp_sleep_enable_timer_wakeup(2500000) != ESP_OK) bootFailure("sleep-timer");
  emitPage("sleep-enter", bookController.getCurrentPageId(), hash);
  gotoDeepSleep(0);
  bootFailure("sleep-returned");
}

void verifyWake() {
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_TIMER ||
      esp_reset_reason() != ESP_RST_DEEPSLEEP) bootFailure("sleep-wake-cause");
  if (!radioOff() || !fixtureBookOpen() || !waitPages() || bookController.currentFontSize() != 15)
    bootFailure("sleep-wake-book");
  auto bookmarks=bookController.bookmarks();
  if (std::find(bookmarks.begin(),bookmarks.end(),bookController.logicalAnchor())==bookmarks.end())
    bootFailure("bookmark-wake");
  if (!catalogController.demoSleepProbe(false)) bootFailure("demo-sleep-restore");
  event("demo-sleep-restore", "OBSERVED", "1");
  if (const char *err = catalogController.settingsProbe(false)) bootFailure(err);
  event("settings-ui-restore", "PASS");
  event("sleep-wake-cause", "PASS", "timer");
  emitPage("sleep-wake-page", bookController.getCurrentPageId(), screen.pageFingerprint());
  returnToOwner();
}

// This stage uses the normal application loop after start() has initialized the
// UI. Only the producer task touches the sensor seam. Scene reads, render checks
// and fixture cleanup stay on the UI task at boundaries between dispatches.
struct FixtureTouch {
  uint16_t x, y;
  unsigned delayMs;
  bool afterWake;
  uint32_t priorWakes;
};
QueueHandle_t stimulusQueue = nullptr;
std::atomic<bool> stimulusFailed{false};
void produceTouches(void *) {
  FixtureTouch touch{};
  while (xQueueReceive(stimulusQueue, &touch, portMAX_DELAY) == pdTRUE) {
    if (touch.afterWake) {
      const auto until = esp_timer_get_time() + 45000000;
      while (eventMgr.fixtureStats().lightWakes == touch.priorWakes && esp_timer_get_time() < until)
        vTaskDelay(pdMS_TO_TICKS(40));
    } else {
      vTaskDelay(pdMS_TO_TICKS(touch.delayMs));
    }
    if ((touch.afterWake && eventMgr.fixtureStats().lightWakes == touch.priorWakes) ||
        !eventMgr.injectFixtureTap(touch.x, touch.y)) {
      stimulusFailed.store(true);
      eventMgr.wakeFixtureDispatcher();
      break;
    }
  }
  vTaskDelete(nullptr);
}

void exerciseTouchLoop() {
  enum Stage { BOOK, PREVIOUS, FORWARD, MENU, CALLER, SHELF, FIND, LETTER, RESULTS, DETAILS, REOPEN };
  static unsigned stage = BOOK;
  static uint32_t lastRaw{}, lastTaps{}, lastFull{}, lastPartial{}, lastFrame{};
  static uint32_t startPartial{}, startRaw{}, startTaps{}, startSleeps{}, startWakes{};
  static uint8_t *menuSnapshot = nullptr;
  static unsigned minIdleMs{};
  static int64_t scheduledAt{};
  static const char *const steps[] = {"touch-book", "touch-previous", "touch-forward", "touch-menu",
      "touch-caller", "touch-shelf", "touch-find", "touch-letter", "touch-results", "touch-details", "touch-reopen"};
  const int w = Screen::getWidth(), h = Screen::getHeight();
  if (stage == BOOK || stage == REOPEN) {
    if (!fixtureBookOpen()) bootFailure(stage == BOOK ? "touch-resume-edition" : "touch-reopen-edition");
    if (!waitPages()) bootFailure("touch-layout-ready");
  }
  const auto counters = eventMgr.fixtureStats();
  const auto full = screen.completedFullUpdates(), partial = screen.completedPartialUpdates();
  const auto framebuffer = screen.pageFingerprint();
  const auto elapsed = stage == BOOK ? 0 : (esp_timer_get_time() - scheduledAt) / 1000;
  if (stimulusFailed.load()) bootFailure("touch-sensor-producer");
  if (stage == BOOK) {
    if (!fixtureProfile() || !ownsDirectory() || !radioOff()) bootFailure("touch-profile");
    startPartial = partial;
    startRaw = counters.rawPackets;
    startTaps = counters.taps;
    startSleeps = counters.lightSleeps;
    startWakes = counters.lightWakes;
    stimulusQueue = xQueueCreate(1, sizeof(FixtureTouch));
    if (!stimulusQueue || xTaskCreate(produceTouches, "FixtureTouch", 4096, nullptr, 3, nullptr) != pdPASS)
      bootFailure("touch-task");
  } else {
    if (counters.rawPackets - lastRaw < 2 || counters.taps - lastTaps != 1) bootFailure("touch-queue-path");
    if (elapsed + 20 < minIdleMs) bootFailure("touch-idle-gap");
    if (framebuffer == lastFrame || (full == lastFull && partial == lastPartial)) bootFailure("touch-refresh");
  }
  const auto page = bookController.getCurrentPageId();
  const bool book = fixtureBookOpen();
  const bool directory = appController.current() == AppController::Ctrl::DIR;
  bool scene = false;
  FixtureTouch next{};
  const char *image = nullptr;
  switch (stage) {
    case BOOK:
      scene = book && page == PageId{1, 0}; image = "book";
      next = {32, uint16_t(h / 2), 8000, false, 0}; break;
    case PREVIOUS:
      scene = book && page == PageId{0, 0};
      next = {uint16_t(w - 32), uint16_t(h / 2), 0, true, counters.lightWakes}; break;
    case FORWARD:
      scene = book && page == PageId{1, 0} && counters.lightSleeps > startSleeps && counters.lightWakes > startWakes;
      next = {uint16_t(w / 2), uint16_t(h / 2), 7500, false, 0}; break;
    case MENU:
      scene = appController.current() == AppController::Ctrl::BOOK && readerOverlay.toolbarVisible(); image = "book-menu";
      next = {100, 886, 250, false, 0}; break;
    case CALLER:
      scene = directory && booksDirController.showingResults() && booksDirController.resultCount() == 1;
      next = {650, 181, 250, false, 0}; break;
    case SHELF:
      scene = directory && booksDirController.showingShelf(); image = "shelf";
      next = {uint16_t(w / 2), 164, 7500, false, 0}; break;
    case FIND:
      scene = directory && booksDirController.showingKeyboard(); image = "find";
      // Last key on zxcvbnm. Only the author of rr-b.epub contains 'm'.
      next = {583, 789, 250, false, 0}; break;
    case LETTER:
      scene = directory && booksDirController.showingKeyboard() && partial > lastPartial;
      next = {691, 873, 7500, false, 0}; break;
    case RESULTS:
      scene = directory && booksDirController.showingResults() && booksDirController.resultCount() == 1; image = "results";
      next = {uint16_t(w / 2), 336, 250, false, 0}; break;
    case DETAILS:
      scene = directory && booksDirController.showingDetails();
      next = {112, 660, 250, false, 0}; break;
    case REOPEN:
      scene = book && page == PageId{1, 0}; break;
  }
  if (!scene) bootFailure(steps[stage]);
  char sample[100];
  snprintf(sample, sizeof(sample), "%lld,%lu,%lu,%lu,%lu,%lu,%lu", static_cast<long long>(elapsed),
      (unsigned long)counters.rawPackets, (unsigned long)counters.taps, (unsigned long)counters.lightSleeps,
      (unsigned long)counters.lightWakes, (unsigned long)full, (unsigned long)partial);
  event(steps[stage], "PASS", sample);
  if (stage == MENU) {
    // The UART transfer takes longer than the real toolbar timeout on this board.
    // Save the transient pixels now and send them once Back has actually dispatched.
    const size_t size = w * (h / 8);
    const auto *pixels = screen.fixturePortraitPixels();
    menuSnapshot = static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pixels || !menuSnapshot) bootFailure("touch-frame-buffer");
    memcpy(menuSnapshot, pixels, size);
  } else if (stage == CALLER) {
    ReaderTrace::captureFixtureScreen("book-menu", menuSnapshot);
    heap_caps_free(menuSnapshot);
    menuSnapshot = nullptr;
  } else if (image) ReaderTrace::captureFixtureScreen(image);
  if (stage == REOPEN) {
    if (partial == startPartial || counters.rawPackets - startRaw < 20 || counters.taps - startTaps != 10)
      bootFailure("touch-liveness");
    booksDirController.saveLastBook(page, true);
    event("touch-complete", "PASS");
    returnToOwner();
  }
  lastFrame = framebuffer; lastFull = full; lastPartial = partial;
  lastRaw = counters.rawPackets; lastTaps = counters.taps;
  minIdleMs = next.afterWake ? 15500 : next.delayMs;
  if (next.afterWake && !eventMgr.armFixtureLightWake(2500)) bootFailure("touch-light-wake-arm");
  scheduledAt = esp_timer_get_time();
  ++stage;
  if (xQueueSend(stimulusQueue, &next, 0) != pdTRUE) bootFailure("touch-producer-queue");
}

#include "../../test/ribbit_feedback_probe.hpp"

bool ownerHasLast = false;
uint32_t ownerId = 0;
NVSMgr::NVSData ownerLast{};
}

void catalogStage(const char *phase) {
  if (mode != Mode::Network) return;
  // Only compile-time phase labels may appear on USB. Emit each once per fixture boot.
  static constexpr const char *labels[] = {"params-accepted","shelf-ready","profile-validated",
      "online-home","feed-selected","wifi-start","wifi-ready","tls-start","root-feed",
      "collection-feed","publication"};
  static std::atomic<unsigned> seen{0};
  for (unsigned index=0; index<std::size(labels); ++index) {
    if (strcmp(phase,labels[index])) continue;
    auto mask=1u<<index;
    if (!(seen.fetch_or(mask)&mask)) event("catalog-stage","OBSERVED",labels[index]);
    return;
  }
}

void onlineUx(const char *kind, const char *label) {
  if (!observingOnline.load() || !kind || !label) return;
  // Only compile-time UI roles and phases may cross USB. The selected book,
  // server, challenge, addresses and all display text are intentionally absent.
  constexpr std::string_view kinds[] = {"tap", "view", "work", "paint", "auto"};
  constexpr std::string_view labels[] = {"online", "library", "book", "edition", "page", "back", "download",
      "options", "catalog-sections", "cancel", "retry", "libraries", "shelf", "editions", "details", "saved",
      "sections", "empty", "error", "prepare", "connect", "resolve", "tls", "transfer", "check", "index", "catalog-libraries", "sole-folder",
      "sole-edition", "approval", "close"};
  if (std::find(std::begin(kinds), std::end(kinds), kind) != std::end(kinds) &&
      std::find(std::begin(labels), std::end(labels), label) != std::end(labels))
    onlineMarker(kind, label);
}

void onlineBenchWork(bool begin) {
  if (mode != Mode::Network && mode != Mode::Native) return;
  observingOnline = !begin;
  onlineMarker(begin ? "pause" : "resume", "checks");
}

const char *nativeFixtureAuthKey() {
  return mode == Mode::Native && !fixtureAuthKey.empty() ? fixtureAuthKey.c_str() : nullptr;
}
bool nativeRouteProbe() {
  return mode == Mode::Native && (probeRoute != ProbeRoute::None || deferNodeRevocation || standaloneNodeRevocation);
}
void nativeFixtureLogin(const char *url) {
  if (mode != Mode::Native || !privateLoginDisplay || !url) return;
  constexpr std::string_view prefix = "https://login.tailscale.com/a/";
  std::string_view challenge(url);
  if (!challenge.starts_with(prefix) || challenge.size() > 320 ||
      challenge.size() == prefix.size() ||
      challenge.substr(prefix.size()).find_first_not_of(
          "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") != challenge.npos) return;
  char length[12];
  snprintf(length, sizeof(length), "%u", unsigned(challenge.size()));
  event("native-login", "READY", length);
  std::string ack;
  if (!line(ack, 40, 5000) || ack != "PRIVATE " + std::string(runId)) return;
  // Atomic UART frame sent only to the participating USB receiver. The public
  // event and default/passive log streams contain no challenge.
  std::string frame = "RRPRIVATE " + std::string(runId) + " " + url + "\n";
  uart_write_bytes(port, frame.data(), frame.size());
  std::fill(frame.begin(), frame.end(), '\0');
}
void nativeResourceSample(const char *stage) {
  if (mode != Mode::Native) return;
  if (!strcmp(stage, "station")) measurements("native-station");
  if (!strcmp(stage, "map")) {
    measurements("native-map");
    const auto mapped = NativeTunnel::snapshot();
    char stack[16];
    snprintf(stack, sizeof(stack), "%lu", static_cast<unsigned long>(mapped.minTaskStack));
    event("native-map-stack", "OBSERVED", stack);
    if (mapped.active && mapped.policyReady && strnlen(mapped.node, sizeof(mapped.node)) == 16)
      event("native-map-node", "OBSERVED", mapped.node);
  }
  if (!strcmp(stage, "http-ready")) measurements("native-http-ready");
  if (!strcmp(stage, "tcp-ready")) measurements("native-tcp-ready");
  if (!strcmp(stage, "tls-start")) measurements("native-tls-start");
  if (!strcmp(stage, "tls-rejected")) measurements("native-tls-rejected");
  if (!strcmp(stage, "tls")) measurements("native-tls");
  if (!strcmp(stage, "validate")) measurements("native-validate");
  if (!strcmp(stage, "index")) measurements("native-index");
}
void nativeFixtureBody(const std::function<bool()> &cancelled) {
  if (mode != Mode::Native) return;
  measurements("native-body");
  if (nativeFault == NativeFault::Cancel && eventMgr.injectFixtureTap(379, 961)) {
    // The foreground may still be painting the progress modal. Wait until the
    // real tap has set the worker's cancel flag, with an independent deadline.
    const auto deadline = esp_timer_get_time() + 6000000;
    while (!cancelled() && esp_timer_get_time() < deadline) vTaskDelay(pdMS_TO_TICKS(20));
  }
}
void nativeSleepPrepared() {
  if (mode != Mode::NativeSleep) return;
  if (NativeTunnel::active() || !radioOff()) bootFailure("native-sleep-radio");
  event("native-sleep-quiet", "PASS", "radio-and-tunnel-off");
}
size_t nativeFixtureReadSize(size_t delivered, size_t capacity) {
  if (mode == Mode::Native && nativeFault == NativeFault::Short)
    return delivered ? 0 : std::min(capacity, size_t(32));
  return capacity;
}

void selectBootProfile() {
  if (uart_driver_install(port, 8192, 0, 0, nullptr, 0) != ESP_OK) return;
  readerUart = true;
  // No persistent boot flags. A disconnected test cable always leads to normal reading.
  std::printf("\nRR-RESET %d\nRR1 WAIT\n",int(esp_reset_reason()));
  std::fflush(stdout);
  std::string request;
  if (line(request, 70, 750)) {
    char command[12]{}, extra;
    if (sscanf(request.c_str(), "RR1 %24[0-9a-f] %11[a-z] %c", runId, command, &extra) == 2 &&
        strlen(runId) == 24) {
      if (!strcmp(command, "owner")) mode = Mode::Owner;
      else if (!strcmp(command, "nativeapply")) { mode=Mode::Owner; verifyDemoBoard=true; applyNativeProfile=true; }
      else if (!strcmp(command, "ownerpanel")) {mode=Mode::OwnerPanel;verifyDemoBoard=true;}
      else if (!strcmp(command, "legacy")) { mode=Mode::Legacy; verifyDemoBoard=true; }
      else if (!strcmp(command, "demo")) mode = Mode::Demo;
      else if (!strcmp(command, "rearm")) { mode = Mode::Demo; verifyDemoBoard = true; }
      else if (!strcmp(command, "missing")) mode = Mode::Missing;
      else if (!strcmp(command, "start")) mode = Mode::Start;
      else if (!strcmp(command, "extstart")) { mode = Mode::Start; emptyShelfBoot = true; }
      else if (!strcmp(command, "resume")) mode = Mode::Resume;
      else if (!strcmp(command, "touchloop")) mode = Mode::TouchLoop;
      else if (!strcmp(command, "network")) mode = Mode::Network;
      else if (!strcmp(command, "netstress")) { mode = Mode::Network; stressNetwork = true; }
      else if (!strcmp(command, "native")) { mode = Mode::Native; verifyDemoBoard = true; }
      else if (!strcmp(command, "nativecore") || !strcmp(command, "nativenode")) {
        mode = Mode::Native;
        verifyDemoBoard = true;
        deferNodeRevocation = !strcmp(command, "nativecore");
        standaloneNodeRevocation = !deferNodeRevocation;
      }
      else if (!strcmp(command, "nativeauto") || !strcmp(command, "nativederp")) {
        mode = Mode::Native;
        verifyDemoBoard = true;
        probeRoute = !strcmp(command, "nativederp") ? ProbeRoute::RelayOnly : ProbeRoute::Automatic;
      }
      else if (!strcmp(command, "nativeprep")) { mode = Mode::NativePrep; verifyDemoBoard = true; }
      else if (!strcmp(command, "nativesleep")) { mode = Mode::NativeSleep; verifyDemoBoard = true; }
      else if (!strcmp(command, "nativewake")) mode = Mode::NativeWake;
      else if (!strcmp(command, "nativeres")) mode = Mode::NativeResume;
      else if (!strcmp(command, "keyshift")) mode = Mode::Keyboard;
      else if (!strcmp(command, "sleep")) mode = Mode::Sleep;
      else if (!strcmp(command, "wake")) mode = Mode::Wake;
      else if (!strcmp(command, "downloaded")) mode = Mode::Downloaded;
      else if (!strcmp(command, "publisher")) mode = Mode::Publisher;
      else if (!strcmp(command, "fontresume")) mode = Mode::FontResume;
      else if (!strcmp(command, "feedback")) mode=Mode::Feedback;
      else if (!strcmp(command, "resumeui")) mode=Mode::ResumeUI;
      else if (!strcmp(command, "storage")) mode=Mode::Storage;
      else if (!strcmp(command, "capacity")) mode = Mode::Capacity;
      else if (!strcmp(command, "idletimers")) mode = Mode::IdleTimers;
      else if (!strcmp(command, "idlewake")) mode = Mode::IdleWake;
      else if (!strcmp(command, "idlesample")) mode = Mode::IdleSample;
      else if (!strcmp(command, "cleanup")) mode = Mode::Cleanup;
    }
  }
  if (mode == Mode::Normal) { releaseSerial(); return; }
  if (mode != Mode::Owner && mode != Mode::OwnerPanel && mode != Mode::Demo && mode != Mode::Legacy) ReaderPaths::selectFixture(runId);
  char digest[65];
  const auto *descriptor = esp_app_get_description();
  for (size_t i = 0; i < 32; ++i)
    snprintf(digest + i * 2, 3, "%02x", descriptor->app_elf_sha256[i]);
  event("identity", "PASS", digest);
  std::string ack;
  std::string match = "MATCH " + std::string(runId) + " " + digest;
  if (verifyDemoBoard) {
    uint8_t mac[6]{};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) bootFailure("board-identity");
    char printed[19];
    snprintf(printed, sizeof(printed), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    match += " " + std::string(printed);
  }
  if (!line(ack, 130, 5000) || ack != match) bootFailure("identity");
}

bool fixtureProfile() { return ReaderPaths::fixtureProfile; }
bool resetFixturePositions() { return mode == Mode::Start || mode == Mode::Missing; }

void bootFailure(const char *step) {
  if (mode == Mode::Normal) return;
  event(step, "FAIL");
  returnToOwner();
}

void cardMounted() { mounted = true; }

// The USB host verifies each file against a pre-upgrade snapshot. The reader hashes
// its own mounted copy before binding an old filename to an edition. No titles or
// digests leave the board. A conflicting existing map is preserved.
bool importLegacyInventory() {
  event("legacy-inventory","READY");
  std::string count;
  if (!line(count,3,10000) || count.find_first_not_of("0123456789")!=count.npos) return false;
  int total=atoi(count.c_str()), matched=0;
  if (total<1 || total>200) return false;
  std::string manifest;
  for (int i=0;i<total;++i) {
    std::string sum,hex,name;
    if (!line(sum,64,10000) || !EditionState::validDigest(sum) || !line(hex,254,10000) || hex.size()%2) return false;
    for (size_t j=0;j<hex.size();j+=2) {
      int a=hexValue(hex[j]),b=hexValue(hex[j+1]); if (a<0 || b<0) return false;
      unsigned c=a*16+b;
      if (c<32 || c==127 || c=='/' || c=='\\') return false;
      name+=char(c);
    }
    if (name.size()<=5 || strcasecmp(name.c_str()+name.size()-5,".epub")) return false;
    if (Opds::fileDigest(std::string(ReaderPaths::books())+"/"+name)!=sum) continue;
    manifest+=sum+"\t"+name+"\n"; ++matched;
  }
  if (matched) {
    if (!EditionState::ensureDirectory(ReaderPaths::root())) return false;
    auto target=path("reader_state/legacy.map");
    FILE *existing=fopen(target.c_str(),"rb");
    if (existing) {
      std::vector<char> saved(manifest.size()+1);
      auto n=fread(saved.data(),1,saved.size(),existing);
      bool same=n==manifest.size() && !memcmp(saved.data(),manifest.data(),n) && !ferror(existing);
      fclose(existing);
      if (!same) return false;
    } else {
      if (errno!=ENOENT) return false;
      auto tmp=path("reader_state/legacy.pending");
      if (unlink(tmp.c_str()) && errno!=ENOENT) return false;
      if (!writeNew("reader_state/legacy.pending",manifest.data(),manifest.size()) || rename(tmp.c_str(),target.c_str())) return false;
    }
  }
  char n[24];snprintf(n,sizeof(n),"%d,%d",matched,total);
  event("legacy-bound","PASS",n);returnToOwner();
}
bool prepareStorage() {
  if (mode==Mode::Legacy) { if (!importLegacyInventory()) bootFailure("legacy-bind"); }
  if (!fixtureProfile()) return true;
  if (resetFixturePositions()) {
    if (mkdir(ReaderPaths::root(), 0700) || !writeNew("owner.rr", runId, 24) ||
        mkdir(ReaderPaths::books(), 0700)) return false;
    constexpr char prefs[]="version = 1\norientation = 1\nresolution = 0\nfont_size = 12\n"
      "default_font = 1\nline_height = 1\ndir_view = 1\ncolumn_count = 1\nshow_heap = 0\n"
      "show_rtc = 0\nshow_images = 1\nuse_fonts_in_books = 0\nbattery = 0\nshow_title = 1\n";
    if (!writeNew("config.txt",prefs,sizeof(prefs)-1)) return false;
    if (!emptyShelfBoot && (!writeFixtureA() || (mode != Mode::Missing && !writeFixtureB())))
      return false;
  }
  if (mode == Mode::Cleanup) {
    if (!Catalog::clearFixtureSettings()) bootFailure("settings-cleanup");
    struct stat st;
    if (stat(ReaderPaths::root(), &st) != 0 && errno == ENOENT) {
      event("cleanup", "PASS");
      returnToOwner();
    }
  }
  if (!ownsDirectory()) return false;
  if (mode == Mode::ResumeUI) { if (const auto *err=ResumeProbe::install()) bootFailure(err); }
  if (mode == Mode::Publisher) receivePublisher();
  if (mode == Mode::Cleanup) {
    // Optional callback removes only catalog fixtures owned by the network test.
    const auto *err = ribbitNetworkCleanup();
    if (err || !cleanup() || !nvsMgr.setup(true)) bootFailure("cleanup");
    event("cleanup", "PASS");
    returnToOwner();
  }
  return true;
}

void configureDisplay() {
  if (!fixtureProfile()) return;
  if (mode == Mode::Publisher) {
    config.put(Config::Ident::USE_FONTS_IN_BOOKS,int8_t(1));
    if (!config.save()) bootFailure("publisher-font-setting");
  }
  FontsDB *fonts = nullptr;
  config.get(Config::Ident::FONTS_DB, &fonts);
  if (!fonts || fonts->getStandardFontCount() < 2) bootFailure("fixture-font");
  fonts->adjustDefaultFont(1);

}

void beforeLibrary() {
  if (mode == Mode::Normal) return;
  event("card-fonts", "PASS");
  if (mode == Mode::Demo || mode == Mode::Owner) ownerHasLast = nvsMgr.getLast(ownerId, ownerLast);
}

void loopIteration() {
  if (mode == Mode::TouchLoop) exerciseTouchLoop();
  if (mode == Mode::ResumeUI) {
    bool done=false;
    if (const auto *err=ResumeProbe::tick(done)) bootFailure(err);
    if (done) {
      const auto &e=ResumeProbe::evidence;
      char sample[80];
      snprintf(sample,sizeof(sample),"%u,%u,%u,%08lx",unsigned(e.rawReports),unsigned(e.acceptedTaps),
               unsigned(e.waitingScreens),static_cast<unsigned long>(e.frame));
      event("resumeui-complete","PASS",sample);returnToOwner();
    }
  }
}

void busyPresented() {
  if (mode==Mode::Feedback && captureWait && !waitFrame && ReaderPaths::fixtureProfile) {
    const auto *pixels=screen.fixturePortraitPixels();
    if (!pixels) return;
    const size_t size=Screen::getWidth()*(Screen::getHeight()/8);
    waitFrame=static_cast<uint8_t *>(heap_caps_malloc(size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if (waitFrame) memcpy(waitFrame,pixels,size);
  }
}

bool shortIdleSample() { return mode==Mode::IdleSample; }
void idleInputs(bool timer, bool released, bool irqHigh, unsigned events, unsigned requests) {
  if (idlePhase!=IdlePhase::Sleeping) return;
  char value[64];
  snprintf(value,sizeof(value),"%u,%u,%u,%u,%u",unsigned(timer),unsigned(released),unsigned(irqHigh),events,requests);
  event("idle-inputs","OBSERVED",value);
}
bool idleLightStarting(int8_t minutes, uint64_t durationUs) {
  if (idlePhase != IdlePhase::AwaitingLight) return true;
  const bool sample = shortIdleSample();
  const bool ten = mode == Mode::IdleTimers || sample;
  const char *step = sample ? "idle-sample-start" : ten ? "idle-10-start" : "idle-never-wait";
  const auto inactiveMs = (esp_timer_get_time()-idleSelectedUs)/1000;
  // The caller owns the touch mutex. Defer failure cleanup until it releases it.
  if (minutes != (ten ? 10 : 0) || durationUs != (sample ? 3000000ULL : ten ? 600000000ULL : 0) || inactiveMs < 15000) {
    idleError = step;
    return false;
  }
  char elapsed[24];
  snprintf(elapsed,sizeof(elapsed),"%lld",static_cast<long long>(inactiveMs));
  event(step,"READY",elapsed);
  if (uart_wait_tx_done(port,pdMS_TO_TICKS(500)) != ESP_OK) {
    idleError = step;
    return false;
  }
  idlePriorWakes = eventMgr.fixtureStats().lightWakes;
  idleStartedUs = esp_timer_get_time();
  idlePhase = IdlePhase::Sleeping;
  return true;
}

void idleLightResult(bool expired) {
  if (idleError) bootFailure(idleError);
  if (idlePhase != IdlePhase::Sleeping) return;
  const int64_t elapsedMs = (esp_timer_get_time()-idleStartedUs)/1000;
  char elapsed[24];
  snprintf(elapsed,sizeof(elapsed),"%lld",static_cast<long long>(elapsedMs));
  // On the original ESP32 this register preserves the sources actually programmed
  // for the most recent sleep. API-level source disable only updates IDF's next plan.
  const auto enabled = REG_GET_FIELD(RTC_CNTL_WAKEUP_STATE_REG,RTC_CNTL_WAKEUP_ENA);
  const auto cause = esp_sleep_get_wakeup_causes();
  const bool woke = eventMgr.fixtureStats().lightWakes == idlePriorWakes+1;
  char observed[72];
  snprintf(observed,sizeof(observed),"%u,%u,%lu,%lu,%lld",unsigned(woke),unsigned(expired),
           static_cast<unsigned long>(cause),static_cast<unsigned long>(enabled),static_cast<long long>(elapsedMs));
  event("idle-observation","OBSERVED",observed);
  if (mode == Mode::IdleTimers || shortIdleSample()) {
    const bool sample=shortIdleSample();
    if (!woke || !expired || cause != BIT(ESP_SLEEP_WAKEUP_TIMER) ||
        !(enabled & RTC_TIMER_TRIG_EN) || !(enabled & RTC_EXT0_TRIG_EN) ||
        elapsedMs<(sample ? 2000 : 590000) || elapsedMs>(sample ? 5000 : 615000))
      bootFailure(sample ? "idle-sample" : "idle-10-expiry");
    if (sample) { event("idle-sample","PASS",elapsed); returnToOwner(); }
    event("idle-10-expiry","PASS",elapsed);
    idlePhase = IdlePhase::TenExpired;
    return;
  }
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_UART);
  uart_flush_input(port);
  if (!woke || expired || cause != BIT(ESP_SLEEP_WAKEUP_UART)) bootFailure("idle-never-external-wake");
  if ((enabled & RTC_TIMER_TRIG_EN) || !(enabled & RTC_EXT0_TRIG_EN) || !(enabled & RTC_UART0_TRIG_EN))
    bootFailure("idle-never-armed");
  event("idle-never-armed","PASS","timer-off,ext0,uart0");
  event("idle-never-external-wake","PASS",elapsed);
  returnToOwner();
}

void idleShutdownPrepared(int8_t minutes) {
  if (idlePhase != IdlePhase::TenExpired) return;
  // Arm a fresh wake timer only after the automatic shutdown has checkpointed
  // and stopped the radio. The fixture record binds the next USB boot to this run.
  if (minutes!=10 || !radioOff() || !writeNew("idle.rr",runId,24) ||
      esp_sleep_enable_timer_wakeup(2500000)!=ESP_OK) bootFailure("idle-auto-sleep");
  event("idle-auto-sleep","PASS","10");
  if (uart_wait_tx_done(port,pdMS_TO_TICKS(500))!=ESP_OK) bootFailure("idle-auto-sleep");
}

void idleShutdownReturned() {
  if (idlePhase == IdlePhase::TenExpired) bootFailure("idle-auto-sleep");
}

static void ownerPanelProbe() {
  if (fixtureProfile() || !radioOff() || ReaderBusy::active()) bootFailure("owner-panel-profile");
  const auto caller = appController.current();
  const bool reading = caller == AppController::Ctrl::BOOK;
  if ((!reading && caller != AppController::Ctrl::DIR) ||
      (reading && (!bookController.activeBook() || bookController.pendingPreparation())))
    bootFailure("owner-panel-view");

  const auto saved = backLit.requestedLevel();
  int8_t pref = 0, prefSaved = 0;
  uint32_t history = 0x43218765;
  if (!config.get(Config::Ident::FRONT_LIGHT, &pref) || !config.get(Config::Ident::FRONT_LIGHT_SAVED, &prefSaved) ||
      !nvsMgr.readingStateFingerprint(history)) bootFailure("owner-panel-baseline");
  if (prefSaved == 1 && pref >= 0 && pref <= 63 && saved != pref) bootFailure("owner-panel-saved-setting");
  char settings[32];
  snprintf(settings, sizeof(settings), "%d,%d,%u", int(prefSaved), int(pref), unsigned(saved));
  event("owner-panel-settings", "READY", settings);
  const auto logical = bookController.logicalAnchor();
  const auto page = bookController.getCurrentPageId();
  const std::string digest = reading ? bookController.activeBook()->getEditionDigest() : "";
  const auto journal = EditionState::lookup(ReaderPaths::root(), digest);
  if (reading && !journal) bootFailure("owner-panel-passage");
  ShelfContext::State shelf;
  const bool hadShelf = ShelfContext::load(ReaderPaths::root(), shelf);
  const bool mono = screen.getPixelResolution() == Screen::PixelResolution::ONE_BIT;

  auto fail = [&](const char *step, const char *reason) {
    backLit.setLevel(saved);
    event(step, "FAIL", reason);
    returnToOwner();
  };
  struct LampReading { int enabled{-1}, dac{-1}; };
  auto verifyLamp = [&](const char *step, const char *when, unsigned level) {
    LampReading sample;
    uint8_t data = 0;
    Wire::enter();
    static WireDevice mcp(0x20);
    if (mcp.is_initialized() && mcp.cmd_read(0x13, &data, 1, 50)) {
      sample.enabled = (data >> 3) & 1; // MCP23017 GPIOB, expander pin 11 (PB3).
      if (sample.enabled) {
        static WireDevice dac(0x2e);
        if (dac.is_initialized() && dac.cmd_read(0, &data, 1, 50)) sample.dac = data;
      }
    }
    Wire::leave();
    if (sample.enabled != int(level != 0) || (level && sample.dac != int(63 - level))) {
      char reason[40];
      snprintf(reason, sizeof(reason), "%s,%d,%d", when, sample.enabled, sample.dac);
      fail(step, reason);
    }
    return sample;
  };
  for (unsigned trial = 0; trial < 3; ++trial) {
    // Preserve the current preference. Separately reproduce the owner's original level, 55.
    if (trial == 1 && saved == 55) continue;
    const unsigned level = trial == 0 ? saved : (trial == 1 ? 55 : 63);
    backLit.setLevel(level); // Temporary hardware setting. Never commit a test level to the card or RTC.
    auto idleSince = esp_timer_get_time();
    const unsigned coldMs = trial == 2 ? 60000 : 10000;
    for (bool warm : {false, true}) {
      const char *setting = trial == 0 ? "saved" : (trial == 1 ? "review" : "max");
      char step[36];
      snprintf(step, sizeof(step), "owner-panel-%s-%s", setting, warm ? "warm" : "cold");
      const auto full = screen.completedFullUpdates();
      const auto partial = screen.completedPartialUpdates();
      if (e_ink.get_panel_state() != EInk::PanelState::OFF) fail(step, "panel-already-powered");
      if (!warm) vTaskDelay(pdMS_TO_TICKS(coldMs) + 1);
      const unsigned gapMs = static_cast<unsigned>((esp_timer_get_time() - idleSince) / 1000);
      if (backLit.requestedLevel() != level || e_ink.get_panel_state() != EInk::PanelState::OFF ||
          full != screen.completedFullUpdates() || partial != screen.completedPartialUpdates() ||
          (!warm && gapMs < coldMs) || (warm && gapMs > 1000)) fail(step, "unqualified-idle");

      char value[48];
      const auto before = verifyLamp(step, "lamp-before", level);
      snprintf(value, sizeof(value), "%u,%u,%u,%d,%d", level, mono ? 1u : 3u, gapMs, before.enabled, before.dac);
      event(step, "READY", value);
      FixtureLampMonitor monitor;
      if (!monitor.start()) fail(step, "lamp-monitor");
      const auto start = esp_timer_get_time();
      if (!warm) screen.forceFullUpdate();
      screen.update(warm);
      idleSince = esp_timer_get_time();
      monitor.finish();
      const auto after = verifyLamp(step, "lamp-after", level);
      const unsigned elapsedMs = static_cast<unsigned>((idleSince - start) / 1000);
      const unsigned completedFull = screen.completedFullUpdates() - full;
      const unsigned completedPartial = screen.completedPartialUpdates() - partial;
      const bool expectPartial = warm && mono;
      if (completedFull != unsigned(!expectPartial) || completedPartial != unsigned(expectPartial) ||
          !elapsedMs || e_ink.get_panel_state() != EInk::PanelState::OFF || backLit.requestedLevel() != level)
        fail(step, "wave-incomplete");
      char lampStep[36];
      snprintf(lampStep, sizeof(lampStep), "owner-light-%s-%s", setting, warm ? "warm" : "cold");
      if (!qualifyLampWave(lampStep, monitor, level, completedFull, completedPartial, screen.lastUpdateSucceeded()))
        fail(step, "lamp-during-refresh");
      snprintf(value, sizeof(value), "%u,%u,%u,%d,%d", completedFull, completedPartial, elapsedMs, after.enabled, after.dac);
      event(step, "PASS", value);
    }
  }

  backLit.setLevel(saved);
  const auto lamp = verifyLamp("owner-panel", "lamp-restored", saved);
  int8_t restoredPref = 0, restoredFlag = 0;
  if (backLit.requestedLevel() != saved || !config.get(Config::Ident::FRONT_LIGHT, &restoredPref) ||
      !config.get(Config::Ident::FRONT_LIGHT_SAVED, &restoredFlag) ||
      pref != restoredPref || prefSaved != restoredFlag) fail("owner-panel", "preference-changed");
  uint32_t restoredHistory = 0x43218765;
  ShelfContext::State restoredShelf;
  if (appController.current() != caller || !nvsMgr.readingStateFingerprint(restoredHistory) ||
      history != restoredHistory || ShelfContext::load(ReaderPaths::root(), restoredShelf) != hadShelf ||
      restoredShelf != shelf || !(bookController.logicalAnchor() == logical) || !(bookController.getCurrentPageId() == page))
    fail("owner-panel", "position-changed");
  if (reading) {
    const auto restored = EditionState::lookup(ReaderPaths::root(), digest);
    if (!bookController.activeBook() || bookController.activeBook()->getEditionDigest() != digest ||
        !restored || restored->revision != journal->revision || restored->anchor != journal->anchor)
      fail("owner-panel", "edition-changed");
  }
  char value[40];
  snprintf(value, sizeof(value), "%u,%u,%s,1,1,%d,%d", unsigned(saved), unsigned(backLit.requestedLevel()),
           reading ? "book" : "library", lamp.enabled, lamp.dac);
  event("owner-panel", "PASS", value);
  returnToOwner();
}

void ready() {
  if (mode == Mode::Normal) return;
  libraryReady = true;
  measurements("ready-resources");
  event("app-ready", "PASS");
  if (mode == Mode::OwnerPanel) ownerPanelProbe();
  if (mode == Mode::Demo || mode == Mode::Owner) {
    if (ownerHasLast && ownerLast.wasShown) {
      const auto &page = bookController.getCurrentPageId();
      uint32_t active = 0;
      if (appController.current() != AppController::Ctrl::BOOK ||
          !booksDir.getBookId(booksDirController.getCurrentBookIndex(), active) ||
          active != ownerId || page.itemrefIndex != ownerLast.itemrefIndex || page.offset != ownerLast.offset)
        bootFailure("owner-context");
    }
    // The host compares a run-salted fingerprint. Personal book IDs and passages stay on device.
    uint32_t hash = 2166136261u;
    auto hashBytes = [&](const void *data, size_t count) {
      const auto *p = static_cast<const uint8_t *>(data);
      while (count--) hash = (hash ^ *p++) * 16777619u;
    };
    hashBytes(runId, 24);
    if (!nvsMgr.readingStateFingerprint(hash)) bootFailure("owner-history");
    int8_t frontlight = 0, explicitlySaved = 0;
    if (!config.get(Config::Ident::FRONT_LIGHT, &frontlight) ||
        !config.get(Config::Ident::FRONT_LIGHT_SAVED, &explicitlySaved)) bootFailure("owner-light-setting");
    hashBytes(&frontlight, sizeof(frontlight));
    hashBytes(&explicitlySaved, sizeof(explicitlySaved));
    hashBytes(&ownerHasLast, sizeof(ownerHasLast));
    if (ownerHasLast) {
      hashBytes(&ownerId, sizeof(ownerId));
      hashBytes(&ownerLast.offset, sizeof(ownerLast.offset));
      hashBytes(&ownerLast.itemrefIndex, sizeof(ownerLast.itemrefIndex));
      hashBytes(&ownerLast.wasShown, sizeof(ownerLast.wasShown));
    }
    char observed[16];
    snprintf(observed, sizeof(observed), "%08lx", static_cast<unsigned long>(hash));
    event("owner-context", "PASS", observed);
    if (applyNativeProfile) {
      if (auto error = NativeProvision::activate(runId)) bootFailure(error);
    }
    if (mode == Mode::Demo) {
      std::string url, digest, pem;
      receiveNetwork(true, url, digest, pem);
      event("demo", "PASS");
    }
    mode = Mode::Normal;
    releaseSerial();
    return;
  }
  if (resetFixturePositions()) offline();
  if (mode == Mode::Resume) resume();
  if (mode == Mode::Network) network();
  if (mode == Mode::Native) qualifyNative();
  if (mode == Mode::NativePrep) nativePreflight();
  if (mode == Mode::NativeSleep) nativeSleep();
  if (mode == Mode::NativeWake) {
    if (esp_reset_reason() != ESP_RST_DEEPSLEEP || esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_TIMER ||
        !radioOff() || NativeTunnel::active()) bootFailure("native-sleep-wake");
    event("native-sleep-wake", "PASS", "timer-radio-off");
    returnToOwner();
  }
  if (mode == Mode::Keyboard) qualifyKeyboardShift();
  if (mode == Mode::Downloaded || mode == Mode::NativeResume) downloaded();
  if (mode == Mode::Publisher || mode == Mode::FontResume) qualifyPublisher();
  if (mode == Mode::Feedback) qualifyFeedback();
  if (mode == Mode::ResumeUI) {
    if (!radioOff()) bootFailure("resumeui-radio");
    if (const auto *err=ResumeProbe::start()) bootFailure(err);
  }
  if (mode == Mode::Storage) qualifyStorage();
  if (mode == Mode::Capacity) capacity();
  if (mode == Mode::IdleTimers || mode == Mode::IdleWake || shortIdleSample()) qualifyIdleTimers();
  if (mode == Mode::Sleep) controlsAndSleep();
  if (mode == Mode::Wake) verifyWake();
}
}

#endif
