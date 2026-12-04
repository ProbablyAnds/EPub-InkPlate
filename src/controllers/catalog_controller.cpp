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
#include "viewers/catalog_status_layout.hpp"
#include "controllers/clock.hpp"
#include <ctime>
#include "models/page_locs.hpp"
#include "viewers/touch_controls.hpp"
#include "controllers/catalog_profile.hpp"
#include "controllers/catalog_worker.hpp"
#include "controllers/native_tunnel.hpp"
#include "controllers/native_tunnel_policy.hpp"
#include "mbedtls/platform_util.h"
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
std::mutex operationGate;
#if RR_HAS_MICROLINK
Catalog::NativeCatalogWorker nativeWorker;
#endif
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
struct StatusFont {
  int advance(char c, int pt) const {
    const auto *g=appFonts.getFont(SYSTEM_REGULAR_FONT_INDEX)->getGlyph(static_cast<unsigned char>(c),pt);
    return g ? g->advance : 0;
  }
  int lineHeight(int pt) const { return std::max<int>(1,appFonts.getFont(SYSTEM_REGULAR_FONT_INDEX)->getLineHeight(pt)); }
  int descent(int pt) const { return std::max<int>(0,-appFonts.getFont(SYSTEM_REGULAR_FONT_INDEX)->getDescenderHeight(pt)); }
};
auto statusLine(Page &page,bool privateText=false) {
  return [&page,privateText](std::string_view text,int x,int baseline,int pt) {
    std::string value(text);
    page.putStrAt(value,Pos(x,baseline),Page::Format{.fontIndex=SYSTEM_REGULAR_FONT_INDEX,.fontSize=int16_t(pt)});
    if (privateText) mbedtls_platform_zeroize(value.data(),value.size());
  };
}
#if RR_HAS_MICROLINK
// The catalog worker publishes this transient URL only to the foreground UI.
// Neither USB tracing nor the fixture screenshot protocol reads this mailbox.
struct ApprovalPrompt {
  static constexpr size_t capacity = 321;
  portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
  char value[capacity]{};
  unsigned revision = 0;
  std::atomic<unsigned> painted{0};
  unsigned update(const char *url) {
    const size_t length = url ? strnlen(url, capacity) : 0;
    const bool valid = length < capacity && NativeTunnel::trustedLogin(url);
    portENTER_CRITICAL(&lock);
    mbedtls_platform_zeroize(value, sizeof(value));
    if (valid) memcpy(value, url, length);
    const unsigned changed = ++revision;
    portEXIT_CRITICAL(&lock);
    return changed;
  }
  bool read(unsigned &previous, char (&copy)[capacity]) {
    portENTER_CRITICAL(&lock);
    const bool changed = revision != previous;
    if (changed) {
      memcpy(copy, value, sizeof(value));
      previous = revision;
    }
    portEXIT_CRITICAL(&lock);
    return changed;
  }
  ~ApprovalPrompt() { mbedtls_platform_zeroize(value, sizeof(value)); }
};
void displayApproval(const char *url, bool canCancel) {
  auto page = Page::Make(appFonts);
  page->start(Page::Format{});
  ReaderShell::status(*page);
  StatusFont font;
  CatalogStatus::Bounds bounds(Screen::getWidth(),Screen::getHeight());
  const auto draw=statusLine(*page);
  const int titleEnd=CatalogStatus::heading(bounds,CatalogStatus::approvalTitle,font,draw);
  const int bodyEnd=CatalogStatus::body(bounds,titleEnd,CatalogStatus::approvalReason,font,draw);
  CatalogStatus::loginLink(bounds,bodyEnd,url,font,statusLine(*page,true));
  if (canCancel)
    ReaderShell::button(*page, "Cancel", 24, 931, 710, 64);
  page->paint();
}
#endif

