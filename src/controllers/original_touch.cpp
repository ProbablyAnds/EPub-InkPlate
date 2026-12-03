#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
#include "controllers/original_touch.hpp"
#include "controllers/reader_overlay.hpp"
#include "controllers/reader_settings.hpp"
#include "helpers/reader_selftest.hpp"
#include "reader_paths.hpp"
#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "wire.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>

namespace {
using Kind = EventMgr::EventKind;
using Event = EventMgr::Event;
constexpr gpio_num_t irqPin = TouchScreen::INTERRUPT_PIN;
static_assert(irqPin == EInk::WAKE_UP_PIN);
enum class Source : uint8_t { Edge, Level, Fixture, ProbeStart, ProbeRead };
// Stamp raw input when the IRQ/fixture enters the queue, before a slow redisplay.
std::atomic<uint32_t> inputEpoch{};
std::atomic<uint32_t> sliderEpoch{1},deliveredSlider{};
struct Request { Source source; uint8_t packet[8]; uint32_t epoch{inputEpoch.load()}; };
struct AxisResult { uint8_t id; bool checked, fromIrq; };
QueueHandle_t requests, events, probeResults;
uint8_t probeId, probeAxis;
bool probeActive;
SemaphoreHandle_t sleepGate;
i2c_master_dev_handle_t elan;
TaskHandle_t worker;
std::atomic<uint32_t> rawPackets{}, taps{}, lightSleeps{}, lightWakes{}, fixtureTimerMs{};
std::atomic<bool> fixtureReturn{};
enum class Contact { None, Down, Hold, Swipe, Pinch, Slider, Suppressed };
Contact contact = Contact::None;
uint16_t sliderTag{};
bool cancelAfterBusy{};
bool parked;
uint16_t startX, startY, endX, endY, previousDistance;
uint16_t lastSentX{};
int64_t began, lastReport, lastDrag;
uint32_t failedReads, skippedReports, droppedEvents, physicalFrames, fixtureFrames;
uint16_t rawWidth, rawHeight;
uint32_t reportedWatermark = UINT32_MAX, reportedPhysical, reportedFixture;
bool recoveredSensor;
bool attachElan() {
  if (elan) return true;
  i2c_master_bus_handle_t bus = nullptr;
  i2c_device_config_t config{};
  config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  config.device_address = 0x15;
  config.scl_speed_hz = 100000;
  config.scl_wait_us = 500;
  return i2c_master_get_bus_handle(I2C_NUM_1, &bus) == ESP_OK &&
         i2c_master_bus_add_device(bus, &config, &elan) == ESP_OK;
}
esp_err_t readElan(uint8_t *bytes,size_t n);
bool sendCommand(const uint8_t (&command)[4]) {
  Wire::enter();
  const auto status = i2c_master_transmit(elan, command, sizeof(command), 75);
  Wire::leave();
  return status == ESP_OK;
}
bool bootResponse(uint8_t tag, uint8_t (&response)[4], unsigned timeoutMs) {
  const auto deadline = esp_timer_get_time() + int64_t(timeoutMs) * 1000;
  do {
    if (gpio_get_level(irqPin) == 0 && readElan(response, sizeof(response)) == ESP_OK && response[0] == tag) {
      if (tag != 0x55 || (response[1] == tag && response[2] == tag && response[3] == tag)) return true;
    }
    vTaskDelay(1);
  } while (esp_timer_get_time() < deadline);
  return false;
}
bool axisResolution(uint8_t code,uint16_t &value) {
  const uint8_t command[] = {0x53,code,0x00,0x00};
  uint8_t response[4]{};
  if (!sendCommand(command) || !bootResponse(0x52, response, 250)) return false;
  value = ((response[3] & 0xf0) << 4) | response[2];
  return value >= 2 && value <= 4095;
}
void holdResetAcrossPower() {
  constexpr auto enable = IOExpander::Pin::IOPIN_12;
  constexpr auto reset = IOExpander::Pin::IOPIN_10;
  using Level = IOExpander::SignalLevel;
  Wire::enter();
  io_expander_int.set_direction(enable, IOExpander::PinMode::OUTPUT);
  io_expander_int.digital_write(enable, Level::HIGH); // ELAN enable is active low.
  io_expander_int.set_direction(reset, IOExpander::PinMode::OUTPUT);
  io_expander_int.digital_write(reset, Level::LOW);
  Wire::leave();
  vTaskDelay(pdMS_TO_TICKS(200));
  Wire::enter();
  io_expander_int.digital_write(enable, Level::LOW);
  Wire::leave();
  vTaskDelay(pdMS_TO_TICKS(150)); // Keep reset asserted while the supply settles.
}
constexpr int64_t holdUs = 500000, staleUs = 4000000;

void IRAM_ATTR touchInterrupt(void *) {
  BaseType_t woken = pdFALSE;
  Request request{};
  request.source = Source::Edge;
  xQueueSendFromISR(requests, &request, &woken);
  if (woken) portYIELD_FROM_ISR();
}
void queueLevel() {
  if (gpio_get_level(irqPin) == 0 && !uxQueueMessagesWaiting(requests)) {
    Request pending{Source::Level, {}};
    xQueueSend(requests, &pending, 0);
  }
}
bool emit(Kind kind, uint16_t x=0, uint16_t y=0, uint16_t distance=0) {
  Event event{kind,x,y,distance};
  if (xQueueSend(events,&event,0) != pdTRUE) {
    ++droppedEvents;
    printf("RRTRACE touch-drop %lu\n", (unsigned long)droppedEvents);
    return false;
  }
  if (kind == Kind::TAP) ++taps;
  printf("RRTRACE touch-event %u\n", unsigned(kind));
  return true;
}
void report(const uint8_t (&bytes)[8],Source source,uint32_t epoch) {
  // ELAN two-contact report. The original 6PLUS library counts byte 7's
  // set bits and reads the first N packed points, independent of bit position.
  if (bytes[0] != 0x5a) {
    if (++skippedReports <= 4) printf("RRTRACE touch-nonreport %u\n",unsigned(bytes[0]));
    return;
  }
  ++rawPackets;
  if (source == Source::Fixture) ++fixtureFrames; else ++physicalFrames;
  uint16_t x[2]{}, y[2]{};
  const int count = std::min(2,std::popcount(bytes[7]));
  if((epoch&1u) || inputEpoch.load()!=epoch) {
    // Drain the controller through release, including samples that were still queued
    // at the end of an operation. Never replay these coordinates in its destination.
    contact=count?Contact::Suppressed:Contact::None;
    return;
  }
  if(contact==Contact::Slider && sliderTag!=sliderEpoch.load()) contact=Contact::Suppressed;
  for (int i=0; i<count; ++i) {
    const auto *p = bytes + 1 + i*3;
    x[i] = ((p[0] & 0xf0) << 4) | p[1];
    y[i] = ((p[0] & 0x0f) << 8) | p[2];
    if (!i) eventMgr.setPosition(x[i],y[i]);
    eventMgr.toUserCoord(x[i],y[i]);
  }
  const auto now = esp_timer_get_time();
  lastReport = now;
  if (!count) {
    if (contact == Contact::Down) emit(Kind::TAP,startX,startY);
    else if (contact == Contact::Swipe) emit(endX > startX ? Kind::SWIPE_RIGHT : Kind::SWIPE_LEFT);
    else if (contact == Contact::Slider) emit(Kind::SLIDER_UP,endX,endY,sliderTag);
    else if (contact != Contact::None && contact != Contact::Suppressed) emit(Kind::RELEASE);
    contact = Contact::None;
  } else if (count == 2) {
    if (contact == Contact::Slider) {emit(Kind::SLIDER_CANCEL,endX,endY,sliderTag);contact=Contact::Suppressed;}
    if (contact == Contact::Suppressed) return;
    const uint16_t distance = std::hypot(int(x[1])-x[0],int(y[1])-y[0]);
    if (contact == Contact::Pinch && distance != previousDistance)
      emit(distance > previousDistance ? Kind::PINCH_ENLARGE : Kind::PINCH_REDUCE,
           0,0,std::abs(int(distance)-previousDistance));
    previousDistance = distance;
    contact = Contact::Pinch;
  } else if (contact == Contact::None) {
    startX = endX = x[0]; startY = endY = y[0]; began = now;
    if (readerOverlay.wantsSlider(startX,startY) || readerSettings.wantsSlider(startX,startY)) {
      sliderTag=sliderEpoch.load();lastDrag=now;lastSentX=startX;
      // The only other producer is the fixture wake notification. Keep terminal
      // capacity available so a delivered down can never strand the slider at lift.
      if(uxQueueSpacesAvailable(events)>=3 && emit(Kind::SLIDER_DOWN,startX,startY,sliderTag))
        contact=Contact::Slider;
      else contact=Contact::Suppressed;
    } else contact=Contact::Down;
  } else {
    endX = x[0]; endY = y[0];
    if(contact==Contact::Slider && std::abs(int(endX)-lastSentX)>=3 &&
       now-lastDrag>=50000 && uxQueueMessagesWaiting(events)==0) {
      emit(Kind::SLIDER_MOVE,endX,endY,sliderTag);lastDrag=now;lastSentX=endX;
    }
    int dx = int(endX)-startX, dy = int(endY)-startY;
    if (contact == Contact::Down && dx*dx + dy*dy > 30*30) contact = Contact::Swipe;
  }
}
void checkGesture() {
  const auto now = esp_timer_get_time();
  if (contact == Contact::Down && now-began >= holdUs) {
    emit(Kind::HOLD,startX,startY);
    contact = Contact::Hold;
  }
  if (contact != Contact::None && contact != Contact::Slider && contact != Contact::Suppressed && now-lastReport >= staleUs) {
    // Finish a confirmed swipe even if its release edge was lost.
    if (contact == Contact::Swipe) emit(endX > startX ? Kind::SWIPE_RIGHT : Kind::SWIPE_LEFT);
    else emit(Kind::RELEASE);
    contact = Contact::None;
  }
}
esp_err_t readElan(uint8_t *bytes,size_t n) {
  Wire::enter();
  auto err = i2c_master_receive(elan,bytes,n,75);
  Wire::leave();
  return err;
}
void finishProbe(bool checked,bool irq) {
  probeActive = false;
  AxisResult result{probeId,checked,irq};
  xQueueOverwrite(probeResults,&result);
}
void startProbe(const Request &request) {
  probeId = request.packet[0]; probeAxis = request.packet[1];
  if (!ReaderPaths::fixtureProfile || !probeResults) return;
  if (contact != Contact::None || !gpio_get_level(irqPin) || uxQueueMessagesWaiting(requests) ||
      (probeAxis != 0x60 && probeAxis != 0x63)) { finishProbe(false,false); return; }
  uint8_t command[]{0x53,probeAxis,0,0};
  // No other command is outstanding, IRQ is high and no edge is queued.
  // The falling edge generated by this response goes into the ordinary ISR queue.
  probeActive = true;
  Wire::enter();
  auto status = i2c_master_transmit(elan,command,sizeof(command),75);
  Wire::leave();
  if (status != ESP_OK) finishProbe(false,false);
}
void readProbe(bool irq) {
  uint8_t response[4]{};
  const auto status = readElan(response,sizeof(response));
  const unsigned expected = probeAxis == 0x60 ? rawWidth : rawHeight;
  unsigned axis = ((response[3] & 0xf0) << 4) | response[2];
  finishProbe(status == ESP_OK && response[0] == 0x52 && axis == expected,irq);
}
void readRequest(const Request &request) {
  if (request.source == Source::ProbeStart) { startProbe(request); return; }
  if (request.source == Source::ProbeRead) {
    if (probeActive && request.packet[0] == probeId) readProbe(false);
    return;
  }
  if (probeActive && request.source == Source::Edge) { readProbe(true); return; }
  if (request.source == Source::Fixture) {
    if (ReaderPaths::fixtureProfile) report(request.packet,request.source,request.epoch);
    return;
  }
  if (request.source == Source::Level && gpio_get_level(irqPin)) return;
  uint8_t packet[8]{};
  esp_err_t status = ESP_FAIL;
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    status = readElan(packet,sizeof(packet));
    if (status == ESP_OK || gpio_get_level(irqPin)) break;
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  if (status == ESP_OK) report(packet,request.source,request.epoch);
  else {
    if (contact == Contact::Slider) emit(Kind::SLIDER_CANCEL,endX,endY,sliderTag);
    else if (contact == Contact::Hold || contact == Contact::Pinch) emit(Kind::RELEASE);
    if(contact!=Contact::None) contact=Contact::Suppressed;
    if (++failedReads <= 4 || !(failedReads % 64))
      printf("RRTRACE touch-read-error %u,%lu\n", unsigned(status),(unsigned long)failedReads);
  }
}
void inputTask(void *) {
  for (;;) {
    Request request{};
    const auto wait = contact == Contact::None ? portMAX_DELAY : pdMS_TO_TICKS(40);
    // Keep the item in the queue until we own the sleep gate. Otherwise the
    // idle task could observe two empty queues while this report awaits I²C.
    bool received = xQueuePeek(requests,&request,wait) == pdTRUE;
    xSemaphoreTake(sleepGate, portMAX_DELAY);
    if (parked) {
      xSemaphoreGive(sleepGate);
      vTaskSuspend(nullptr);
      continue;
    }
    if (received && xQueueReceive(requests,&request,0) == pdTRUE) readRequest(request);
    if((contact==Contact::Slider || contact==Contact::Suppressed) && !received) {
      queueLevel(); // Recover a pending release when its edge was missed.
      if(contact==Contact::Slider && sliderTag!=sliderEpoch.load())
        contact=Contact::Suppressed;
    }
    checkGesture();
    const auto freeStack = uxTaskGetStackHighWaterMark(nullptr);
    if (received && (reportedWatermark == UINT32_MAX || freeStack + 128 < reportedWatermark ||
                     (!reportedPhysical && physicalFrames) || (!reportedFixture && fixtureFrames) ||
                     (physicalFrames-reportedPhysical)+(fixtureFrames-reportedFixture) >= 32)) {
      reportedWatermark = freeStack;
      reportedPhysical = physicalFrames;
      reportedFixture = fixtureFrames;
      printf("RRTRACE touch-worker %lu,%lu,%lu\n",(unsigned long)freeStack,
             (unsigned long)physicalFrames,(unsigned long)fixtureFrames);
    }
    xSemaphoreGive(sleepGate);
  }
}
}
namespace OriginalTouch {
uint16_t resolutionX() { return rawWidth; }
uint16_t resolutionY() { return rawHeight; }
bool startController(bool settlePower) {
  if (settlePower) holdResetAcrossPower();
  if (touch_screen.setup(true)) return true;
  // The vendor has configured GPIO36 as an active-low interrupt, but its reset
  // path waits for a new edge. Service an already asserted hello on one local
  // power cycle without allocating a second vendor device or ISR installation.
  if (!attachElan()) return false;
  holdResetAcrossPower();
  Wire::enter();
  io_expander_int.digital_write(IOExpander::Pin::IOPIN_10, IOExpander::SignalLevel::HIGH);
  Wire::leave();
  uint8_t response[4]{};
  bool hello = bootResponse(0x55, response, 600);
  if (!hello) {
    const uint8_t reset[] = {0x77, 0x77, 0x77, 0x77};
    hello = sendCommand(reset) && bootResponse(0x55, response, 1200);
  }
  const uint8_t awake[] = {0x54, 0x58, 0x00, 0x01};
  recoveredSensor = hello && axisResolution(0x60, rawWidth) && axisResolution(0x63, rawHeight) &&
                    sendCommand(awake);
  printf("RRTRACE touch-recovery %u,%u,%u,%u\n", unsigned(hello), rawWidth, rawHeight, unsigned(recoveredSensor));
  if (!recoveredSensor) touch_screen.shutdown();
  return recoveredSensor;
}
bool setup() {
  if ((!touch_screen.is_ready() && !recoveredSensor) || !attachElan()) return false;
  if (!recoveredSensor) {
    rawWidth = touch_screen.get_x_resolution();
    rawHeight = touch_screen.get_y_resolution();
  }
  if (rawWidth < 2 || rawWidth > 4095 || rawHeight < 2 || rawHeight > 4095) {
    bool valid = false;
    for (unsigned attempt = 0; attempt < 3 && !valid; ++attempt)
      valid = axisResolution(0x60,rawWidth) && axisResolution(0x63,rawHeight);
    if (!valid) return false;
  }
  requests = xQueueCreate(32,sizeof(Request));
  events = xQueueCreate(24,sizeof(Event));
  sleepGate = xSemaphoreCreateMutex();
  if (ReaderPaths::fixtureProfile) probeResults = xQueueCreate(1,sizeof(AxisResult));
  if (!requests || !events || !sleepGate || (ReaderPaths::fixtureProfile && !probeResults)) return false;
  if (recoveredSensor) {
    const auto service = gpio_install_isr_service(0);
    if (service != ESP_OK && service != ESP_ERR_INVALID_STATE) return false;
    if (gpio_set_intr_type(irqPin, GPIO_INTR_NEGEDGE) != ESP_OK ||
        gpio_isr_handler_add(irqPin, touchInterrupt, nullptr) != ESP_OK) return false;
  }
  if (xTaskCreate(inputTask,"rr-touch",6144,nullptr,8,&worker) != pdPASS) return false;
  if (!recoveredSensor) touch_screen.set_app_isr_handler(touchInterrupt);
  queueLevel();
  printf("RRTRACE touch-ready %u,%u,%u\n",rawWidth,rawHeight,gpio_get_level(irqPin));
  return true;
}
bool waiting() { return events && uxQueueMessagesWaiting(events); }
void cancelSlider() {
  // A tag belongs to the particular visible rail. Delayed events from a previous
  // instance cannot adjust a later drawer, even when their coordinates overlap.
  inputEpoch.fetch_add(2); // Retire raw packets still queued for the old rail, preserving the busy bit.
  uint32_t old=sliderEpoch.load();
  while(!sliderEpoch.compare_exchange_weak(old,old==UINT16_MAX?1u:old+1u)) {}
  deliveredSlider=0;
}
void setBusy(bool blocked) {
  if(!sleepGate) return; // Early display initialisation precedes the touch worker.
  xSemaphoreTake(sleepGate,portMAX_DELAY);
  if(bool(inputEpoch.load()&1u)!=blocked) {
    if(!blocked) queueLevel(); // Tag a still-asserted, unread report with the old epoch.
    ++inputEpoch;
    bool wake=false;
    Event buffered{};
    while(xQueueReceive(events,&buffered,0)==pdTRUE) {
      wake|=buffered.kind==Kind::WAKEUP_BUTTON;
      if(buffered.kind==Kind::SLIDER_CANCEL && buffered.dist==0) cancelAfterBusy=true;
    }
    if(wake) {Event physical{Kind::WAKEUP_BUTTON,0,0,0};xQueueSend(events,&physical,0);}
    if(blocked) {
      cancelAfterBusy|=deliveredSlider.load()!=0;
      cancelSlider();
      if(contact!=Contact::None) contact=Contact::Suppressed;
    } else if(cancelAfterBusy) {
      emit(Kind::SLIDER_CANCEL); // Roll back a preview whose terminal report was discarded.
      cancelAfterBusy=false;
    }
  }
  xSemaphoreGive(sleepGate);
}
bool receive(Event &event,unsigned timeoutMs) {
  // A relative FreeRTOS timeout can return one tick early. Avoid starting a second
  // 15-second wait just before the dispatcher's monotonic inactivity deadline.
  const TickType_t ticks=pdMS_TO_TICKS(timeoutMs)+1;
  const TickType_t start=xTaskGetTickCount();
  TickType_t wait=ticks;
  while(events && xQueueReceive(events,&event,wait)==pdTRUE) {
    if(event.kind<Kind::SLIDER_DOWN || event.kind>Kind::SLIDER_CANCEL) return true;
    if(event.dist==0 || event.dist==sliderEpoch.load()) {
      if(event.kind==Kind::SLIDER_DOWN) deliveredSlider=event.dist;
      else if(event.kind==Kind::SLIDER_UP || event.kind==Kind::SLIDER_CANCEL) deliveredSlider=0;
      return true;
    }
    const auto elapsed=xTaskGetTickCount()-start;
    if(elapsed>=ticks) break;
    wait=ticks-elapsed;
  }
  return false;
}
bool fixtureBoundary() { return fixtureReturn.exchange(false); }
bool sleepUntilInput(int8_t minutes) {
  xSemaphoreTake(sleepGate,portMAX_DELAY);
  bool expired = false;
  queueLevel();
  if (contact == Contact::None && !uxQueueMessagesWaiting(events) && !uxQueueMessagesWaiting(requests) && gpio_get_level(irqPin)) {
    // RTC takes this active-low ELAN pin for EXT0. Leaving the digital edge ISR
    // enabled during the mux handoff queued a phantom touch on every timer wake.
    // A genuine pending report holds IRQ low until read and is sampled again on rearm.
    gpio_intr_disable(irqPin);
    queueLevel();
    const bool quiet=gpio_get_level(irqPin) && !uxQueueMessagesWaiting(requests);
    const uint32_t fixtureMs = ReaderPaths::fixtureProfile ? fixtureTimerMs.exchange(0) : 0;
    uint64_t durationUs = fixtureMs ? uint64_t(fixtureMs)*1000 : uint64_t(std::max<int>(0,minutes))*60000000;
    if (ReaderSelfTest::shortIdleSample()) durationUs=3000000;
    auto armed = esp_sleep_enable_ext0_wakeup(irqPin,0);
    auto timer = durationUs ? esp_sleep_enable_timer_wakeup(durationUs) : ESP_OK;
    if (quiet && armed == ESP_OK && timer == ESP_OK) {
      printf("RRTRACE light-enter %u\n",unsigned(minutes));
      auto result = ESP_ERR_INVALID_STATE;
      if (ReaderSelfTest::idleLightStarting(minutes,durationUs)) {
        ++lightSleeps;
        result = esp_light_sleep_start();
      }
      // A rejected sleep retains the previous wake cause. Never turn that
      // stale timer bit into a deep sleep after a new touch.
      if (result == ESP_OK) {
        ++lightWakes;
        auto causes = esp_sleep_get_wakeup_causes();
        expired = minutes>0 && !fixtureMs && (causes & BIT(ESP_SLEEP_WAKEUP_TIMER)) && !(causes & BIT(ESP_SLEEP_WAKEUP_EXT0));
        printf("RRTRACE light-wake %lu\n",(unsigned long)causes);
      } else printf("RRTRACE light-reject %u\n",unsigned(result));
    }
    if (armed == ESP_OK) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT0);
    if (durationUs && timer == ESP_OK) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    // EXT0 leaves the pad on the RTC mux. Restore the normal digital falling
    // edge ISR, then schedule a level check for a report already asserting IRQ.
    rtc_gpio_deinit(irqPin);
    gpio_set_direction(irqPin,GPIO_MODE_INPUT);
    gpio_set_intr_type(irqPin,GPIO_INTR_NEGEDGE);
    gpio_intr_enable(irqPin);
    queueLevel();
  }
  const bool released=contact==Contact::None, high=gpio_get_level(irqPin);
  const auto pendingEvents=uxQueueMessagesWaiting(events);
  const auto pendingRequests=uxQueueMessagesWaiting(requests);
  ReaderSelfTest::idleInputs(expired,released,high,pendingEvents,pendingRequests);
  expired = expired && released && high && !pendingEvents && !pendingRequests;
  xSemaphoreGive(sleepGate);
  return expired;
}
}
void EventMgr::parkTouch() {
  if (!sleepGate) return;
  gpio_intr_disable(irqPin);
  xSemaphoreTake(sleepGate,portMAX_DELAY);
  parked = true;
  xSemaphoreGive(sleepGate);
}
EventMgr::FixtureStats EventMgr::fixtureStats() const {
  return {rawPackets.load(),taps.load(),lightSleeps.load(),lightWakes.load()};
}
bool EventMgr::armFixtureLightWake(uint32_t ms) {
  if (!ReaderPaths::fixtureProfile || ms < 100 || ms > 15000) return false;
  fixtureTimerMs = ms;
  return true;
}
void EventMgr::wakeFixtureDispatcher() {
  if (!ReaderPaths::fixtureProfile || !events) return;
  fixtureReturn = true;
  Event empty{};
  xQueueSend(events,&empty,0);
}
uint32_t EventMgr::touchTaskStackMargin() const {
  return worker ? uxTaskGetStackHighWaterMark(worker) : 0;
}
bool EventMgr::fixtureRawPosition(uint16_t sx,uint16_t sy,uint16_t &x,uint16_t &y) const {
  if (!ReaderPaths::fixtureProfile || !requests || sx >= Screen::getWidth() || sy >= Screen::getHeight()) return false;
  const int w = Screen::getWidth(), h = Screen::getHeight();
  double cx = sx, cy = sy, cw = w, ch = h;
  switch (screen.getOrientation()) {
    case Screen::Orientation::RIGHT: break;
    case Screen::Orientation::LEFT: cx=w-1-sx; cy=h-1-sy; break;
    case Screen::Orientation::TOP: cx=h-1-sy; cy=sx; cw=h; ch=w; break;
    case Screen::Orientation::BOTTOM: cx=sy; cy=w-1-sx; cw=h; ch=w; break;
  }
  double rx, ry;
  if (a && divider) {
    const double det = double(a)*e-double(b)*d;
    if (!det) return false;
    const double ax = cx*divider-c, ay = cy*divider-f;
    rx = (ax*e - b*ay)/det; ry = (a*ay - ax*d)/det;
  } else {
    rx = cx*rawWidth/(cw-1);
    ry = cy*rawHeight/(ch-1);
  }
  if (!std::isfinite(rx) || !std::isfinite(ry) || rx<0 || ry<0 || rx>4095 || ry>4095) return false;
  x = std::lround(rx); y = std::lround(ry);
  return true;
}
bool EventMgr::injectFixtureContact(uint8_t contacts,uint16_t sx,uint16_t sy) {
  if(!ReaderPaths::fixtureProfile || !requests || contacts>1) return false;
  uint16_t x=0,y=0;
  if(contacts && !fixtureRawPosition(sx,sy,x,y)) return false;
  Request request{Source::Fixture,{0x5a,uint8_t(((x>>4)&0xf0)|(y>>8)),uint8_t(x),uint8_t(y),0,0,0,contacts}};
  return xQueueSend(requests,&request,pdMS_TO_TICKS(100))==pdTRUE;
}
bool EventMgr::injectFixtureTap(uint16_t sx,uint16_t sy) {
  return injectFixtureContact(1,sx,sy) && injectFixtureContact(0,0,0);
}
bool EventMgr::probeFixtureSensor(SensorProbe &observed) {
  observed = {};
  if (!ReaderPaths::fixtureProfile || !probeResults || OriginalTouch::waiting()) return false;
  const auto tapsBefore = taps.load();
  static uint8_t nextId;
  for (unsigned i=0; i<2; ++i) {
    uint8_t id = ++nextId;
    Request query{Source::ProbeStart,{id,uint8_t(i ? 0x63 : 0x60)}};
    if (!xQueueSend(requests,&query,pdMS_TO_TICKS(100))) return false;
    AxisResult result{};
    if (!xQueueReceive(probeResults,&result,pdMS_TO_TICKS(350))) {
      // Some panels provide command responses synchronously. Record fallback
      // separately: only a real IRQ consumed by the worker sets irqAxes.
      Request fallback{Source::ProbeRead,{id}};
      if (!xQueueSend(requests,&fallback,pdMS_TO_TICKS(100)) ||
          !xQueueReceive(probeResults,&result,pdMS_TO_TICKS(500))) return false;
    }
    observed.stackFree = touchTaskStackMargin();
    if (result.id != id) return false;
    if (result.fromIrq) observed.irqAxes |= 1u << i;
    if (!result.checked) return false;
    observed.checkedAxes |= 1u << i;
  }
  return taps == tapsBefore && !OriginalTouch::waiting();
}
bool EventMgr::verifyFixtureGestures() {
  if (!ReaderPaths::fixtureProfile || !requests || !events || OriginalTouch::waiting()) return false;
  const uint16_t cx = Screen::getWidth()/2, cy = Screen::getHeight()/2;
  auto frame = [&](uint8_t header,uint8_t mask,uint16_t first,uint16_t second=0) {
    Request req{Source::Fixture,{}};
    req.packet[0] = header; req.packet[7] = mask;
    for (int i=0; i<std::min(2,std::popcount(mask)); ++i) {
      uint16_t x,y;
      if (!fixtureRawPosition(i ? second : first,cy,x,y)) return false;
      auto *out = req.packet+1+3*i;
      out[0] = ((x>>4)&0xf0)|(y>>8); out[1] = x; out[2] = y;
    }
    return xQueueSend(requests,&req,pdMS_TO_TICKS(100)) == pdTRUE;
  };
  auto expect = [&](Kind expected) {
    Event e{};
    if (!xQueueReceive(events,&e,pdMS_TO_TICKS(1200)) || e.kind != expected) return false;
    if (expected == Kind::TAP || expected == Kind::HOLD)
      return std::abs(int(e.x)-cx)<=2 && std::abs(int(e.y)-cy)<=2;
    if (expected == Kind::PINCH_ENLARGE || expected == Kind::PINCH_REDUCE) return e.dist >= 35;
    return true;
  };
  auto up = [&]{ return frame(0x5a,0,cx); };
  // A physical 0x00 empty read and a 0x52 command response are not all-up.
  // The panel also packs a lone point at slot zero, even when mask bit one is set.
  if (!frame(0x5a,2,cx) || !frame(0x00,0,cx) || !frame(0x52,0,cx)) return false;
  Event early{};
  if (xQueueReceive(events,&early,pdMS_TO_TICKS(80)) || !up() || !expect(Kind::TAP)) return false;
  if (!frame(0x5a,1,cx) || !frame(0x5a,1,cx+100) || !up() || !expect(Kind::SWIPE_RIGHT)) return false;
  if (!frame(0x5a,1,cx) || !frame(0x5a,1,cx-100) || !up() || !expect(Kind::SWIPE_LEFT)) return false;
  if (!frame(0x5a,1,cx) || !expect(Kind::HOLD) || !up() || !expect(Kind::RELEASE)) return false;
  if (!frame(0x5a,3,cx-35,cx+35) || !frame(0x5a,3,cx-65,cx+65) || !expect(Kind::PINCH_ENLARGE) ||
      !frame(0x5a,3,cx-35,cx+35) || !expect(Kind::PINCH_REDUCE) || !up() || !expect(Kind::RELEASE)) return false;
  return !OriginalTouch::waiting();
}
#endif
