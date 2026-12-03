// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#define __GLOBAL__ 1
#include "global.hpp"

#define TEST_HIMEM 0
#define TEST_DOM 0

#if EPUB_INKPLATE_BUILD
// InkPlate6 main function and main task

  #include "freertos/FreeRTOS.h"
  #include "freertos/task.h"

  #include "helpers/reader_selftest.hpp"
  #if INKPLATE_6PLUS
    #include "controllers/catalog_transport.hpp"
    #include "helpers/original_6plus_setup.hpp"
    #include "reader_trace.hpp"
    #include "esp_attr.h"
    #include "esp_sleep.h"
  #endif
  #include "alloc.hpp"
  #include "battery.hpp"
  #include "config.hpp"
  #include "controllers/app_controller.hpp"
  #include "controllers/books_dir_controller.hpp"
  #include "esp.hpp"
  #include "fonts.hpp"
  #include "inkplate_platform.hpp"
  #include "models/epub.hpp"
  #include "models/nvs_mgr.hpp"
  #include "pugixml.hpp"
  #include "screen.hpp"
  #include "viewers/msg_viewer.hpp"

  #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
    #include "controllers/back_lit.hpp"
  #endif

  #include <stdio.h>

  #if TESTING
    #include "gtest/gtest.h"
  #endif

  #if REGRESSION_TEST
    extern void runRegressionLoop();
  #endif

  #include <esp_chip_info.h>
  #include <esp_flash.h>

  static constexpr char const *TAG = "main";

  static bool                  appInitialized = false;

  #if INKPLATE_6PLUS
    #include "glcd_font.hpp"
    #include "reader_health.hpp"
    #include "controllers/clock.hpp"
    #include "controllers/original_touch.hpp"
    #include "viewers/reader_shell.hpp"

    extern const unsigned char r16Splash[] asm("_binary_r16_splash_bin_start");
    static void coldSplash() {
      if (esp_reset_reason() != ESP_RST_POWERON) return;
      if (!screen.setup(Screen::PixelResolution::ONE_BIT, Screen::Orientation::RIGHT)) return;
      screen.drawGlyph(r16Splash, Dim(520, 288), Pos(119, 368), 65);
      screen.update();
    }

    // The recovery surface uses only the original driver’s compiled bitmap glyphs.
    static void romText(const char *line, int x, int y, int scale=3) {
      for (auto ch=reinterpret_cast<const unsigned char *>(line);*ch && x+5*scale<Screen::getWidth();++ch,x+=6*scale) {
        for (unsigned col=0;col<5;++col) {
          auto bits=font[*ch*5+col];
          for (unsigned row=0;row<8;++row) if (bits & (1<<row))
            screen.colorizeRegion(Dim(scale,scale),Pos(x+col*scale,y+row*scale),Screen::BLACK);
        }
      }
    }
    static void showDeviceError(const char *message,const char *hint) {
      if (!screen.setup(Screen::PixelResolution::ONE_BIT,Screen::Orientation::RIGHT)) return;
      romText("Startup recovery",24,68,5);
      romText(message,28,156);
      romText(hint,28,208);
      romText("Press Wake to retry.",28,310);
      screen.update();
    }
    static void recoveryPages(const char *message,const char *hint) {
      showDeviceError(message,hint);
      if (!eventMgr.setup()) return;
      enum class Help { Fault, Card, Usb };
      Help help=Help::Fault;
      auto paint=[&] {
        screen.clear();
        if (help==Help::Fault) {
          romText("Startup recovery",24,68,5);
          romText(message,28,156);romText(hint,28,205);
          romText("Retry initialization",28,302,4);
          romText("Card preparation",28,414,4);
          romText("USB maintenance",28,526,4);
          for (int y:{371,483,595}) screen.colorizeRegion(Dim(710,2),Pos(24,y),Screen::BLACK);
        } else if (help==Help::Card) {
          romText("Card preparation",24,68,5);
          romText("Power down before removing the card.",28,158);
          romText("Back up the readable files.",28,218);
          romText("Use FAT32, fonts, fonts_list.xml,",28,278);
          romText("config.txt and a books folder.",28,332);
        } else {
          romText("USB maintenance",24,68,5);
          romText("Connect a USB data cable.",28,158);
          romText("Use the original I6P app image",28,218);
          romText("and the computer recovery guide.",28,278);
          romText("Verify the backup before flashing.",28,338);
        }
        if (help!=Help::Fault) romText("Back",28,514,4);
        romText("Power down",28,724,4);romText("Press Wake to retry after sleep.",28,808);
        screen.update();
      };
      paint();
      EventMgr::Event event{};
      while (OriginalTouch::receive(event,90000)) {
        if (event.kind==EventMgr::EventKind::WAKEUP_BUTTON) break;
        if (event.kind!=EventMgr::EventKind::TAP) continue;
        if (event.y>=690 && event.y<805) break;
        if (help!=Help::Fault) {if (event.y>=470 && event.y<605) help=Help::Fault; else continue;}
        else if (event.y>=260 && event.y<372) {eventMgr.parkTouch();inkplate_platform.restart();}
        else if (event.y>=372 && event.y<484) help=Help::Card;
        else if (event.y>=484 && event.y<597) help=Help::Usb;
        else continue;
        paint();
      }
      eventMgr.parkTouch();
    }
    static void showStorageError(const char *message) {
      recoveryPages(message,"Check the microSD card.");
    }
    static RTC_NOINIT_ATTR uint32_t platformRetry;
  #endif

  auto appIsInitialized() -> bool {
    return appInitialized;
  }

  auto mainTask(void *params) -> void {

    // esp_log_level_set("PageLocs", ESP_LOG_DEBUG);

    LOG_D("EPub-Inkplate Startup. ({})", esp_timer_get_time());

    #if INKPLATE_6PLUS
      ReaderTrace::boot();
      ReaderSelfTest::selectBootProfile();
    #endif

    #if DEBUGGING
      for (int i = 10; i > 0; i--) {
        printf("\r%02d ...", i);
        fflush(stdout);
        vTaskDelay(1000 / portTICK_PERIOD_MS);
      }
      printf("\n");
      fflush(stdout);
    #endif

    #if TESTING
      testing::InitGoogleTest();
      RUN_ALL_TESTS();
      while (1) {
        printf(".");
        vTaskDelay(10000 / portTICK_PERIOD_MS);
      }

    #else
      #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || INKPLATE_10_V2 || INKPLATE_6_V2 || INKPLATE_5_V2
        #define MSG "Press the WakeUp Button to restart."
        #define INT_PIN EInk::WAKE_UP_PIN
        #define LEVEL 0
      #else
        #define MSG "Press a key to restart."
        #if EXTENDED_CASE
          #define INT_PIN PressKeys::INTERRUPT_PIN
        #elif INKPLATE_6 || INKPLATE_10
          #define INT_PIN TouchKeys::INTERRUPT_PIN
        #endif
        #define LEVEL 1
      #endif

      // Initialize the platform first, to be able to use its delay and
      // deep sleep functions in case of critical errors.
      #if INKPLATE_6PLUS
        const char *platformFailure = Original6Plus::setup();
        bool inkplateErr = platformFailure != nullptr;
        ReaderTrace::mark(ReaderTrace::Point::Platform, !inkplateErr);
        if (inkplateErr) {
          LOG_E("Platform startup failed: {}", platformFailure);
          ReaderSelfTest::bootFailure(platformFailure);
          // The I2C-controlled shutdown may itself be unavailable at this point.
          // Give the onboard peripherals one fresh boot, then wait for Wake.
          constexpr uint32_t retryTag = 0x52523250;
          if (esp_reset_reason() != ESP_RST_SW || platformRetry != retryTag) {
            platformRetry = retryTag;
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
          }
          platformRetry = 0;
          if (Original6Plus::panelReady) showDeviceError("Input or hardware unavailable.", "Use USB recovery.");
          while (!gpio_get_level(INT_PIN)) vTaskDelay(pdMS_TO_TICKS(25));
          esp_sleep_enable_ext0_wakeup(INT_PIN, LEVEL);
          esp_deep_sleep_start();
        }
        platformRetry = 0;
        coldSplash();
        if (!inkplateErr && !sd_card.setup()) {
          ReaderHealth::record(ReaderHealth::Fault::Card);
          ReaderSelfTest::bootFailure("card-mount");
          showStorageError("Cannot read the card.");
          inkplate_platform.deep_sleep(INT_PIN, LEVEL);
          return;
        }
      #else
        bool inkplateErr = !inkplate_platform.setup(true);
      #endif
      if (inkplateErr) {
        #if INKPLATE_6PLUS
          ReaderSelfTest::bootFailure("platform-card");
        #endif
        LOG_E("Inkplate Platform Setup Error. Restarting!");
        inkplate_platform.restart();
      }

      // Initialize the Config object, reading the config.txt file. If there
      // is an error reading the config file, it will be created with default values.
      #if INKPLATE_6PLUS
        ReaderSelfTest::cardMounted();
        if (!ReaderSelfTest::prepareStorage()) ReaderSelfTest::bootFailure("fixture-storage");
        bool nvsMgrRes = nvsMgr.setup(ReaderSelfTest::resetFixturePositions());
        bool configErr = ReaderSelfTest::fixtureProfile()
          ? !config.readFrom(std::string(ReaderPaths::root()) + "/config.txt") : !config.read();
        if (!nvsMgrRes) ReaderSelfTest::bootFailure("nvs");
        if (configErr) ReaderSelfTest::bootFailure("config");
        ReaderSelfTest::configureDisplay();
      #else
        bool nvsMgrRes = nvsMgr.setup();
        bool configErr = !config.read();
      #endif
      #if INKPLATE_6PLUS
        if (configErr || !nvsMgrRes) {
          ReaderHealth::record(configErr ? ReaderHealth::Fault::Settings : ReaderHealth::Fault::ReadPosition);
          recoveryPages(configErr ? "Cannot read settings." : "Reading state unavailable.",
                          configErr ? "Check card config.txt." : "Use USB recovery.");
          inkplate_platform.deep_sleep(INT_PIN,LEVEL);
          return;
        }
      #endif
      if (configErr) { LOG_E("Config Error."); }
      #if DATE_TIME_RTC
        else {
          // Set the time zone from config and apply it to the system.
          // This is needed for the NTP client to work with the correct time zone.

          HimemString timeZone;

          config.get(Config::Ident::TIME_ZONE, timeZone);
          setenv("TZ", timeZone.empty() ? "UTC0" : timeZone.c_str(), 1);
          tzset();
          #if INKPLATE_6PLUS
            Clock::restore();
          #endif

          // Set battery trim factor from config, if available. This is used to
          // calibrate the battery voltage readings.

          double batteryTrimFactor;

          if (config.get(Config::Ident::BATTERY_TRIM, &batteryTrimFactor)) {
            LOG_D("Battery trim factor: {}", batteryTrimFactor);
            battery.set_voltage_trim(batteryTrimFactor);
          }
        }
      #endif

      #if DEBUGGING
        config.show();
      #endif

      // Set pugixml memory management functions to use the ESP PSRAM heap,
      // which is more efficient and has more capacity than the C++ heap.
      pugi::set_memory_management_functions(allocate, free);

      // The appFonts only contains the icon and system fonts. Books related fonts are
      // instanciated inside the epub class when a book is open.
      if (appFonts.setup()) {

        Screen::Orientation     orientation    = Screen::Orientation::TOP;
        Screen::PixelResolution resolution = Screen::PixelResolution::ONE_BIT;

        config.get(Config::Ident::ORIENTATION,      (int8_t *)&orientation);
        config.get(Config::Ident::PIXEL_RESOLUTION, (int8_t *)&resolution);

        #if INKPLATE_6PLUS
          if (orientation != Screen::Orientation::RIGHT && orientation != Screen::Orientation::LEFT &&
              orientation != Screen::Orientation::BOTTOM && orientation != Screen::Orientation::TOP)
            orientation = Screen::Orientation::RIGHT;
          if (resolution != Screen::PixelResolution::THREE_BITS) resolution = Screen::PixelResolution::ONE_BIT;
          int8_t clean = 0;
          config.get(Config::Ident::CLEAN_EVERY_PAGE, &clean);
          screen.setCleanEveryPage(clean == 1);
          if (!screen.setup(resolution, orientation)) {
            std::printf("RRTRACE screen-memory 0\n");
            ReaderSelfTest::bootFailure("screen-memory");
            inkplate_platform.deep_sleep(INT_PIN, LEVEL);
            return;
          }
        #else
          screen.setup(resolution, orientation);
        #endif

        #if INKPLATE_6PLUS
          const bool inputReady = eventMgr.setup();
          ReaderTrace::mark(ReaderTrace::Point::InputSetup, inputReady);
          if (!inputReady) {
            ReaderHealth::record(ReaderHealth::Fault::Input);
          ReaderSelfTest::bootFailure("touch-setup");
            showDeviceError("Touch could not start.", "Restart to retry touch.");
            inkplate_platform.deep_sleep(INT_PIN, LEVEL);
            return;
          }
        #else
          eventMgr.setup();
        #endif
        eventMgr.setOrientation(orientation);

        #if REGRESSION_TEST
          runRegressionLoop();
          while (1) {
            vTaskDelay(10000 / portTICK_PERIOD_MS);
          }
        #endif

        #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
          backLit.setup();
          #if INKPLATE_6PLUS
          std::printf("RRTRACE lamp-config %u\n",unsigned(backLit.requestedLevel()));
          #endif
        #endif

        if (!nvsMgrRes) {
          MsgViewer::show(MsgViewer::MsgType::ALERT, false, true, "Hardware Problem!",
                          "Failed to initialise NVS Flash. Entering Deep Sleep. " MSG);

          ESP::delay(500);
          inkplate_platform.deep_sleep(INT_PIN, LEVEL);
        }

        if (configErr) {
          MsgViewer::show(MsgViewer::MsgType::ALERT, false, true, "Configuration Problem!",
                          "Unable to read/save configuration file. Entering Deep Sleep. " MSG);
          ESP::delay(500);
          inkplate_platform.deep_sleep(INT_PIN, LEVEL);
        }

        #if !INKPLATE_6PLUS
          MsgViewer::show(MsgViewer::MsgType::INFO, false, true, "Starting", "One moment please...");
        #endif

        #if INKPLATE_6PLUS
          ReaderSelfTest::beforeLibrary();
          if (!ReaderSelfTest::fixtureProfile() && esp_timer_get_time()>2600000 &&
              esp_reset_reason()!=ESP_RST_DEEPSLEEP) {
            auto boot=Page::Make(appFonts);
            if (boot) {
              boot->start(Page::Format{});
              ReaderShell::status(*boot);
              ReaderShell::text(*boot,"Preparing reader",24,102,710,20);
              ReaderShell::box(*boot,24,136,710,112);
              ReaderShell::text(*boot,"Opening Library",43,184,675,13);
              ReaderShell::text(*boot,"Card and required fonts are ready.",43,225,675,11);
              boot->paint();
            }
          }
        #endif
        booksDirController.setup();
        #if INKPLATE_6PLUS
          ReaderTrace::mark(ReaderTrace::Point::Library);
          Catalog::recoverPendingImports();
        #endif

        appInitialized = true;

        LOG_D("Initialization completed");
        appController.start();
      } else {
        #if INKPLATE_6PLUS
          ReaderHealth::record(ReaderHealth::Fault::Fonts);
          ReaderSelfTest::bootFailure("fonts");
        #endif
        LOG_E("Font loading error.");
        #if INKPLATE_6PLUS
          showStorageError("Required fonts missing.");
        #else
          MsgViewer::show(MsgViewer::MsgType::ALERT, false, true, "Font Loading Problem!",
                          "Unable to read required fonts. Entering Deep Sleep. " MSG);
        #endif
        ESP::delay(500);
        inkplate_platform.deep_sleep(INT_PIN, LEVEL);
      }

      #if DEBUGGING
        while (1) {
          printf("Allo!\n");
          vTaskDelay(10000 / portTICK_PERIOD_MS);
        }
      #endif
    #endif
  }

  #define STACK_SIZE 40000

  extern "C" {

    void app_main(void) {
      // printf("EPub InkPlate Reader Startup\n");

      /* Print chip information */
      esp_chip_info_t chip_info;
      esp_chip_info(&chip_info);
      printf("This is %s chip with %d CPU core(s), WiFi%s%s, ", CONFIG_IDF_TARGET, chip_info.cores,
             (chip_info.features & CHIP_FEATURE_BT) ? "/BT" : "",
             (chip_info.features & CHIP_FEATURE_BLE) ? "/BLE" : "");

      printf("silicon revision %d, ", chip_info.revision);

      uint32_t flashChipSize;
      esp_flash_get_size(NULL, &flashChipSize);

      printf("%" PRIu32 "MB %s flash\n", flashChipSize / (1024 * 1024),
             (chip_info.features & CHIP_FEATURE_EMB_FLASH) ? "embedded" : "external");

      printf("Minimum free heap size: %" PRIu32 " bytes\n", esp_get_minimum_free_heap_size());

      heap_caps_print_heap_info(MALLOC_CAP_32BIT | MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM |
                                MALLOC_CAP_INTERNAL);

      UBaseType_t stack_hwm = uxTaskGetStackHighWaterMark(NULL);
      LOG_I("Main task stack high water mark: {} bytes", stack_hwm * sizeof(StackType_t));

      TaskHandle_t xHandle = NULL;

      xTaskCreate(mainTask, "mainTask", STACK_SIZE, (void *)1, configMAX_PRIORITIES - 1, &xHandle);
      configASSERT(xHandle);
    }

  } // extern "C"

