// Included in the authenticated, disposable original-6PLUS USB fixture.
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

void sliderTrial(const char *step,int left,int y,int span,int desired,const char *guardStep=nullptr) {
  auto place=[&](int level) {return ReaderShell::x(left+(level*span+31)/63);};
  const auto sy=ReaderShell::y(y);
  const auto before=backLit.requestedLevel();
  if (before==desired) bootFailure("feedback-slider-baseline");
  const auto guardBefore=PanelFrontlight::lastGuard.sequence;
  const auto fullBefore=screen.completedFullUpdates(), partialBefore=screen.completedPartialUpdates();
  if (guardStep && (before<=PanelFrontlight::steadyLevel || desired>PanelFrontlight::steadyLevel ||
                    !PanelFrontlight::matches(before))) bootFailure(guardStep);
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
  if (guardStep && !PanelFrontlight::matches(desired)) bootFailure(guardStep);
  if (!eventMgr.injectFixtureContact(0,0,0)) bootFailure(step);
  deliverContact(step);
  int8_t stored=-1;
  if (!config.get(Config::Ident::FRONT_LIGHT,&stored) || stored!=desired ||
      backLit.requestedLevel()!=desired || feedbackUpdates()!=updates+1) bootFailure(step);
  EventMgr::Event unexpected{};
  if (OriginalTouch::receive(unexpected,120)) bootFailure(step);
  char value[40]; snprintf(value,sizeof(value),"%u,%d,24,0,1",unsigned(before),desired);
  event(step,"PASS",value);
  if (guardStep) {
    const auto &guard=PanelFrontlight::lastGuard;
    const bool mono=screen.getPixelResolution()==Screen::PixelResolution::ONE_BIT;
    const unsigned full=screen.completedFullUpdates()-fullBefore, partial=screen.completedPartialUpdates()-partialBefore;
    if (!screen.lastUpdateSucceeded() || guard.sequence!=guardBefore+1 || guard.level!=PanelFrontlight::refreshLevel ||
        guard.heldMs<PanelFrontlight::settleMs || full!=unsigned(!mono) || partial!=unsigned(mono) ||
        !PanelFrontlight::matches(desired)) bootFailure(guardStep);
    snprintf(value,sizeof(value),"%u,%d,%u,%lu,%u,%u,1",unsigned(before),desired,unsigned(guard.level),
             static_cast<unsigned long>(guard.heldMs),full,partial);
    event(guardStep,"PASS",value);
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
  feedbackTap(665,976);feedbackTap(600,310);
  if (!readerSettings.wantsSlider(225,225)) bootFailure("feedback-display");
  busyTrial("grayscale-input",ReaderBusy::Action::Display,550,638);
  if (screen.getPixelResolution()!=Screen::PixelResolution::THREE_BITS || !readerSettings.wantsSlider(225,225))
    bootFailure("feedback-grayscale");
  sliderTrial("slider-display",28,225,701,55);
  sliderTrial("slider-gray-drop",28,225,701,32,"guard-gray-drop");
  sliderTrial("slider-peak",28,225,701,63);
  busyTrial("mono-input",ReaderBusy::Action::Display,176,638);
  if (screen.getPixelResolution()!=Screen::PixelResolution::ONE_BIT) bootFailure("feedback-mono");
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
