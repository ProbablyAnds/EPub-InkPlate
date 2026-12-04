#if EPUB_INKPLATE_BUILD

  #include "goto_deep_sleep.hpp"

  #include "screen.hpp"
  #include "reader_trace.hpp"

  #include "controllers/app_controller.hpp"
  #include "controllers/event_mgr.hpp"
  #include "models/page_locs.hpp"
  #include "viewers/msg_viewer.hpp"
  #include "viewers/screen_saver.hpp"

  #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || INKPLATE_10_V2 || INKPLATE_6_V2 || INKPLATE_5_V2
    #define MSG "Please press the WakeUp Button to restart the device."
    #define INT_PIN EInk::WAKE_UP_PIN
    #define LEVEL 0
  #else
    #define MSG "Please press a key to restart the device."
    #define LEVEL 1
    #if EXTENDED_CASE
      #define INT_PIN PressKeys::INTERRUPT_PIN
    #elif INKPLATE_6 || INKPLATE_10
      #define INT_PIN TouchKeys::INTERRUPT_PIN
    #endif
  #endif

  #if INKPLATE_6PLUS
  #include "controllers/book_controller.hpp"
  #include "controllers/native_tunnel.hpp"
  #include "controllers/web_server.hpp"
  #include "controllers/wifi.hpp"
  #include "models/card_writer.hpp"
  #include "helpers/reader_selftest.hpp"
  #include "reader_health.hpp"
  #include "config.hpp"
  #include "reader_paths.hpp"
  bool prepareReaderShutdown(bool sleep) {
    // The catalog worker owns its sockets until a foreground operation finishes.
    // Join the tunnel workers while the station interface still exists.
    if (NativeTunnel::active() &&
        (eventMgr.stayingOn() || CardWriter::busy() || !NativeTunnel::stop())) return false;
    // Stop admitting uploads first. The server waits for its admitted request.
    stopWebServer();
    if (CardWriter::busy()) return false;
    pageLocs.stopControlTask();
    if (eventMgr.stayingOn()) return false;
    if (!bookController.checkpoint()) { ReaderHealth::record(ReaderHealth::Fault::ReadPosition); return false; }
    if (config.isModified() && !config.save()) return false;
    int8_t image=0;
    config.get(Config::Ident::SLEEP_IMAGE,&image);
    if (sleep) {
      screen.forceFullUpdate();
      if (!(image==1 || image==2) || !bookController.paintSleep(image==1)) {
        screen.clear();
        screen.update();
      }
    }
    wifi.stop();
    if (wifi.running() || NativeTunnel::active()) return false;
    appController.goingToDeepSleep();
    if (sleep) ReaderSelfTest::nativeSleepPrepared();
    return true;
  }
  #endif

  void gotoDeepSleep(int8_t timeOutDuration) {
    #if INKPLATE_6PLUS
    ReaderTrace::mark(ReaderTrace::Point::Sleep, timeOutDuration);
    if (prepareReaderShutdown(true)) {
      ReaderSelfTest::idleShutdownPrepared(timeOutDuration);
      inkplate_platform.deep_sleep(INT_PIN, LEVEL);
    }
    else MsgViewer::show(MsgViewer::MsgType::ALERT, false, true, "Sleep postponed",
                         "Finish the current task and check that your reading position was saved.");
    #else
    if (eventMgr.stayingOn()) {
      screen.forceFullUpdate();
      MsgViewer::show(MsgViewer::MsgType::INFO, false, true, "Waiting for Power OFF",
                      "Waiting for background tasks to complete before going to Deep Sleep.");
      while (eventMgr.stayingOn()) {
        #if EPUB_INKPLATE_BUILD
          ESP::delay(5000);
          if (pageLocs.isControlTaskReadyToBeStopped()) { pageLocs.stopControlTask(); }
        #endif
      }
    } else {
      if (pageLocs.isControlTaskReadyToBeStopped()) { pageLocs.stopControlTask(); }
    }

    screen.forceFullUpdate();
    if (timeOutDuration > 0) {
      MsgViewer::show(MsgViewer::MsgType::INFO, false, true, "Power OFF",
                      "Timeout period exceeded (%d minutes). The device is now entering into Deep "
                      "Sleep mode. " MSG,
                      timeOutDuration);
    } else {
      MsgViewer::show(MsgViewer::MsgType::INFO, false, true, "Power OFF",
                      "Entering Deep Sleep. " MSG);
    }

    appController.goingToDeepSleep();

    auto screen_saver = ScreenSaver::Make();
    screen_saver->show();

    ESP::delay(5000);

    inkplate_platform.deep_sleep(INT_PIN, LEVEL);
    #endif
  }

#endif
