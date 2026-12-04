// Included in the authenticated original-6PLUS USB fixture.
#include "ribbit_lamp_observation.hpp"

class FixtureLampMonitor {
  std::atomic_bool ready{}, stop{}, done{};

  struct FailedRead {
    unsigned address{}, reg{}, status{}, timeoutMs{};
    int64_t transferUs{}, coverageUs{};
  };
  FailedRead mcpFailure{}, dacFailure{};

  static i2c_master_dev_handle_t device(uint8_t address) {
    i2c_master_dev_handle_t handle{};
    wire.init_device(address, &handle); // Same 100 kHz timing and ACK checks as the reader.
    return handle;
  }

  static bool read(i2c_master_dev_handle_t handle, uint8_t address, uint8_t reg,
                   uint8_t *data, size_t count, int64_t previousBegin, FailedRead &firstFailure) {
    const auto began = esp_timer_get_time();
    const int timeout = FixtureLampObservation::transferTimeoutMs(previousBegin, began, portTICK_PERIOD_MS);
    const auto status = i2c_master_transmit_receive(handle, &reg, 1, data, count, timeout);
    if (status == ESP_OK) return true;
    const auto ended = esp_timer_get_time();
    if (!firstFailure.address)
      firstFailure = {address, reg, unsigned(status), unsigned(timeout), ended - began, ended - previousBegin};
    return false;
  }

  static void poll(void *arg) {
    auto &monitor = *static_cast<FixtureLampMonitor *>(arg);
    static const auto mcp = device(0x20), dac = device(0x2e);
    int64_t previousBegin = -1;
    for (;;) {
      const bool final = monitor.stop.load();
      uint8_t pins[2]{}, wiper{};
      auto tick = xTaskGetTickCount();
      const auto begin = esp_timer_get_time();
      const auto coverageStart = previousBegin < 0 ? begin : previousBegin;
      // The vendor holds Wire::mutex throughout the raster. These independent,
      // read-only, addressed transactions use the IDF master's own bus lock.
      // GPIOA/B are consecutive; never read the PMIC's clear-on-read faults.
      const bool valid = read(mcp, 0x20, 0x12, pins, 2, coverageStart, monitor.mcpFailure) &&
                         (!(pins[1] & 0x08) || read(dac, 0x2e, 0, &wiper, 1, coverageStart, monitor.dacFailure));
      monitor.observed.sample(begin, esp_timer_get_time(), valid, pins[0], pins[1], wiper);
      previousBegin = begin;
      monitor.ready.store(true);
      if (final) break;
      // A slow transaction consumes its period. Rebase on this actual start
      // each time so missed ticks never produce a backlog of catch-up reads.
      xTaskDelayUntil(&tick, 1);
    }
    monitor.done.store(true);
    vTaskDelete(nullptr);
  }

public:
  FixtureLampObservation observed;

  bool start() {
    const auto otherCore = xPortGetCoreID() == 0 ? 1 : 0;
    if (xTaskCreatePinnedToCore(poll, "rr-lamp-sample", 3072, this, 4, nullptr, otherCore) != pdPASS) return false;
    while (!ready.load()) vTaskDelay(1);
    return true;
  }

  void finish() {
    stop.store(true);
    while (!done.load()) vTaskDelay(1);
  }

  void report(const char *step, bool pass, unsigned target, unsigned full, unsigned partial) const {
    const auto &v = observed;
    // Printing on the polling task could disturb the very interval being measured.
    // Keep the first real driver error per endpoint. Every invalid sample fails the verdict.
    for (const auto &failure : {mcpFailure, dacFailure}) {
      if (failure.address)
        std::printf("\nRRTRACE lamp-read %u,%u,%u,%u,%lld,%lld\n", failure.address, failure.reg,
                    failure.status, failure.timeoutMs, static_cast<long long>(failure.transferUs),
                    static_cast<long long>(failure.coverageUs));
    }
    char values[80];
    snprintf(values, sizeof(values), "%u,%d,%d,%d,%d,%u,%u,%u,%u,%lld,%u,%u,%u,%u",
             target, v.first, v.last, v.minimum, v.maximum, v.reads, v.powered, v.windows,
             v.shortest, static_cast<long long>(v.gapUs), v.errors, v.disabled, full, partial);
    event(step, pass ? "PASS" : "FAIL", values);
  }
};

