#include "controllers/catalog_controller.hpp"
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
#include "controllers/app_controller.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/wifi.hpp"
#include "controllers/common_actions.hpp"
#include "controllers/web_server.hpp"
#include "models/card_writer.hpp"
#include "models/card_storage.hpp"
#include "viewers/reader_shell.hpp"
#include "viewers/catalog_icons.hpp"
#include "controllers/clock.hpp"
#include <ctime>
#include "models/page_locs.hpp"
#include "viewers/touch_controls.hpp"
#include "controllers/catalog_profile.hpp"
#include "reader_paths.hpp"
#include "reader_health.hpp"
#include "helpers/reader_battery.hpp"
#include "helpers/reader_selftest.hpp"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_rom_crc.h"
#include <cstddef>
#include <cstring>
#include <atomic>
#include "controllers/settings_store.hpp"
#include "../../test/ribbit_settings_probe.hpp"

CatalogController catalogController;
namespace {
using namespace TouchControls;
constexpr int TOP = 108;
// The USB test protocol bounds the URL to 384 bytes and its CA to 2500.
struct RetainedDemo {
  uint32_t magic;
  uint8_t fixture;
  char url[385], ca[2501], station[33], password[64];
  uint32_t checksum;
};
RTC_SLOW_ATTR RetainedDemo retained;
constexpr uint32_t DEMO_MAGIC = 0x52524431;
uint32_t demoChecksum() {
  return esp_rom_crc32_le(0, reinterpret_cast<const uint8_t *>(&retained), offsetof(RetainedDemo, checksum));
}
template <size_t N> bool fits(const std::string &s, const char (&)[N]) {
  return s.size() < N && s.find('\0') == s.npos;
}
template <size_t N> bool terminated(const char (&field)[N]) { return memchr(field, 0, N) != nullptr; }
const char *wifiFailure() {
  auto stage = std::string_view(wifi.lastJoinStage());
  if (stage == "wifi_dhcp")
    return "Network joined. No DHCP address received.";
  if (stage == "wifi_auth")
    return "Wi-Fi authentication failed. Check the password.";
  if (stage == "wifi_profile")
    return "Choose a Wi-Fi network first.";
  if (stage == "wifi_save")
    return "Connected, but the network could not be saved.";
  return "Wi-Fi association failed. Check signal and network.";
}
void displayBusy(const char *operation, size_t bytes, bool cancelled) {
  namespace R = ReaderShell;
  auto page = Page::Make(appFonts);
  page->start(Page::Format{});
  R::status(*page);
  R::text(*page, operation, 24, 103, 710, 18);
  R::rule(*page, 24, 136, 710);
  const char *description = "Preparing";
  switch (Catalog::phase()) {
  case Catalog::Phase::Preparing:
    break;
  case Catalog::Phase::Joining:
    description = std::string_view(wifi.lastJoinStage()) == "wifi_dhcp" ? "Waiting for DHCP address"
                                                                        : "Joining local Wi-Fi";
    break;
  case Catalog::Phase::Resolving:
    description = "Checking service address and private route";
    break;
  case Catalog::Phase::TLS:
    description = "Verifying TLS certificate";
    break;
  case Catalog::Phase::Reading:
    description = "Receiving catalog";
    break;
  case Catalog::Phase::Receiving:
    description = "Receiving EPUB";
    break;
  case Catalog::Phase::Checking:
    description = "Checking EPUB and content identity";
    break;
  case Catalog::Phase::Indexing:
    description = "Updating Library index";
    break;
  }
  R::text(*page, cancelled ? "Cancelling transfer" : description, 34, 208, 690, 13);
  R::text(*page, "Changes are in progress, please wait", 34, 337, 690, 10);
  if (bytes) {
    auto total = Catalog::expectedBytes();
    std::string line = std::to_string(bytes / 1024) + " KiB";
    if (total > 0)
      line += " / " + std::to_string(total / 1024) + " KiB";
    R::text(*page, line, 34, 270, 690, 12);
  }
  R::button(*page, "Cancel", 24, 931, 710, 64);
  page->paint();
}
} // namespace
bool CatalogController::setDemo(const std::string &url, const std::string &pem, const std::string &station,
                                const std::string &password) {
  if (!fits(url, retained.url) || !fits(pem, retained.ca) || !fits(station, retained.station) ||
      !fits(password, retained.password) || Opds::resolve(url, "").empty() || pem.empty() ||
      !Catalog::validCa(pem) || (!password.empty() && station.empty()) ||
      !wifi.setDemoStation(station, password))
    return false;
  demoUrl = url;
  demoCa = pem;
  memset(&retained, 0, sizeof(retained));
  retained.magic = DEMO_MAGIC;
  retained.fixture = ReaderPaths::fixtureProfile;
  memcpy(retained.url, url.data(), url.size());
  memcpy(retained.ca, pem.data(), pem.size());
  memcpy(retained.station, station.data(), station.size());
  memcpy(retained.password, password.data(), password.size());
  retained.checksum = demoChecksum();
  return true;
}
void CatalogController::restoreDemo() {
  auto wake = esp_sleep_get_wakeup_cause();
  if (esp_reset_reason() == ESP_RST_DEEPSLEEP &&
      (wake == ESP_SLEEP_WAKEUP_EXT0 || wake == ESP_SLEEP_WAKEUP_TIMER) && retained.magic == DEMO_MAGIC &&
      retained.fixture == ReaderPaths::fixtureProfile && retained.checksum == demoChecksum() &&
      terminated(retained.url) && terminated(retained.ca) && terminated(retained.station) &&
      terminated(retained.password) && retained.url[0] && retained.ca[0] &&
      !Opds::resolve(retained.url, "").empty() && Catalog::validCa(retained.ca) &&
      wifi.setDemoStation(retained.station, retained.password)) {
    demoUrl = retained.url;
    demoCa = retained.ca;
    return;
  }
  memset(&retained, 0, sizeof(retained));
}
bool CatalogController::demoSleepProbe(bool beforeSleep) {
  if (!ReaderPaths::fixtureProfile)
    return false;
  // This fixture checks all retained fields. It never opens a network connection.

  constexpr char url[] = "https://127.0.0.1/rtc-test";
  constexpr char ssid[] = "rr-retention";
  constexpr char password[] = "rr-synthetic";
  if (beforeSleep)
    return setDemo(url, fixturePublicCa, ssid, password);
  return demoUrl == url && demoCa == fixturePublicCa && !strcmp(retained.station, ssid) &&
         !strcmp(retained.password, password);
}
const char *
CatalogController::run(const char *label,
                       const std::function<const char *(Opds::Transfer &, const Opds::Cancel &)> &operation) {
  if (!progressBoundary) progressBoundary.emplace(ReaderBusy::Action::Network);
  pageLocs.stopControlTask();
  eventMgr.setStayOn(true);
  Catalog::phase(Catalog::Phase::Preparing);
  displayBusy(label, 0, false);
  wifi.useDemo(demo);
  struct Job {
    std::atomic<bool> cancel{}, done{};
    std::atomic<size_t> bytes{};
    const char *error = nullptr;
    std::function<void()> execute;
  } job;
  job.execute = [&] {
    Opds::Cancel cancelled = [&] { return job.cancel.load(); };
    auto https = Catalog::transport(
        demo ? demoCa.c_str()
             : ((view == View::PROFILE || view == View::PRIVATE) ? draft.ca : profile.ca).c_str(),
        cancelled, [&](size_t n) { job.bytes = n; },
        demo ? std::string{}
             : ((view == View::PROFILE || view == View::PRIVATE) ? draft.gateway : profile.gateway));
    Opds::Transfer get = [&](const std::string &url, size_t limit, bool book, const Opds::Sink &sink,
                             std::string &final) -> const char * {
      // Verifying a previously imported file or reconciling its index uses only the card.
      Catalog::phase(Catalog::Phase::Joining);
      const bool firstFixtureFeed = ReaderPaths::fixtureProfile && demo && view == View::HOME;
      if (firstFixtureFeed)
        ReaderSelfTest::catalogStage("wifi-start");
      if (!wifi.startSta(cancelled))
        return cancelled() ? "Download cancelled." : wifiFailure();
      if (firstFixtureFeed)
        ReaderSelfTest::catalogStage("wifi-ready");
      return https(url, limit, book, sink, final);
    };
    job.error = operation(get, cancelled);
    if (job.error || job.cancel.load())
      wifi.stop();
  };
  bool powerDown = false;
  if (ReaderBattery::pollCritical()) {
    eventMgr.setStayOn(false);
    return "Transfer interrupted. Battery critically low.";
  }
  auto task = [](void *arg) {
    auto &job = *static_cast<Job *>(arg);
    job.execute();
    job.done.store(true);
    vTaskDelete(nullptr);
  };
  // miniz archive extraction places an 11 KiB inflator on the caller's stack.
  constexpr unsigned catalogStackBytes = 24 * 1024;
  if (ReaderPaths::fixtureProfile && demo && view == View::HOME)
    ReaderSelfTest::catalogStage("feed-selected");
  if (xTaskCreate(task, "rr-catalog", catalogStackBytes, &job, 4, nullptr) != pdPASS)
    job.error = "Insufficient memory for catalog task.";
  else {
    int64_t nextUpdate = esp_timer_get_time() + 2000000;
    size_t shown = 0;
    auto lastPhase = Catalog::phase();
    while (!job.done.load()) {
      if (ReaderBattery::pollCritical() && !job.cancel.exchange(true))
        displayBusy("Battery critically low. Stopping transfer",job.bytes.load(),true);
      if (eventMgr.someEventWaiting()) {
        auto e = eventMgr.getEvent();
        powerDown |= e.kind == EventMgr::EventKind::WAKEUP_BUTTON;
        const bool cancelTap = e.kind == EventMgr::EventKind::TAP && ReaderShell::designY(e.y) >= 922;
        if ((powerDown || cancelTap) && !job.cancel.exchange(true))
          displayBusy(label, job.bytes.load(), true);
      }
      auto bytes = job.bytes.load();
      if (!job.cancel && (bytes != shown || lastPhase != Catalog::phase()) &&
          esp_timer_get_time() >= nextUpdate) {
        displayBusy(label, bytes, false);
        nextUpdate = esp_timer_get_time() + 2000000;
        shown = bytes;
        lastPhase = Catalog::phase();
      }
      vTaskDelay(pdMS_TO_TICKS(40));
    }
  }
  eventMgr.setStayOn(false);
  if (powerDown)
    sleepAfterOperation = true;
  if (job.error || job.cancel)
    verified = verifiedAccess = false;
  if (job.error && !job.cancel.load() && !ReaderPaths::fixtureProfile)
    ReaderHealth::record(ReaderHealth::Fault::Network);
  return job.error;
}
const std::string &CatalogController::source() const { return demo ? demoUrl : profile.url; }
const std::string &CatalogController::identity() const { return demo ? demoUrl : profile.key; }
void CatalogController::finishPowerRequest() {
  progressBoundary.reset();
  if (sleepAfterOperation) {
    sleepAfterOperation = false;
    CommonActions::powerItOff();
  }
}
bool CatalogController::isConnected() const { return wifi.connected(); }
void CatalogController::show(View v) {
  view = v;
  draw();
}
void CatalogController::launch(View v, bool settings) {
  fromSettings = settings;
  requested = v;
  if (appController.current() == AppController::Ctrl::CATALOG) {
    requested = View::HOME;
    show(v);
  } else
    appController.setController(AppController::Ctrl::CATALOG);
}
void CatalogController::showNetworkSettings() { launch(View::SETTINGS, true); }
void CatalogController::showWifi() {
  sourceView = View::HOME;
  launch(View::NETWORKS);
}
void CatalogController::showQueue() {
  queueBack = View::HOME;
  launch(View::QUEUE);
}
void CatalogController::disconnectSession() {
  if (appController.current() != AppController::Ctrl::CATALOG) {
    requested = View::CONFIRM;
    confirmation = Action::Disconnect;
    notice = "Disconnect Wi-Fi?";
    returnTo = View::HOME;
    appController.setController(AppController::Ctrl::CATALOG);
  } else
    confirm(Action::Disconnect, "Disconnect Wi-Fi?");
}
void CatalogController::enter() {
  if (retainForClock) {
    retainForClock = false;
    return show(View::MESSAGE);
  }
  profile = Catalog::homeProfile();
  draft = profile;
  demo = false;
  view = requested;
  requested = View::HOME;
  rowPage = 0;
  if (view == View::NETWORKS) {
    scan();
    finishPowerRequest();
    return;
  }
  if (!queue.load(ReaderPaths::root()) && view == View::QUEUE)
    return message("Cannot read saved queue.", View::HOME);
  draw();
}
void CatalogController::idle() {
  if (view == View::UPLOAD || (view == View::CONFIRM && confirmation == Action::EndServer) || !wifi.running())
    return;
  wifi.stop();
  wifi.useDemo(false);
  verified = verifiedAccess = false;
  draw();
}
void CatalogController::leave(bool sleep) {
  progressBoundary.reset();
  if (UploadSession::status().active || view == View::UPLOAD ||
      (view == View::CONFIRM && confirmation == Action::EndServer))
    stopWebServer();
  wifi.stop();
  wifi.useDemo(false);
  eventMgr.setStayOn(false);
  verified = verifiedAccess = false;
  if (retainForClock && !sleep)
    return;
  retainForClock = false;
  retryLocation = {};
  repairItem = {};
  feed = {};
  parentFeed = {};
  parentCached = false;
  current = {};
  history.clear();
  keyboard.clear();
  std::fill(pass.begin(), pass.end(), 0);
  pass.clear();
  ssid.clear();
  draft = {};
  profile = {};
  sessionKey.clear();
  hits.clear();
}
void CatalogController::pollSession() {
  if (view != View::UPLOAD && !(view == View::CONFIRM && confirmation == Action::EndServer))
    return;
  auto s = UploadSession::status();
  if (!s.active) {
    stopWebServer();
    eventMgr.setStayOn(false);
    return message("Upload session ended.", View::RECEIVE);
  }
  std::string key = std::to_string((s.remaining + 59) / 60) + ":" + std::to_string(s.paired) + ":" + s.message +
                    ":" + std::to_string(s.bytes / 65536);
  if (view == View::UPLOAD && key != sessionKey) {
    sessionKey = std::move(key);
    draw();
  }
}
void CatalogController::message(const std::string &s, View v, Action retry) {
  retryAction = retry;
  notice = s;
  returnTo = v;
  show(View::MESSAGE);
}
void CatalogController::confirm(Action a, const std::string &s) {
  confirmation = a;
  notice = s;
  returnTo = view;
  show(View::CONFIRM);
}
void CatalogController::draw() {
  namespace R = ReaderShell;
  hits.clear();
  auto p = Page::Make(appFonts);
  p->setComputeMode(Page::ComputeMode::DISPLAY);
  p->start(Page::Format{});
  R::status(*p);
  auto hit = [&](int x, int y, int w, int h, Action a, int i = 0) { hits.push_back({x, y, w, h, a, i}); };
  auto title = [&](const char *s) {
    if (view != View::HOME) {
      R::icon(*p, ReaderIcons::back, 48, 90);
      hit(0, 48, 94, 86, Action::Back);
    }
    R::text(*p, s, view == View::HOME ? 24 : 100, 103, 630, 20);
    R::rule(*p, 24, 136, 710);
  };
  int y = 155;
  auto txt = [&](const std::string &s, int pt = 10) {
    R::text(*p, s, 34, y + 32, 687, pt);
    y += 49;
  };
  auto group = [&](const char *s) {
    R::text(*p, s, 34, y + 30, 680, 12);
    y += 51;
  };
  auto box = [&](const std::string &a, const std::string &b) {
    R::box(*p, 24, y, 710, 89);
    R::text(*p, a, 42, y + 36, 672, 13);
    R::text(*p, b, 42, y + 70, 672, 9);
    y += 103;
  };
  auto row = [&](const std::string &a, const std::string &b, Action act, int i = 0) {
    const ReaderIcons::Icon *icon = nullptr;
    switch (act) {
    case Action::Wifi:
    case Action::Network:
      icon = &CatalogIcons::wifi;
      break;
    case Action::Book:
    case Action::Browse:
      icon = &CatalogIcons::book;
      break;
    case Action::Private:
      icon = &CatalogIcons::shield;
      break;
    case Action::Receive:
    case Action::Handoff:
      icon = &CatalogIcons::upload;
      break;
    case Action::Queue:
      icon = &CatalogIcons::download;
      break;
    case Action::Profile:
      icon = &CatalogIcons::lock;
      break;
    case Action::Connect:
      icon = &CatalogIcons::info;
      break;
    default:
      break;
    }
    auto left = icon ? 94 : 40;
    if (icon)
      R::icon(*p, *icon, 56, y + 42);
    R::text(*p, a, left, y + 34, 680 - left, 13);
    R::text(*p, b, left, y + 68, 680 - left, 9);
    R::icon(*p, ReaderIcons::next, 708, y + 44);
    R::rule(*p, 24, y + 86, 710);
    hit(24, y, 710, 87, act, i);
    y += 87;
  };
  auto button = [&](const char *s, Action a, bool main = false) {
    R::button(*p, s, 24, y, 710, 61, main);
    hit(24, y, 710, 61, a);
    y += 74;
  };
  auto footer = [&](const char *l, Action a, const char *r, Action b) {
    R::button(*p, l, 24, 931, 336, 64);
    hit(24, 923, 336, 87, a);
    if (*r) {
      R::button(*p, r, 382, 931, 352, 64, true);
      hit(382, 923, 352, 87, b);
    }
  };
  switch (view) {
  case View::HOME:
    title("Online");
    box("Wi-Fi", wifi.connected() ? wifi.connectedName() : "Wi-Fi off");
    button(wifi.connected() ? "Connection information" : "Connect to Wi-Fi", Action::Wifi);
    group("Get books");
    row(profile.label,
        verified              ? "Verified / browse your library"
        : profile.url.empty() ? "Connect your Kavita library"
                              : "Saved / test and browse",
        Action::Browse);
    row("Private access", profile.gateway.empty() ? "Home LAN" : "Assisted gateway selected", Action::Private);
    row("Receive from computer", "Upload EPUBs over a local network", Action::Receive);
    row("Transfers",
        queue.items.empty() ? "No queued transfers" : std::to_string(queue.items.size()) + " transfers",
        Action::Queue);
    if (!demoUrl.empty())
      row("Temporary LAN catalog", "Explicit fixture session", Action::Fixture);
    else
      txt("Downloaded books stay available without Wi-Fi.");
    R::mainNav(*p, R::Tab::Online);
    break;
  case View::SETTINGS:
    title("Network settings");
    box("Wi-Fi", wifi.connected() ? "Connected" : "Wi-Fi off");
    row("Choose network", wifi.savedName().empty() ? "No saved network" : wifi.savedName(), Action::Wifi);
    row("Connection information", "Test Wi-Fi and local service", Action::Connect);
    row("Catalog profile", profile.url.empty() ? "Not configured" : profile.label, Action::Profile);
    row("Private access", "Connection route", Action::Private);
    if (!wifi.savedName().empty())
      row("Forget saved Wi-Fi", "Remove the saved station and password", Action::ForgetWifi);
    if (!profile.url.empty())
      row("Forget catalog", "Remove the private address and certificate", Action::ForgetCatalog);
    break;
  case View::NETWORKS: {
    title("Choose Wi-Fi");
    txt("Compatible 2.4 GHz networks / WPA2 Personal");
    if (networks.empty())
      box("No compatible networks", "Enter a hidden network or scan again.");
    auto first = rowPage * 5;
    for (size_t i = first; i < std::min(first + 5, networks.size()); ++i) {
      const auto &n = networks[i];
      row(n.name, (n.name == wifi.savedName() ? "Saved / " : "Secured / ") + std::to_string(n.signal) + " dBm",
          Action::Network, i);
    }
    if (networks.size() > 5)
      button("More networks", Action::MoreRows);
    button("Enter hidden network", Action::Hidden);
    button("Scan again", Action::Scan);
    break;
  }
  case View::JOIN:
    title("Join network");
    row("Network name", ssid.empty() ? "Enter network name" : ssid, Action::SSID);
    row("Password",
        pass.empty()
            ? (!ssid.empty() && ssid == wifi.savedName() ? "Saved password / tap to replace" : "Enter password")
            : "Password entered",
        Action::Password);
    row("Remember this network", remember ? "Yes" : "No / this session only", Action::Remember);
    txt("Enter a password for a trusted network.");
    footer("Cancel", Action::Back, "Join", Action::Join);
    break;
  case View::CONNECTION: {
    title("Connection test");
    box("Network", wifi.connected() ? wifi.connectedName() : "Not connected");
    const bool up = wifi.connected();
    auto ip = wifi.getIpAddress();
    char addr[32];
    snprintf(addr, sizeof(addr), IPSTR, IP2STR(&ip));
    txt(std::string("Wi-Fi association     ") + (up ? "Joined" : "No connection"));
    txt(std::string("DHCP address     ") + (up ? addr : "Not tested"));
    txt(std::string("DNS resolution     ") +
        (verified ? (Catalog::usedDns() ? "Hostname resolved" : "Numeric address / unused") : "Not tested"));
    txt(std::string("Private route     ") +
        (verified ? (Catalog::usedGateway() ? "Reached through selected gateway" : "Direct local subnet")
                  : "Not tested"));
    txt(std::string("Date and time     ") +
        (time(nullptr) >= 1704067200 ? "Clock available" : "Set the clock"));
    txt(std::string("TLS certificate     ") + (verified ? "Verified" : "Not tested"));
    txt(std::string("Catalog access     ") + (verified ? "Feed readable" : "Not tested"));
    footer(up ? "Disconnect" : "Join network", up ? Action::Disconnect : Action::Wifi, "Test catalog",
           Action::Verify);
    break;
  }
  case View::PROFILE:
    title("Catalog profile");
    row("Catalog display name", draft.label, Action::EditName);
    row("Connection route", draft.gateway.empty() ? "Home LAN" : "Assisted gateway", Action::Private);
    row("Private HTTPS OPDS URL", draft.url.empty() ? "Enter private address" : "Address entered / hidden",
        Action::EditAddress);
    row("Certificate trust", draft.ca.empty() ? "Built-in roots" : "Private CA / USB", Action::Roots);
    row("Receive via USB", "Receive a private URL and optional CA", Action::USB);
    footer("Cancel", Action::Back, "Test & save", Action::Verify);
    break;
  case View::VERIFY:
    title("Verify catalog");
    box("Catalog verification", demo ? "Temporary LAN catalog" : profile.label);
    for (const auto *label : {"Network route", "Hostname and certificate", "OPDS feed"})
      txt(std::string(label) + (verified ? "     Verified" : "     Not tested"));
    txt(verified
            ? (verifiedAccess ? "Accessible entries     Available" : "Accessible entries     Feed is empty")
            : "Accessible entries     Not tested");
    txt("Direct EPUB permission     Test on download");
    footer("Edit profile", Action::Profile, "Browse catalog", Action::Browse);
    break;
  case View::FEED:
    title(current.search ? "Search catalog" : "Catalog");
    txt(current.search ? query : profile.label);
    if (feed.rows.empty())
      box(current.search ? "No books found" : "No entries", "Return or choose another page.");
    for (size_t i = 0; i < feed.rows.size(); ++i) {
      auto &e = feed.rows[i];
      row(e.title,
          e.author.empty()
              ? (e.navigation.empty() ? (e.acquisition.empty() ? "Unavailable" : "EPUB") : "Collection")
              : e.author,
          Action::Book, i);
    }
    if (!feed.searchTemplate.empty() || !feed.searchDescription.empty() || current.search)
      button(current.search ? "Edit search" : "Search catalog", Action::Search);
    if (current.search)
      button("Clear search", Action::ClearSearch);
    if (!history.empty() || !feed.previous.empty() || feed.more || !feed.next.empty())
      footer("Previous", Action::Previous, (feed.more || !feed.next.empty()) ? "Next" : "", Action::Next);
    break;
  case View::DETAIL: {
    title("Book details");
    auto &e = feed.rows[selected];
    R::box(*p, 24, y, 118, 150);
    R::icon(*p, CatalogIcons::book, 83, y + 76);
    R::text(*p, e.title, 168, y + 52, 560, 16);
    R::text(*p, e.author.empty() ? "Author unavailable" : e.author, 168, y + 104, 560, 11);
    y += 172;
    txt("Source   " + (demo ? std::string("Temporary LAN catalog") : profile.label));
    txt(e.acquisition.empty() ? "No direct compatible EPUB" : "Format   EPUB");
    txt(e.advertisedBytes ? "Advertised size   " + CardStorage::sizeLabel(e.advertisedBytes)
                          : "Size   Unknown until download");
    if (!e.language.empty())
      txt("Language   " + e.language);
    if (!e.publisher.empty())
      txt("Publisher   " + e.publisher);
    if (!e.issued.empty())
      txt("Published   " + e.issued);
    if (e.advertisedBytes > Opds::MAX_BOOK)
      txt("Advertised EPUB exceeds the 32 MiB limit.");
    txt("Catalog limit   32 MiB per EPUB / 200 books");
    if (existing)
      button("Open existing", Action::Open);
    if (!e.acquisition.empty() && e.advertisedBytes <= Opds::MAX_BOOK)
      footer("Add to queue", Action::AddQueue, existing ? "Check edition" : "Download",
             existing ? Action::Check : Action::Download);
    break;
  }
  case View::QUEUE: {
    title("Transfers");
    if (queue.items.empty()) {
      box("No transfers", "Download books from your catalog or receive from a computer.");
      row("Browse catalog", "Find books", Action::Browse);
      row("Receive from computer", "Start local upload", Action::Receive);
      break;
    }
    if (showQueueActions && queueSelected < queue.items.size()) {
      auto &q = queue.items[queueSelected];
      box(q.title, CatalogQueue::label(q.state));
      button(CatalogQueue::complete(q.state) ? "Open Library" : "Start / retry",
             CatalogQueue::complete(q.state) ? Action::Library : Action::StartOne, true);
      button("Remove from queue", Action::Remove);
      break;
    }
    size_t first = rowPage * 5;
    for (size_t i = first; i < std::min(first + 5, queue.items.size()); ++i)
      row(queue.items[i].title, CatalogQueue::label(queue.items[i].state), Action::QueueItem, i);
    if (queue.items.size() > 5)
      button("More transfers", Action::MoreRows);
    button("Cancel remaining", Action::ClearPending);
    footer("Continue browsing", Action::Continue, "Resume queue", Action::Resume);
    break;
  }
  case View::SAVED:
    title(lastIndexed ? "Import complete" : "Import needs attention");
    box(receiptText, lastTitle);
    if (lastIndexed) {
      R::box(*p, 24, y, 710, 22);
      R::rule(*p, 27, y + 3, 704, 16);
      y += 45;
    }
    txt(lastIndexed ? "EPUB validated and indexed. Available offline."
                    : "Saved to card. Retry the Library index.");
    if (lastIndexed)
      button("Open book", Action::Open, true);
    else
      button("Retry index", Action::Check, true);
    button("Library", Action::Library);
    button("Continue browsing", Action::Continue);
    break;
  case View::RECEIVE:
    title("Receive books");
    txt("Choose how your computer reaches the reader.");
    row("Trusted LAN", ap ? "Use local Wi-Fi" : "Selected", Action::Lan);
    row("Temporary reader network", ap ? "Selected" : "Create a private access point", Action::Ap);
    box(ap ? "Temporary private Wi-Fi" : "Trusted local network",
        ap ? "Join the reader's WPA2 network." : "Local HTTP is unencrypted. Use a trusted network.");
    txt("25 MiB per EPUB. Pairing code required.");
    txt("Battery charge level unverified.");
    footer("Back", Action::Back, "Start session", Action::StartServer);
    break;
  case View::UPLOAD: {
    auto s = UploadSession::status();
    title("Upload session");
    box(s.paired ? "Browser paired" : "Waiting for computer",
        ap ? "Join the temporary reader network." : "Use the same trusted local network.");
    if (ap) {
      txt(wifi.temporaryApName());
      txt("Password   " + wifi.temporaryApPassword());
    }
    group("Open in your computer browser");
    box(UploadSession::address(), "Local EPUB intake only");
    group("Pairing code");
    txt(s.paired ? "Paired" : UploadSession::displayCode(), 17);
    txt(std::to_string((s.remaining + 59) / 60) + " min remaining / " + std::to_string(s.completed) +
        " completed");
    txt(s.message + (s.receiving ? " / " + std::to_string(s.bytes / 1024) + " KiB" : ""));
    footer("End session", Action::EndServer, "Extend", Action::Extend);
    break;
  }
  case View::PRIVATE:
    title("Private access");
    box("Connection method", draft.gateway.empty() ? "Home LAN" : "Assisted gateway selected");
    row("Home LAN", "Reach the private service on this Wi-Fi", Action::Direct);
    row("Native Tailscale", "Device enrollment awaiting qualification", Action::Native);
    row("Assisted gateway", draft.gateway.empty() ? "Enter the trusted local gateway address" : draft.gateway,
        Action::Gateway);
    if (!draft.gateway.empty())
      button("Test current gateway", Action::TestGateway);
    row("Computer-assisted handoff", "Download on a computer, then upload locally", Action::Handoff);
    row("Catalog profile", "Manage private catalog credentials", Action::Profile);
    break;
  case View::CONFIRM:
    title("Confirm");
    txt(notice, 12);
    footer("Cancel", Action::Back, "Confirm", Action::Confirm);
    break;
  case View::MESSAGE: {
    title("Online");
    std::string remaining = notice;
    while (!remaining.empty()) {
      auto cut = remaining.size() > 50 ? remaining.rfind(' ', 50) : remaining.npos;
      if (cut == remaining.npos) {
        txt(remaining, 11);
        break;
      }
      txt(remaining.substr(0, cut), 11);
      remaining.erase(0, cut + 1);
    }
    if (retryAction != Action::Back)
      button(retryAction == Action::RefreshDownload || retryAction == Action::RefreshCheck ? "Refresh and retry" : "Retry",
             Action::Retry, true);
    if (notice.find("clock") != notice.npos || notice.find("certificate validity") != notice.npos)
      button("Set date and time", Action::SetClock);
    if (notice.find("sign-in") != notice.npos || notice.find("ertificate") != notice.npos ||
        notice.find("denied access") != notice.npos || notice.find("private") != notice.npos ||
        notice.find("DNS") != notice.npos)
      button("Edit catalog profile", Action::Profile);
    if (notice.find("Wi-Fi") != notice.npos || notice.find("DHCP") != notice.npos)
      button("Choose network", Action::Wifi);
    button("Back", Action::Back);
    break;
  }
  case View::EDIT:
    return;
  }
  p->paint();
}
#endif
