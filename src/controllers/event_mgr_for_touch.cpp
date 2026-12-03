// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.
//
//
// Touch Screen calibration algorithm from: https://www.embedded.com/how-to-calibrate-touch-screens
//

#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK

  #if INKPLATE_6PLUS
    #include "helpers/reader_busy.hpp"
  #endif

  #define __EVENT_MGR__ 1
  #include "controllers/event_mgr.hpp"

  #include <cmath>
  #include <iostream>

  #include "config.hpp"
  #include "controllers/app_controller.hpp"
  #include "controllers/catalog_controller.hpp"
  #include "helpers/goto_deep_sleep.hpp"
  #include "logging.hpp"
  #include "models/page_locs.hpp"
  #include "viewers/page.hpp"

  const char *EventMgr::eventStr[13] = { "NONE",         "TAP",         "HOLD",
                                        "SWIPE_LEFT",   "SWIPE_RIGHT", "PINCH_ENLARGE",
                                        "PINCH_REDUCE", "RELEASE",     "WAKEUP_BUTTON", "SLIDER_DOWN", "SLIDER_MOVE",
                                        "SLIDER_UP", "SLIDER_CANCEL" };

  #define U16(v) static_cast<uint16_t>(v)

  #include "driver/gpio.h"
  #include "freertos/FreeRTOS.h"
  #include "freertos/queue.h"
  #include "freertos/task.h"

  #include "inkplate_platform.hpp"
  #include "viewers/msg_viewer.hpp"
  #include "viewers/screen_saver.hpp"
  #include "wire.hpp"

  #if INKPLATE_6FLICK
    #include "touch_screen_cypress.hpp"
  #else
    #include "touch_screen_elan.hpp"
  #endif

  #include "logging.hpp"

  #if INKPLATE_6PLUS
    #include "controllers/original_touch.hpp"
    #include "controllers/reader_overlay.hpp"
    #include "controllers/book_controller.hpp"
    #include "controllers/books_dir_controller.hpp"
    #include "controllers/device_pages.hpp"
    #include "helpers/reader_battery.hpp"
    #include "helpers/reader_selftest.hpp"
    #include "reader_trace.hpp"
    #include "viewers/reader_shell.hpp"
    #include "esp_timer.h"
    namespace {
    bool batteryBanner{}, criticalMessage{};
    void restoreAfterPowerMessage() {
      const auto view=appController.current();
      if (view==AppController::Ctrl::BOOK && bookController.activeBook()) {
        readerOverlay.reset();
        bookController.redrawCurrent(true);
      } else if (view==AppController::Ctrl::SYSTEM && devicePages.powerPage()) devicePages.enter();
      else if (view==AppController::Ctrl::DIR) booksDirController.enter();
      else { appController.setController(AppController::Ctrl::DIR); appController.finishTransitions(); }
    }
    bool powerEvent(const EventMgr::Event &event) {
      auto &policy=ReaderBattery::policy;
      if (!policy.qualified()) return false;
      if (ReaderBattery::pollCritical()) {
        if (!criticalMessage) {
          MsgViewer::show(MsgViewer::MsgType::ALERT,false,true,"Battery critically low",
                          "Stopping transfers and saving your place before sleeping.");
          criticalMessage=true;
          batteryBanner=false;
        }
        policy.attemptSleep(CardWriter::busy(),[] {return prepareReaderShutdown(true);},[] {
          ReaderTrace::mark(ReaderTrace::Point::Sleep,0);
          inkplate_platform.deep_sleep(EInk::WAKE_UP_PIN,0);
        });
        return true;
      }
      if (criticalMessage || (batteryBanner && !policy.warning())) {
        criticalMessage=batteryBanner=false;
        restoreAfterPowerMessage();
        return true;
      }
      if (batteryBanner) {
        if (event.kind==EventMgr::EventKind::NONE) return false;
        const int x=ReaderShell::designX(event.x),y=ReaderShell::designY(event.y);
        const bool tapOnBanner=event.kind==EventMgr::EventKind::TAP && x>=28 && x<730 && y>=816 && y<912;
        if (tapOnBanner && !(x>=576 && x<716 && y>=827 && y<899)) return true;
        policy.dismiss();
        batteryBanner=false;
        restoreAfterPowerMessage();
        return tapOnBanner;
      }
      if (!policy.warning() || event.kind!=EventMgr::EventKind::NONE) return false;
      const bool cleanReader=appController.current()==AppController::Ctrl::BOOK && !readerOverlay.visible() &&
                             !bookController.pendingPreparation() && bookController.activeBook();
      const bool powerPage=appController.current()==AppController::Ctrl::SYSTEM && devicePages.powerPage();
      if (!cleanReader && !powerPage) return false;
      const bool saved=policy.saveWarning([] {return bookController.checkpoint();});
      auto page=Page::Make(appFonts);
      if (!page) return false;
      using namespace ReaderShell;
      page->start(Page::Format{});
      box(*page,28,816,702,96,true);
      text(*page,"Battery low. Connect power soon.",44,853,524,10);
      if (!saved || cleanReader)
        text(*page,saved?"Your place is saved.":"Check the card to save your place.",44,890,524,8);
      button(*page,"Dismiss",576,827,140,72);
      page->paint(false,true);
      batteryBanner=true;
      return true;
    }
    }
  #else
  static QueueHandle_t touchscreenIsrQueue   = NULL;
  static QueueHandle_t touchscreenEventQueue = NULL;

  static void IRAM_ATTR touchscreenIsrHandler(void *arg) {
    uint32_t gpioNum = (uint32_t)arg;
    xQueueSendFromISR(touchscreenIsrQueue, &gpioNum, NULL);
  }

  #define DISTANCE (sqrt(pow(xEnd - xStart, 2) + pow(yEnd - yStart, 2)))
  #define DISTANCE2 (sqrt(pow(x[1] - x[0], 2) + pow(y[1] - y[0], 2)))

  void getEventTask(void *param) {
    static constexpr char const *TAG = "GetEventTask";

    const uint32_t               maxDelayMs        = 4E3;  // 10 seconds
    const uint16_t               distanceThreshold = 30;   // treshold distance in pixels

    enum class State : uint8_t { NONE, WAIT_NEXT, HOLDING, SWIPING, PINCHING };

    EventMgr::Event             event;

    TouchScreen::TouchPositions x, y;

    uint16_t                    xStart = 0, yStart = 0, xEnd = 0, yEnd = 0, lastDist = 0;

    uint32_t                    ioNum;
    uint8_t                     count;

    State                       state  = State::NONE;
    bool                        timeout = false;

    // while (true) {
    //   xQueueReceive(touchscreenIsrQueue, &ioNum, portMAX_DELAY);
    //   count = touch_screen.getPosition(x, y);
    //   LOG_I("Got: {}, [{}, {}] [{}, {}]", count, x[0], y[0], x[1], y[1]);
    // }

    while (true) {
      event = { .kind = EventMgr::EventKind::NONE, .x = 0, .y = 0, .dist = 0 };

      LOG_D("State: {}", uint8_t(state));

      switch (state) {
      case State::NONE:
        xQueueReceive(touchscreenIsrQueue, &ioNum, portMAX_DELAY);
        count = touch_screen.get_position(x, y);
        if (timeout) {
          timeout = false;
        } else if (count == 1) {
          state = State::WAIT_NEXT;
          eventMgr.setPosition(x[0], y[0]);
          eventMgr.toUserCoord(x[0], y[0]);
          xStart = x[0];
          yStart = y[0];
        } else if (count == 2) {
          eventMgr.toUserCoord(x[0], y[0]);
          eventMgr.toUserCoord(x[1], y[1]);
          event.dist = lastDist = DISTANCE2;
          state                 = State::PINCHING;
        }
        // else if (count == 0) {
        //   event.kind = EventMgr::EventKind::WAKEUP_BUTTON;
        // }
        break;

      case State::WAIT_NEXT:
        if (xQueueReceive(touchscreenIsrQueue, &ioNum, 500 / portTICK_PERIOD_MS)) {
          count = touch_screen.get_position(x, y);
          if (count == 0) {
            state      = State::NONE;
            event.kind = EventMgr::EventKind::TAP;
            event.x    = xStart;
            event.y    = yStart;
          } else if (count == 1) {
            eventMgr.setPosition(x[0], y[0]);
            eventMgr.toUserCoord(x[0], y[0]);
            xEnd = x[0];
            yEnd = y[0];
            if (DISTANCE > distanceThreshold) {
              state = State::SWIPING;
            }
          } else if (count == 2) {
            eventMgr.toUserCoord(x[0], y[0]);
            eventMgr.toUserCoord(x[1], y[1]);
            event.dist = lastDist = DISTANCE2;
            state                 = State::PINCHING;
          }
        } else {
          state      = State::HOLDING;
          event.kind = EventMgr::EventKind::HOLD;
          event.x    = xStart;
          event.y    = yStart;
        }
        break;

      case State::HOLDING:
        ESP::delay_microseconds(1000);
        if (xQueueReceive(touchscreenIsrQueue, &ioNum, maxDelayMs / portTICK_PERIOD_MS)) {
          count = touch_screen.get_position(x, y);
          if (count == 0) {
            event.kind = EventMgr::EventKind::RELEASE;
            state      = State::NONE;
          }
        } else {   // timeout
          event.kind = EventMgr::EventKind::RELEASE;
          state      = State::NONE;
          timeout    = true;
        }
        break;

      case State::SWIPING:
        if (xQueueReceive(touchscreenIsrQueue, &ioNum, maxDelayMs / portTICK_PERIOD_MS)) {
          count = touch_screen.get_position(x, y);
          if (count == 0) {
            event.kind =
              (xStart < xEnd) ? EventMgr::EventKind::SWIPE_RIGHT : EventMgr::EventKind::SWIPE_LEFT;
            state = State::NONE;
          }
          if (count == 1) {
            eventMgr.setPosition(x[0], y[0]);
            eventMgr.toUserCoord(x[0], y[0]);
            xEnd = x[0];
            yEnd = y[0];
          } else if (count == 2) {
            eventMgr.toUserCoord(x[0], y[0]);
            eventMgr.toUserCoord(x[1], y[1]);
            event.dist = lastDist = DISTANCE2;
            state                 = State::PINCHING;
          }
        } else {   // timeout
          event.kind =
            (xStart < xEnd) ? EventMgr::EventKind::SWIPE_RIGHT : EventMgr::EventKind::SWIPE_LEFT;
          state   = State::NONE;
          timeout = true;
        }
        break;

      case State::PINCHING:
        if (xQueueReceive(touchscreenIsrQueue, &ioNum, maxDelayMs / portTICK_PERIOD_MS)) {
          count = touch_screen.get_position(x, y);
          if (count == 0) {
            event.kind = EventMgr::EventKind::RELEASE;
            state      = State::NONE;
          } else if (count == 2) {
            eventMgr.toUserCoord(x[0], y[0]);
            eventMgr.toUserCoord(x[1], y[1]);
            uint16_t thisDist    = DISTANCE2;
            uint16_t newDistDiff = abs(lastDist - thisDist);
            LOG_D("Distance diffs: {} {}", lastDist, newDistDiff);
            if (newDistDiff != 0) {
              event.kind = (lastDist < thisDist) ? EventMgr::EventKind::PINCH_ENLARGE
                                               : EventMgr::EventKind::PINCH_REDUCE;
              event.dist = newDistDiff;
              lastDist   = thisDist;
            }
          }
        } else {
          event.kind = EventMgr::EventKind::RELEASE;
          state      = State::NONE;
          timeout    = true;
        }
        break;
      }

      if (event.kind != EventMgr::EventKind::NONE) {
        LOG_D("Input Event {} [{}, {}] ({})...", EventMgr::eventStr[int(event.kind)], event.x,
              event.y, event.dist);
        xQueueSend(touchscreenEventQueue, &event, 0);
        taskYIELD();
      }
    }
  }

  #endif

  auto EventMgr::setOrientation(Screen::Orientation orient) -> void {}

  auto EventMgr::someEventWaiting() -> bool {
    #if INKPLATE_6PLUS
      return OriginalTouch::waiting();
    #else
      return uxQueueMessagesWaiting(touchscreenEventQueue) > 0;
    #endif
  }

  const EventMgr::Event &EventMgr::getEvent() {
    static Event event;
    #if INKPLATE_6PLUS
      unsigned wait=readerOverlay.waitMs();
      if (CardWriter::powerPaused()) wait=std::min(300U,wait);
      else if (ReaderBattery::policy.qualified()) wait=std::min(10000U,wait);
      if(appController.current()==AppController::Ctrl::BOOK && bookController.pendingPreparation()) wait=200;
      if (appController.current()==AppController::Ctrl::CATALOG) wait=std::min(2000U,wait);
      if (!OriginalTouch::receive(event,wait)) event = {};
    #else
    if (!xQueueReceive(touchscreenEventQueue, &event, pdMS_TO_TICKS(15E3))) {
      event.kind = EventKind::NONE;
    }
    #endif
    return event;
  }

  auto EventMgr::showCalibration() -> void {
    auto page = Page::Make(appFonts);

    switch (screen.getOrientation()) {
    case Screen::Orientation::BOTTOM:
      LOG_D("Bottom...");
      calibPoint = { .x = { U16(Screen::getWidth() - 100), U16(Screen::getWidth() / 2), 100 },
                     .y = { 100, U16(Screen::getHeight() - 100), U16(Screen::getHeight() / 2) } };
      break;

    case Screen::Orientation::TOP:
      LOG_D("Top...");
      calibPoint = { .x = { 100, U16(Screen::getWidth() / 2), U16(Screen::getWidth() - 100) },
                     .y = { U16(Screen::getHeight() - 100), 100, U16(Screen::getHeight() / 2) } };
      break;

    case Screen::Orientation::LEFT:
      LOG_D("Left...");
      calibPoint = { .x = { U16(Screen::getWidth() - 100), 100, U16(Screen::getWidth() / 2) },
                     .y = { U16(Screen::getHeight() - 100), U16(Screen::getHeight() / 2), 100 } };
      break;

    case Screen::Orientation::RIGHT:
      LOG_D("Right...");
      calibPoint = { .x = { 100, U16(Screen::getWidth() - 100), U16(Screen::getWidth() / 2) },
                     .y = { 100, U16(Screen::getHeight() / 2), U16(Screen::getHeight() - 100) } };
      break;
    }

    auto crossHair = [&page](uint16_t x, uint16_t y) {
                       page->putHighlight(Dim(41, 3), Pos(x - 20, y - 1));
                       page->putHighlight(Dim(43, 5), Pos(x - 21, y - 2));
                       page->putHighlight(Dim(45, 7), Pos(x - 22, y - 3));

                       page->putHighlight(Dim(3, 41), Pos(x - 1, y - 20));
                       page->putHighlight(Dim(5, 43), Pos(x - 2, y - 21));
                       page->putHighlight(Dim(7, 45), Pos(x - 3, y - 22));
                     };

    for (int i = 0; i < 3; ++i) crossHair(calibPoint.x[i], calibPoint.y[i]);

    Page::Format fmt = {
      .fontSize     = 11,
      .marginLeft   = 5,
      .marginRight  = 5,
      .screenLeft   = 20,
      .screenRight  = 20,
      .screenTop    = 0,
      .screenBottom = 0,
      .align        = HAlign::CENTER,
    };

    page->putStrAt("Touch Sensor Calibration",
                   Pos(Screen::getWidth() >> 1, (Screen::getHeight() >> 1) - 150), fmt);
    page->putStrAt("Please TAP once on each crosshair to calibrate.",
                   Pos(Screen::getWidth() >> 1, (Screen::getHeight() >> 1) - 100), fmt);

    calibCount = 0;
    page->paint();
  }

  auto EventMgr::toUserCoord(uint16_t &x, uint16_t &y) -> void {
    #if INKPLATE_6PLUS
      auto orientation = screen.getOrientation();
      const int64_t w = Screen::getWidth(), h = Screen::getHeight();
      const bool rotated = orientation == Screen::Orientation::TOP || orientation == Screen::Orientation::BOTTOM;
      const int64_t cw = rotated ? h : w, ch = rotated ? w : h;
      int64_t cx, cy;
      if (a && divider) {
        cx = (a*x + b*y + c) / divider;
        cy = (d*x + e*y + f) / divider;
      } else {
        cx = int64_t(x) * (cw-1) / std::max<uint16_t>(1,OriginalTouch::resolutionX());
        cy = int64_t(y) * (ch-1) / std::max<uint16_t>(1,OriginalTouch::resolutionY());
      }
      cx = std::clamp<int64_t>(cx,0,cw-1);
      cy = std::clamp<int64_t>(cy,0,ch-1);
      switch (orientation) {
        case Screen::Orientation::RIGHT: x = cx;       y = cy;       break;
        case Screen::Orientation::LEFT:  x = w-1-cx;   y = h-1-cy;   break;
        case Screen::Orientation::TOP:   x = cy;       y = h-1-cx;   break;
        case Screen::Orientation::BOTTOM:x = w-1-cy;   y = cx;       break;
      }
    #else
    uint16_t            temp;
    Screen::Orientation orientation = screen.getOrientation();

    if (a == 0) {
      LOG_I("Calibration required!");
      switch (orientation) {
      case Screen::Orientation::BOTTOM:
        LOG_D("Bottom...");
        temp = y;
        y    = ((uint32_t)(Screen::getHeight() - 1) * x) / touch_screen.get_x_resolution();
        x    = Screen::getWidth() -
               ((uint32_t)(Screen::getWidth() - 1) * temp) / touch_screen.get_y_resolution();
        break;

      case Screen::Orientation::TOP:
        LOG_D("Top...");
        temp = y;
        y    = Screen::getHeight() -
               ((uint32_t)(Screen::getHeight() - 1) * x) / touch_screen.get_x_resolution();
        x = ((uint32_t)(Screen::getWidth() - 1) * temp) / touch_screen.get_y_resolution();
        break;

      case Screen::Orientation::LEFT:
        LOG_D("Left...");
        x = Screen::getWidth() -
            ((uint32_t)(Screen::getWidth() - 1) * x) / touch_screen.get_x_resolution();
        y = Screen::getHeight() -
            ((uint32_t)(Screen::getHeight() - 1) * y) / touch_screen.get_y_resolution();
        break;

      case Screen::Orientation::RIGHT:
        LOG_D("Right...");
        x = ((uint32_t)(Screen::getWidth() - 1) * x) / touch_screen.get_x_resolution();
        y = ((uint32_t)(Screen::getHeight() - 1) * y) / touch_screen.get_y_resolution();
        break;
      }
    } else {
      LOG_D("Coordinates to transform: [{}, {}]", x, y);

      uint16_t xd = (a * x + b * y + c) / divider;
      uint16_t yd = (d * x + e * y + f) / divider;

      switch (orientation) {
      case Screen::Orientation::BOTTOM:
        LOG_D("Bottom...");
        temp = y;
        y    = xd;
        ;
        x = Screen::getWidth() - yd;
        break;

      case Screen::Orientation::TOP:
        LOG_D("Top...");
        temp = y;
        y    = Screen::getHeight() - xd;
        x    = yd;
        break;

      case Screen::Orientation::LEFT:
        LOG_D("Left...");
        x = Screen::getWidth() - xd;
        y = Screen::getHeight() - yd;
        break;

      case Screen::Orientation::RIGHT:
        LOG_D("Right...");
        x = xd;
        y = yd;
        break;
      }

      LOG_D("Result of transform: [{}, {}]", x, y);
    }
    #endif
  }

  auto EventMgr::calibrationEvent(const Event &event) -> bool {
    switch (event.kind) {
    case EventKind::TAP:
      if (calibCount < 3) {
        getPosition(touchPoint.x[calibCount], touchPoint.y[calibCount]);
        ++calibCount;
      }
      if (calibCount >= 3) {
        uint16_t temp;
        #define SWAP(i0, i1)                                                                           \
                {                                                                                            \
                  temp             = touchPoint.x[i0];                                                       \
                  touchPoint.x[i0] = touchPoint.x[i1];                                                       \
                  touchPoint.x[i1] = temp;                                                                   \
                  temp             = touchPoint.y[i0];                                                       \
                  touchPoint.y[i0] = touchPoint.y[i1];                                                       \
                  touchPoint.y[i1] = temp;                                                                   \
                }
        if (touchPoint.y[0] > touchPoint.y[2]) { SWAP(0, 2); }
        if (touchPoint.y[0] > touchPoint.y[1]) { SWAP(0, 1); }
        if (touchPoint.y[1] > touchPoint.y[2]) { SWAP(1, 2); }

        #undef SWAP

        // Keep three-point determinant/products in 64-bit arithmetic across the
        // full 12-bit ELAN sensor range, including cross terms in c and f.
        const int64_t X0 = touchPoint.x[0], X1 = touchPoint.x[1], X2 = touchPoint.x[2];
        const int64_t Y0 = touchPoint.y[0], Y1 = touchPoint.y[1], Y2 = touchPoint.y[2];

        calibPoint = { .x = { 100, U16(e_ink.get_height() - 100), U16(e_ink.get_height() / 2) },
                       .y = { 100, U16(e_ink.get_width() / 2), U16(e_ink.get_width() - 100) } };

        #define XD0 calibPoint.x[0]
        #define XD1 calibPoint.x[1]
        #define XD2 calibPoint.x[2]
        #define YD0 calibPoint.y[0]
        #define YD1 calibPoint.y[1]
        #define YD2 calibPoint.y[2]

        LOG_D("Touch points: [{}, {}] [{}, {}] [{}, {}]", X0,  Y0,  X1,  Y1,  X2,  Y2);
        LOG_D("Calib points: [{}, {}] [{}, {}] [{}, {}]", XD0, YD0, XD1, YD1, XD2, YD2);

        const int64_t determinant = ((X0 - X2) * (Y1 - Y2)) - ((X1 - X2) * (Y0 - Y2));
        if (!determinant) {
          showCalibration();
          return false;
        }
        divider = determinant;

        a = (((XD0 - XD2) * (Y1 - Y2)) - ((XD1 - XD2) * (Y0 - Y2)));
        b = (((X0 - X2) * (XD1 - XD2)) - ((XD0 - XD2) * (X1 - X2)));
        c = ((Y0 * ((X2 * XD1) - (X1 * XD2))) + (Y1 * ((X0 * XD2) - (X2 * XD0))) +
             (Y2 * ((X1 * XD0) - (X0 * XD1))));
        d = (((YD0 - YD2) * (Y1 - Y2)) - ((YD1 - YD2) * (Y0 - Y2)));
        e = (((X0 - X2) * (YD1 - YD2)) - ((YD0 - YD2) * (X1 - X2)));
        f = ((Y0 * ((X2 * YD1) - (X1 * YD2))) + (Y1 * ((X0 * YD2) - (X2 * YD0))) +
             (Y2 * ((X1 * YD0) - (X0 * YD1))));

        LOG_D("Coefficients: a:{} b:{} c:{} d:{} e:{} f:{} divider:{}", a, b, c, d, e,
              f, divider);


        #undef XD0
        #undef XD1
        #undef XD2
        #undef YD0
        #undef YD1
        #undef YD2

        config.put(Config::Ident::CALIB_A,       a);
        config.put(Config::Ident::CALIB_B,       b);
        config.put(Config::Ident::CALIB_C,       c);
        config.put(Config::Ident::CALIB_D,       d);
        config.put(Config::Ident::CALIB_E,       e);
        config.put(Config::Ident::CALIB_F,       f);
        config.put(Config::Ident::CALIB_DIVIDER, divider);
        config.save();

        return true;
      }
      break;

    default:
      break;
    }

    return false;
  }

  auto EventMgr::retrieveCalibrationValues() -> void {
    config.get(Config::Ident::CALIB_A,       &a);
    config.get(Config::Ident::CALIB_B,       &b);
    config.get(Config::Ident::CALIB_C,       &c);
    config.get(Config::Ident::CALIB_D,       &d);
    config.get(Config::Ident::CALIB_E,       &e);
    config.get(Config::Ident::CALIB_F,       &f);
    config.get(Config::Ident::CALIB_DIVIDER, &divider);
  }



  auto EventMgr::loop() -> void {
    #if INKPLATE_6PLUS
      static int64_t lastActivity=esp_timer_get_time();
    #endif
    while (1) {
      const EventMgr::Event &event = getEvent();
      #if INKPLATE_6PLUS
        if (ReaderBusy::active() && event.kind != EventKind::NONE && event.kind != EventKind::WAKEUP_BUTTON) return;
        if (powerEvent(event)) return;
      #endif

      if (event.kind != EventKind::NONE) {
        LOG_D("Got Event {}", (int)event.kind);
        #if INKPLATE_6PLUS
          lastActivity=esp_timer_get_time();
        #endif
        appController.inputEvent(event);
        #if INKPLATE_6PLUS
          if (ReaderBattery::policy.warning()) powerEvent({});
        #endif
        ESP::show_heaps_info();
        return;
      } else {
        #if INKPLATE_6PLUS
          if (OriginalTouch::fixtureBoundary()) return;
          if (!ReaderBusy::active()) readerOverlay.expire();
          if(appController.current()==AppController::Ctrl::BOOK && bookController.pendingPreparation()) bookController.pollPreparation();
          if (appController.current()==AppController::Ctrl::CATALOG) catalogController.pollSession();
          if (ReaderBusy::active()) return;
          if (readerOverlay.sliderHeld() || esp_timer_get_time()-lastActivity<15000000) continue;
          lastActivity=esp_timer_get_time();
        #endif
        // Nothing received in 15 seconds, put the device in Light Sleep Mode.
        // After some delay, the device will then be put in Deep Sleep Mode,
        // rebooting after the user press a key.

        if (!stayOn) {   // Unless somebody wants to keep us awake...
          #if INKPLATE_6PLUS
            if (appController.current() == AppController::Ctrl::CATALOG) catalogController.idle();
          #endif
          if (pageLocs.isControlTaskReadyToBeStopped()) { pageLocs.stopControlTask(); }

          int8_t lightSleepDuration = 2;
          config.get(Config::Ident::TIMEOUT, &lightSleepDuration);

          LOG_D("Light Sleep for {} minutes...", lightSleepDuration);
          #if INKPLATE_6PLUS
          const bool expired = OriginalTouch::sleepUntilInput(lightSleepDuration);
          ReaderSelfTest::idleLightResult(expired);
          if (expired && lightSleepDuration>0) {
          #else
          ESP::delay(500);
          if (inkplate_platform.light_sleep(lightSleepDuration, TouchScreen::INTERRUPT_PIN, 0)) {
          #endif
            LOG_I("Timed out on Light Sleep. Going now to Deep Sleep");

            gotoDeepSleep(lightSleepDuration);
            #if INKPLATE_6PLUS
            ReaderSelfTest::idleShutdownReturned();
            #endif
          }
        }
      }
    }
  }

  auto EventMgr::setup() -> bool {

    retrieveCalibrationValues();
    #if INKPLATE_6PLUS
      if (!OriginalTouch::setup()) return false;
      screen.observeBlockingUpdates([](bool starting) {
        if (starting) ReaderBusy::begin(ReaderBusy::Action::Waveform);
        else ReaderBusy::end();
      });
      return true;
    #else

    touchscreenIsrQueue   = xQueueCreate(  // create a queue to handle gpio event from isr
      20, sizeof(uint32_t));
    touchscreenEventQueue = xQueueCreate(   // create a queue to handle event from task
      20, sizeof(EventMgr::Event));

    touch_screen.set_app_isr_handler(touchscreenIsrHandler);

    TaskHandle_t taskHandle = NULL;
    xTaskCreate(getEventTask, "GetEvent", 2000, nullptr, 10, &taskHandle);

    return true;
    #endif
  }

#endif