bool qualifyLampWave(const char *step, const FixtureLampMonitor &monitor, unsigned target,
                     unsigned full, unsigned partial, bool callerOK) {
  const bool pass = callerOK && monitor.observed.stable(target, full, partial);
  monitor.report(step, pass, target, full, partial);
  return pass;
}

bool captureWait{};
uint8_t *waitFrame{};

uint32_t feedbackUpdates() {
  return screen.completedFullUpdates()+screen.completedPartialUpdates();
}

void deliverContact(const char *failure) {
  const int64_t until=esp_timer_get_time()+1800000;
  while (!OriginalTouch::waiting() && esp_timer_get_time()<until) vTaskDelay(1);
  if (!OriginalTouch::waiting()) bootFailure(failure);
  eventMgr.loop();
  appController.finishTransitions();
}

void feedbackTap(int x,int y) {
  if (!eventMgr.injectFixtureTap(ReaderShell::x(x),ReaderShell::y(y))) bootFailure("feedback-tap-inject");
  deliverContact("feedback-fresh-tap");
}

bool savedFixtureLight(unsigned target) {
  int8_t stored=-1, saved=0;
  return config.get(Config::Ident::FRONT_LIGHT,&stored) && config.get(Config::Ident::FRONT_LIGHT_SAVED,&saved) &&
         saved==1 && stored==int(target) && backLit.requestedLevel()==target;
}

void menuLightControl() {
  constexpr unsigned target=55, low=20;
  const auto full=screen.completedFullUpdates(), partial=screen.completedPartialUpdates();
  FixtureLampMonitor monitor;
  if (!ownsDirectory() || !savedFixtureLight(target) || !monitor.start()) bootFailure("menu-light-control");
  // Calibrate the observer with an actual change between equal endpoints, at idle.
  // This temporarily changes only the hardware. The saved fixture value stays at 55.
  backLit.setLevel(low);
  vTaskDelay(pdMS_TO_TICKS(100));
  backLit.setLevel(target);
  vTaskDelay(pdMS_TO_TICKS(50));
  monitor.finish();
  const unsigned newFull=screen.completedFullUpdates()-full, newPartial=screen.completedPartialUpdates()-partial;
  const bool pass=monitor.observed.sawIdleDip(target,low) && !newFull && !newPartial && savedFixtureLight(target);
  monitor.report("menu-light-control",pass,target,newFull,newPartial);
  if (!pass) returnToOwner();
  // Start the first menu with the selected high level settled after the control.
  vTaskDelay(pdMS_TO_TICKS(2000));
}

enum class LampMenu { Drawer, Library, Display, All, Power };
struct LampMenuVisit { const char *name; int x, y; LampMenu destination; };

constexpr LampMenuVisit displayRoute[] = {
  {"back",48,75,LampMenu::Drawer}, {"library",48,75,LampMenu::Library},
  {"drawer",665,976,LampMenu::Drawer}, {"display",600,310,LampMenu::Display}
};
constexpr LampMenuVisit powerRoute[] = {
  {"all",400,890,LampMenu::All}, {"power",400,375,LampMenu::Power},
  {"power-back",48,75,LampMenu::All}, {"library",48,75,LampMenu::Library},
  {"drawer",665,976,LampMenu::Drawer}, {"display",600,310,LampMenu::Display}
};

template <size_t N>
void menuLightNavigation(const char *modeName, unsigned target, const LampMenuVisit (&route)[N]) {
  uint32_t allSettingsPage = 0;
  const auto resolution = screen.getPixelResolution();
  for (const auto &visit : route) {
    char step[36];
    snprintf(step,sizeof(step),"menu-light-%s-%s",modeName,visit.name);
    FixtureLampMonitor monitor;
    const auto full=screen.completedFullUpdates(), partial=screen.completedPartialUpdates();
    if (!savedFixtureLight(target) || !monitor.start()) bootFailure(step);
    feedbackTap(visit.x,visit.y); // Real touch worker, event loop and controller transitions.
    monitor.finish();
    const auto view=appController.current();
    const bool settings = view == AppController::Ctrl::SETTINGS;
    bool destination = false;
    switch (visit.destination) {
    case LampMenu::Library: destination = view == AppController::Ctrl::DIR && booksDirController.showingShelf(); break;
    case LampMenu::Drawer: destination = settings && readerSettings.showingDrawer(); break;
    case LampMenu::Display:
      destination = settings && readerSettings.wantsSlider(ReaderShell::x(225),ReaderShell::y(225));
      break;
    case LampMenu::Power: destination = view == AppController::Ctrl::SYSTEM && devicePages.powerPage(); break;
    case LampMenu::All: {
      // Only All Settings opens Power from this row. Its Back destination must
      // reproduce the first rendered menu body, excluding the clock and battery.
      const auto body = screen.pageFingerprint();
      if (!allSettingsPage) allSettingsPage = body;
      destination = settings && !readerSettings.showingDrawer() && body && body == allSettingsPage;
      break;
    }
    }
    const bool valid = destination && screen.getPixelResolution() == resolution && screen.lastUpdateSucceeded() &&
                       savedFixtureLight(target) && radioOff();
    if (!qualifyLampWave(step,monitor,target,screen.completedFullUpdates()-full,
                         screen.completedPartialUpdates()-partial,valid)) returnToOwner();
  }
}