const char *routeName(const Catalog::Profile &p) {
  return p.native ? "Native Tailscale" : p.gateway.empty() ? "Home LAN" : "Assisted gateway";
}
bool nativeAvailable() {
#if RR_HAS_MICROLINK
  return ReaderPaths::fixtureProfile || Catalog::nativeQualified();
#else
  return false;
#endif
}
void displayBusy(const char *operation, size_t bytes, bool cancelled, Catalog::Phase phase,
                 bool cancellable = true, bool privateRoute = false) {
  namespace R = ReaderShell;
  auto page = Page::Make(appFonts);
  page->start(Page::Format{});
  R::status(*page);
  StatusFont font;
  CatalogStatus::Bounds bounds(Screen::getWidth(),Screen::getHeight());
  const auto draw=statusLine(*page);
  const int titleEnd=CatalogStatus::heading(bounds,operation,font,draw);
  page->setRegion(Dim(bounds.width,2),Pos(bounds.left,titleEnd+bounds.gap/2));
  const int bodyEnd=CatalogStatus::body(bounds,titleEnd,CatalogStatus::reason(phase,privateRoute,cancelled),font,draw);
  if (!cancelled && phase==Catalog::Phase::Receiving && bytes) {
    const auto total=Catalog::expectedBytes();
    std::string line=std::to_string(bytes/1024)+" KiB";
    if (total>0) line+=" / "+std::to_string(total/1024)+" KiB";
    CatalogStatus::paragraph(line,bounds.left,bodyEnd+bounds.gap,bounds.width,12,true,font,draw);
  }
  if (cancellable && !cancelled) R::button(*page, "Cancel", 24, 931, 710, 64);
  page->paint();
  if (!cancelled) {
    if (const auto *step=Catalog::progressStage(phase)) ReaderSelfTest::onlineUx("paint",step);
  }
}
} // namespace
void CatalogController::openEntry(size_t i, bool automatic) {
  auto &e = feed.rows.at(i);
  selected = i;
  automaticDetail = automatic;
  std::string sum;
  std::optional<ReaderBusy::Modal> checking;
  existing = !e.id.empty() && Opds::findPublication(Catalog::storage(), identity(), e.id, saved, sum, nullptr, {}, [&] {
    if (!checking) {
      checking.emplace(ReaderBusy::Action::Storage);
      Catalog::phase(Catalog::Phase::Checking);
      displayBusy("Checking the saved edition",0,false,Catalog::Phase::Checking,false);
    }
  });
  sessionKey = existing ? saved : "";
  savedChecksum = std::move(sum);
  show(View::DETAIL);
}
bool CatalogController::indexDownloaded(std::string &name) {
  if (booksDir.findByFilename(name.c_str()) >= 0) return true;
  Catalog::phase(Catalog::Phase::Indexing);
  displayBusy("EPUB saved to SD card",0,false,Catalog::Phase::Indexing,false);
  int16_t index = -1;
  return booksDir.refresh(name.data(),index,false,false) && booksDir.findByFilename(name.c_str()) >= 0;
}
void CatalogController::fixtureApproval(const char *url) {
#if RR_HAS_MICROLINK
  if (!ReaderPaths::fixtureProfile)
    return;
  static bool visible = false;
  if (url && strnlen(url, ApprovalPrompt::capacity) < ApprovalPrompt::capacity && NativeTunnel::trustedLogin(url)) {
    displayApproval(url, false);
    visible = true;
  } else if (visible) {
    auto page = Page::Make(appFonts);
    page->start(Page::Format{});
    ReaderShell::status(*page);
    StatusFont font;
    CatalogStatus::Bounds bounds(Screen::getWidth(),Screen::getHeight());
    CatalogStatus::heading(bounds,"Checking reader approval",font,statusLine(*page));
    page->paint();
    visible = false;
  }
#endif
}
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
                       const std::function<const char *(Opds::Transfer &, const Opds::Cancel &)> &operation,
                       bool usesCatalog, Catalog::Phase activity) {
  std::unique_lock dispatch(operationGate, std::try_to_lock);
  if (!dispatch)
    return "Another catalog operation is in progress.";
  if (!progressBoundary) progressBoundary.emplace(ReaderBusy::Action::Network);
  pageLocs.stopControlTask();
  eventMgr.setStayOn(true);
  const auto &route = (view == View::PROFILE || view == View::PRIVATE) ? draft : profile;
  const bool native = usesCatalog && !demo && route.native;
  const auto initial = !usesCatalog ? Catalog::Phase::Preparing :
      !wifi.connected() ? Catalog::Phase::Joining :
      native && !NativeTunnel::matchesPeer(route.peer.c_str()) ? Catalog::Phase::Tunnel : activity;
  Catalog::phase(initial);
  // A warm shelf already has a visible Back control that cancels the pending
  // page. Keep it on glass for short requests. Cold starts and file transfers
  // always paint their operation and Cancel before handing the radio to the worker.
  const bool warmShelf = view == View::FEED && quickSession && initial == Catalog::Phase::OpeningShelf;
  bool modalVisible = !warmShelf;
  if (modalVisible) displayBusy(label, 0, false, initial, true, native);
  wifi.useDemo(demo);
  struct Job : Catalog::NativeCatalogWorker::Job {
    std::atomic<bool> cancel{};
    Catalog::ProgressPaint progress;
    const char *error = nullptr;
#if RR_HAS_MICROLINK
    ApprovalPrompt approval;
#endif
  } job;
  if (modalVisible) job.progress.presented(initial,esp_timer_get_time()/1000);
  job.execute = [&] {
    Opds::Cancel cancelled = [&] { return job.cancel.load(); };
    auto https = Catalog::transport(demo ? demoCa.c_str() : route.ca.c_str(),
                                    cancelled, [&](size_t n) { job.progress.received(n); },
                                    demo ? std::string{} : route.gateway, native ? &route : nullptr);
    Opds::Transfer get = [&](const std::string &url, size_t limit, bool book, const Opds::Sink &sink,
                             std::string &final) -> const char * {
      // Verifying a previously imported file or reconciling its index uses only the card.
      job.progress.beginRequest(!wifi.connected() ? Catalog::Phase::Joining :
                                native && !NativeTunnel::matchesPeer(route.peer.c_str()) ? Catalog::Phase::Tunnel :
                                book ? Catalog::Phase::RequestingBook : Catalog::Phase::OpeningShelf);
      const bool firstFixtureFeed = ReaderPaths::fixtureProfile && demo && view == View::HOME;
      if (firstFixtureFeed)
        ReaderSelfTest::catalogStage("wifi-start");
#if RR_HAS_MICROLINK
      if (NativeTunnel::active() && (!native || !wifi.connected()) && !stopTunnel())
        return stoppingNotice;
#endif
      if (!wifi.startSta(cancelled))
        return cancelled() ? "Download cancelled." : wifiFailure();
      if (firstFixtureFeed)
        ReaderSelfTest::catalogStage("wifi-ready");
      if (native) {
#if RR_HAS_MICROLINK
        if (!nativeAvailable())
          return "Native Tailscale is awaiting device qualification.";
        const bool firstConnection = ReaderPaths::fixtureProfile && !NativeTunnel::active();
        if (firstConnection)
          ReaderSelfTest::nativeResourceSample("station");
        if (!NativeTunnel::matchesPeer(route.peer.c_str())) Catalog::phase(Catalog::Phase::Tunnel);
        NativeTunnel::Options opts{route.peer.c_str(), ReaderPaths::fixtureProfile,
                                   ReaderPaths::fixtureProfile && fixtureRelay,
                                   ReaderPaths::fixtureProfile ? ReaderSelfTest::nativeFixtureAuthKey() : nullptr};
        if (auto error = NativeTunnel::start(opts, cancelled, [&](const char *link) {
              if (link && ReaderPaths::fixtureProfile && ReaderSelfTest::nativeRouteProbe()) {
                job.cancel = true;
                return;
              }
              const unsigned changed = job.approval.update(link);
              if (ReaderPaths::fixtureProfile)
                ReaderSelfTest::nativeFixtureLogin(link);
              if (!link) {
                // Finish clearing the private link from the panel before
                // opening the first catalog socket and its TLS handshake.
                const auto deadline = esp_timer_get_time() + 6000000;
                while (!cancelled() && job.approval.painted.load() < changed && esp_timer_get_time() < deadline)
                  vTaskDelay(pdMS_TO_TICKS(20));
                if (job.approval.painted.load() < changed)
                  job.cancel = true;
              }
            }))
          return error;
        if (cancelled())
          return "Download cancelled.";
        if (firstConnection)
          ReaderSelfTest::nativeResourceSample("map");
#else
        return "Native Tailscale is unavailable on this image.";
#endif
      }
      return https(url, limit, book, sink, final);
    };
    job.error = operation(get, cancelled);
  };
  bool powerDown = false, lowBattery = false;
  if (ReaderBattery::pollCritical()) {
    stopNetwork();
    eventMgr.setStayOn(false);
    return "Transfer interrupted. Battery critically low.";
  }
  auto task = [](void *arg) {
    auto &job = *static_cast<Job *>(arg);
    job.execute();
    job.done.store(true);
    vTaskDelete(nullptr);
  };
  if (ReaderPaths::fixtureProfile && demo && view == View::HOME)
    ReaderSelfTest::catalogStage("feed-selected");
  bool submitted = false;
#if RR_HAS_MICROLINK
  if (native)
    submitted = nativeWorker.submit(job);
  else if (!stopTunnel())
    job.error = stoppingNotice;
  else
#endif
    submitted = xTaskCreate(task, "rr-catalog", 24 * 1024, &job, 4, nullptr) == pdPASS;
  if (!submitted && !job.error)
    job.error = "Insufficient memory for catalog task.";
  if (submitted) {
    bool showingLogin = false;
#if RR_HAS_MICROLINK
    unsigned approvalRevision = 0;
#endif
    while (!job.done.load()) {
#if RR_HAS_MICROLINK
      char link[ApprovalPrompt::capacity]{};
      if (job.approval.read(approvalRevision, link)) {
        const bool show = *link && !job.cancel.load();
        if (show) {
          displayApproval(link, true);
          modalVisible = true;
        } else if (showingLogin && !job.cancel.load())
          displayBusy(label, job.progress.bytes(), false, Catalog::Phase::Tunnel);
        showingLogin = show;
        job.approval.painted.store(approvalRevision);
      }
      mbedtls_platform_zeroize(link, sizeof(link));
#endif
      if (ReaderBattery::pollCritical()) {
        lowBattery = true;
        if (!job.cancel.exchange(true) && !native)
          displayBusy("Battery critically low. Stopping transfer",job.progress.bytes(),true,Catalog::phase());
      }
      if (eventMgr.someEventWaiting()) {
        auto e = eventMgr.getEvent();
        powerDown |= e.kind == EventMgr::EventKind::WAKEUP_BUTTON;
        const int x=ReaderShell::designX(e.x), y=ReaderShell::designY(e.y);
        const bool cancelTap = e.kind == EventMgr::EventKind::TAP &&
            (modalVisible ? (x>=24 && x<734 && y>=922 && y<1010) : (x<94 && y>=48 && y<134));
        if (cancelTap && !job.cancel.load()) ReaderSelfTest::onlineUx("tap","cancel");
        if ((powerDown || cancelTap) && !job.cancel.exchange(true) && !native)
          displayBusy(label, job.progress.bytes(), true, Catalog::phase());
      }
      if (!showingLogin && !job.cancel)
        job.progress.update(native,warmShelf,esp_timer_get_time()/1000,Catalog::expectedBytes(),
          [&](Catalog::Phase phase, size_t bytes) {
            displayBusy(label,bytes,false,phase,true,native);
            modalVisible = true;
          });
      vTaskDelay(pdMS_TO_TICKS(40));
    }
  }
  eventMgr.setStayOn(false);
  if (powerDown)
    sleepAfterOperation = true;
  if (job.error || job.cancel) {
    if (job.error != stoppingNotice && !stopNetwork())
      job.error = stoppingNotice;
    else if (job.error != stoppingNotice && lowBattery)
      job.error = "Transfer interrupted. Battery critically low.";
    else if (!job.error)
      job.error = "Download cancelled.";
    verified = verifiedAccess = false;
  }
#if RR_HAS_MICROLINK
  if (!NativeTunnel::active())
    nativeWorker.releaseIfIdle();
#endif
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
  profile = Catalog::selectedProfile();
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
  if (view == View::HOME && !profile.url.empty() && (!profile.native || nativeAvailable())) {
    quickSession = true;
    browse({source()}, false, false, true);
    finishPowerRequest();
    return;
  }
  if ((view == View::HOME || view == View::QUEUE) && !queue.load(ReaderPaths::root()) && view == View::QUEUE)
    return message("Cannot read saved queue.", View::HOME);
  draw();
}
bool CatalogController::stopTunnel() {
#if RR_HAS_MICROLINK
  if (!NativeTunnel::stop()) {
    retryStopAt = esp_timer_get_time() + 1000000;
    return false;
  }
  nativeWorker.releaseIfIdle();
  retryStopAt = 0;
  return true;
#else
  return true;
#endif
}
bool CatalogController::stopNetwork() {
  if (!stopTunnel())
    return false;
  wifi.stop();
  return true;
}
void CatalogController::idle() {
  if (retryStopAt || view == View::UPLOAD || (view == View::CONFIRM && confirmation == Action::EndServer) ||
      (!wifi.running() && !NativeTunnel::active()))
    return;
  if (!stopNetwork())
    return message(stoppingNotice, view);
  wifi.useDemo(false);
  verified = verifiedAccess = false;
  draw();
}
bool CatalogController::leave(bool sleep, AppController::Ctrl next) {
  if (!stopTunnel()) {
    afterStop = next;
    message(stoppingNotice, View::HOME);
    return false;
  }
  afterStop = AppController::Ctrl::NONE;
  progressBoundary.reset();
  if (UploadSession::status().active || view == View::UPLOAD ||
      (view == View::CONFIRM && confirmation == Action::EndServer))
    stopWebServer();
  else
    wifi.stop();
  wifi.useDemo(false);
  eventMgr.setStayOn(false);
  verified = verifiedAccess = false;
  if (retainForClock && !sleep)
    return true;
  retainForClock = false;
  retryLocation = {};
  repairItem = {};
  feed = {};
  sections.reset();
  quickSession = automaticDetail = retryQuick = false;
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
  fixtureRelay = false;
  sessionKey.clear();
  hits.clear();
  return true;
}
void CatalogController::finishDisconnect() {
#if RR_HAS_MICROLINK
  nativeWorker.releaseIfIdle();
#endif
  if (UploadSession::status().active)
    stopWebServer();
  else
    wifi.stop();
  retryStopAt = 0;
  verified = verifiedAccess = false;
  eventMgr.setStayOn(false);
  if (afterStop != AppController::Ctrl::NONE) {
    appController.setController(afterStop);
    afterStop = AppController::Ctrl::NONE;
  } else {
    show(View::HOME);
  }
}
void CatalogController::pollSession() {
#if RR_HAS_MICROLINK
  if (retryStopAt) {
    if (retryStopAt > 0 && esp_timer_get_time() >= retryStopAt) {
      // One automatic retry; a still-live worker retains its netif until
      // the user retries or the next explicit transition can complete.
      retryStopAt = -1;
      if (NativeTunnel::stop())
        finishDisconnect();
    }
    return;
  }
#endif
  if (view != View::UPLOAD && !(view == View::CONFIRM && confirmation == Action::EndServer))
    return;
  auto s = UploadSession::status();
  if (!s.active) {
    if (!stopTunnel())
      return message(stoppingNotice, View::RECEIVE);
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
  retryAction = s == stoppingNotice ? Action::FinishDisconnect : retry;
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
    row(profile.url.empty() ? "Set up catalog" : "Browse books", profile.url.empty() ? "Add your HTTPS catalog" : profile.label, Action::Browse);
    if (sections) row("All catalog sections", "Search, collections and reading lists", Action::Sections);
    row("Wi-Fi", wifi.connected() ? wifi.connectedName() : "Choose a network", Action::Wifi);
    row("Private access", routeName(profile), Action::Private);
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
        (verified ? (profile.native ? "Provisioned peer address" :
                     Catalog::usedDns() ? "Hostname resolved" : "Numeric address / unused") : "Not tested"));
    txt(std::string("Private route     ") +
        (verified ? (profile.native ? "Reader Tailscale connection" :
                     Catalog::usedGateway() ? "Reached through selected gateway" : "Direct local subnet")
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
    row("Connection route", routeName(draft), Action::Private);
    row("Private HTTPS OPDS URL", draft.url.empty() ? "Enter private address" : "Address entered / hidden",
        Action::EditAddress);
    row("Certificate trust", draft.ca.empty() ? "Built-in roots" : "Private CA / USB", Action::Roots);
    row("Receive via USB", draft.native ? "Receive catalog address, peer and trust settings" :
                                          "Receive a private URL and optional CA", Action::USB);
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
    title(current.search ? "Search catalog" :
          feed.shelf == Opds::Shelf::Libraries ? "Choose a library" :
          feed.shelf == Opds::Shelf::Series ? "Choose an edition" :
          feed.shelf == Opds::Shelf::Library ? "Books" : "Catalog");
    R::button(*p, "Options", 568, 56, 166, 69);
    hit(568, 48, 166, 86, Action::Options);
    if (current.search) txt(query);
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
    R::text(*p, "Back cancels a page while it opens.", 34, 898, 665, 9);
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
    box("Connection method", routeName(draft));
    row("Home LAN", "Reach the private service on this Wi-Fi", Action::Direct);
    row("Native Tailscale", nativeAvailable() ? "Connect using this reader identity" :
                                                  "Device enrollment awaiting qualification", Action::Native);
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
      button(retryAction == Action::FinishDisconnect ? "Retry disconnect" :
             retryAction == Action::RefreshDownload || retryAction == Action::RefreshCheck ? "Refresh and retry" : "Retry",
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
  const char *screen = view == View::FEED ? (feed.rows.empty() ? "empty" :
      feed.shelf == Opds::Shelf::Libraries ? "libraries" : feed.shelf == Opds::Shelf::Series ? "editions" :
      feed.shelf == Opds::Shelf::KavitaRoot ? "sections" : "shelf") :
      view == View::DETAIL ? "details" : view == View::SAVED ? "saved" : view == View::MESSAGE ? "error" :
      view == View::HOME ? "options" : nullptr;
  if (screen) ReaderSelfTest::onlineUx("view",screen);
}
#endif