#else

// Linux main function

  #include "config.hpp"
  #include "controllers/app_controller.hpp"
  #include "controllers/books_dir_controller.hpp"
  #include "fonts.hpp"
  #include "helpers/debug_tool.hpp"
  #include "models/page_locs.hpp"
  #include "screen.hpp"
  #include "viewers/msg_viewer.hpp"

  #if TESTING
    #include "gtest/gtest.h"
  #endif

  static const char *TAG = "Main";

  void exitApp() {
    // appFonts.clearGlyphCaches();
    // appFonts.clear(true);
  }

  auto main(int argc, char **argv) -> int {
    bool configErr = !config.read();
    if (configErr) { LOG_E("Config Error."); }

    #if DEBUGGING
      config.show();
    #endif

    // DebugTool::printAllClassSizes();

    #if TEST_DOM
      if (!domRunTests()) {
        LOG_E("DOM tests failed.");
      } else {
        LOG_I("Yeah! DOM tests passed!");
      }
    #endif

    if (appFonts.setup()) {

      Screen::Orientation     orientation{ Screen::Orientation::RIGHT };
      Screen::PixelResolution resolution{ Screen::PixelResolution::ONE_BIT };
      config.get(Config::Ident::ORIENTATION,      (int8_t *)&orientation);
      config.get(Config::Ident::PIXEL_RESOLUTION, (int8_t *)&resolution);
      screen.setup(resolution, orientation);

      eventMgr.setup();
      booksDirController.setup();

      #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
        #define MSG "the WakeUp button"
      #else
        #define MSG "a key"
      #endif

      if (configErr) {
        MsgViewer::show(MsgViewer::MsgType::ALERT, false, true, "Configuration Problem!",
                        "Unable to read/save configuration file. Entering Deep Sleep. Press " MSG
                        " to restart.");
        sleep(10);
        exit(0);
      }

// exit(0)  // Used for some Valgrind tests
      #if TESTING
        testing::InitGoogleTest();
        return RUN_ALL_TESTS();
      #else
        appController.start();
      #endif
    } else {
      MsgViewer::show(MsgViewer::MsgType::ALERT, false, true, "Font Loading Problem!",
                      "Unable to load default fonts.");

      sleep(30);
      return 1;
    }

    return 0;
  }

#endif