void sliderTrial(const char *step,int left,int y,int span,int desired,const char *guardStep=nullptr) {
  auto place=[&](int level) {return ReaderShell::x(left+(level*span+31)/63);};
  const auto sy=ReaderShell::y(y);
  const auto before=backLit.requestedLevel();
  if (before==desired) bootFailure("feedback-slider-baseline");
  const auto fullBefore=screen.completedFullUpdates(), partialBefore=screen.completedPartialUpdates();
  if (guardStep && (before<=desired || !PanelFrontlight::matches(before))) bootFailure(guardStep);
  const auto updates=feedbackUpdates();
  if (!eventMgr.injectFixtureContact(1,place(before),sy)) bootFailure(step);
  deliverContact(step);
  for (int i=0;i<24;++i) {
    if (!eventMgr.injectFixtureContact(1,place(before)+(i%2),sy)) bootFailure(step);
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (!eventMgr.injectFixtureContact(1,place(desired),sy)) bootFailure(step);
  const auto deadline=esp_timer_get_time()+2000000;
  while (backLit.requestedLevel()!=desired && esp_timer_get_time()<deadline) {
    if (OriginalTouch::waiting()) deliverContact(step); else vTaskDelay(1);
  }
  if (backLit.requestedLevel()!=desired || feedbackUpdates()!=updates) bootFailure(step);
  FixtureLampMonitor release;
  if (guardStep && (!PanelFrontlight::matches(desired) || !release.start())) bootFailure(guardStep);
  if (!eventMgr.injectFixtureContact(0,0,0)) bootFailure(step);
  deliverContact(step);
  if (guardStep) release.finish();
  int8_t stored=-1;
  if (!config.get(Config::Ident::FRONT_LIGHT,&stored) || stored!=desired ||
      backLit.requestedLevel()!=desired || feedbackUpdates()!=updates+1) bootFailure(step);
  EventMgr::Event unexpected{};
  if (OriginalTouch::receive(unexpected,120)) bootFailure(step);
  char value[40]; snprintf(value,sizeof(value),"%u,%d,24,0,1",unsigned(before),desired);
  event(step,"PASS",value);
  if (guardStep) {
    const bool mono=screen.getPixelResolution()==Screen::PixelResolution::ONE_BIT;
    const unsigned full=screen.completedFullUpdates()-fullBefore, partial=screen.completedPartialUpdates()-partialBefore;
    const bool frame = screen.lastUpdateSucceeded() && full==unsigned(!mono) && partial==unsigned(mono);
    if (!qualifyLampWave(guardStep,release,desired,full,partial,frame)) returnToOwner();
  }
}

struct BusyBurst {
  ReaderBusy::Action action;
  std::atomic_bool done{},ok{};
  unsigned sent{};
};
void contactDuringWaveform(void *arg) {
  auto &burst=*static_cast<BusyBurst *>(arg);
  const auto deadline=esp_timer_get_time()+8000000;
  while ((!ReaderBusy::active() || ReaderBusy::action()!=burst.action) && esp_timer_get_time()<deadline) vTaskDelay(1);
  bool ok=ReaderBusy::active() && ReaderBusy::action()==burst.action;
  for (int i=0;ok && i<8;++i) {
    // Back and bottom navigation would both leave the visible screen if replayed.
    ok=ReaderBusy::active() && eventMgr.injectFixtureTap(i%2?49:665,i%2?76:975);
    if (ok) burst.sent+=2;
    vTaskDelay(pdMS_TO_TICKS(12));
  }
  if (ok) {ok=ReaderBusy::active() && eventMgr.injectFixtureContact(1,48,73); if(ok) ++burst.sent;}
  while (ReaderBusy::active() && esp_timer_get_time()<deadline) vTaskDelay(1);
  ok=ok && !ReaderBusy::active() && eventMgr.injectFixtureContact(0,0,0);
  if(ok) ++burst.sent;
  burst.ok.store(ok);burst.done.store(true);
  vTaskDelete(nullptr);
}
void busyTrial(const char *step,ReaderBusy::Action action,int x,int y) {
  const auto before=ReaderBusy::presentations();
  const auto taps=eventMgr.fixtureStats().taps;
  BusyBurst burst{action};
  if (xTaskCreate(contactDuringWaveform,"rr-busy-input",3072,&burst,4,nullptr)!=pdPASS) bootFailure("feedback-producer");
  feedbackTap(x,y);
  const auto deadline=esp_timer_get_time()+10000000;
  while (!burst.done && esp_timer_get_time()<deadline) vTaskDelay(1);
  if (!burst.done || !burst.ok || burst.sent!=18 || ReaderBusy::active() || ReaderBusy::presentations()!=before+1)
    bootFailure(step);
  EventMgr::Event unexpected{};
  if (OriginalTouch::receive(unexpected,160) || eventMgr.fixtureStats().taps!=taps+1) bootFailure(step);
  event(step,"PASS","18,0,1");
}

void qualifyFeedback() {
  if (!ownsDirectory() || !radioOff()) bootFailure("feedback-profile");
  reachShelf();
  feedbackTap(665,976);
  if (!readerSettings.showingDrawer()) bootFailure("feedback-drawer");
  sliderTrial("slider-drawer",327,486,311,24);
  feedbackTap(49,75);
  if (appController.current()!=AppController::Ctrl::DIR) bootFailure("feedback-drawer-back");
  feedbackTap(665,976);
  captureWait=true;
  busyTrial("refresh-input",ReaderBusy::Action::Refresh,360,315);
  captureWait=false;
  if (!waitFrame || !booksDirController.showingShelf() || appController.current()!=AppController::Ctrl::DIR)
    bootFailure("feedback-wait-frame");
  ReaderTrace::captureFixtureScreen("busy-wait",waitFrame);
  heap_caps_free(waitFrame);waitFrame=nullptr;
  feedbackTap(665,976);
  if (!readerSettings.showingDrawer() || screen.getPixelResolution()!=Screen::PixelResolution::ONE_BIT)
    bootFailure("feedback-level46-setup");
  sliderTrial("slider-menu-46",327,486,311,46);
  menuLightNavigation("46",46,powerRoute);
  sliderTrial("slider-menu-restore",28,225,701,24);
  if (!readerSettings.wantsSlider(225,225)) bootFailure("feedback-display");
  busyTrial("grayscale-input",ReaderBusy::Action::Display,550,638);
  if (screen.getPixelResolution()!=Screen::PixelResolution::THREE_BITS || !readerSettings.wantsSlider(225,225))
    bootFailure("feedback-grayscale");
  sliderTrial("slider-display",28,225,701,55);
  menuLightControl();
  menuLightNavigation("gray",55,displayRoute);
  sliderTrial("slider-gray-drop",28,225,701,32,"guard-gray-drop");
  sliderTrial("slider-peak",28,225,701,63);
  busyTrial("mono-input",ReaderBusy::Action::Display,176,638);
  if (screen.getPixelResolution()!=Screen::PixelResolution::ONE_BIT) bootFailure("feedback-mono");
  menuLightNavigation("mono",63,displayRoute);
  feedbackTap(48,75);
  if (!readerSettings.showingDrawer() || backLit.requestedLevel()!=63) bootFailure("feedback-display-back");
  feedbackTap(48,75);
  if (!booksDirController.openShelfBook("rr-b.epub")) bootFailure("feedback-reader-open");
  appController.finishTransitions();
  if (!waitPages() || !fixtureBookOpen()) bootFailure("feedback-reader-page");
  feedbackTap(379,512);feedbackTap(658,886);
  if (!readerOverlay.lightVisible()) bootFailure("feedback-reader-light");
  sliderTrial("slider-reader",411,726,294,20,"guard-mono-drop");
  feedbackTap(88,885);
  if (appController.current()!=AppController::Ctrl::DIR || backLit.requestedLevel()!=20)
    bootFailure("feedback-reader-back");
  event("feedback-fresh-back","PASS","3");
  returnToOwner();
}
