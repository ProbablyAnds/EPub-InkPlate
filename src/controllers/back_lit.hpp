#pragma once

#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK

  #include "global.hpp"
  #include "config.hpp"
  #include <algorithm>
  #include "reader_paths.hpp"
  #include "inkplate_platform.hpp"
  #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
    #include "panel_frontlight.hpp"
  #endif

  #include "driver/rtc_io.h"
  #include "rtc_pcf85063.hpp"

  // Class used to control the backlit capability of the Inkplate-6PLUS

  // static RTC_DATA_ATTR uint8_t saved_lit_level;

  class BackLit {
    private:
      static constexpr char const *TAG = "BackLit";

      const uint8_t DEFAULT_LIT_LEVEL = 20;
      const uint8_t MAX_LIT_LEVEL     = 63;

      uint8_t currentLevel = 20;
      int16_t pinchDistance;

      bool applyLevel(uint8_t level) {
        #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
          return PanelFrontlight::request(level) && (PanelFrontlight::firstFrameOff || level==0);
        #else
          if (level) front_light.set_level(level);
          else front_light.disable();
          return true;
        #endif
      }

      // uint8_t getLitLevel() { return saved_lit_level; }
      // void    saveLitLevel(uint8_t level) { saved_lit_level = level; }

      #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
        inline static uint8_t fixtureLevel = 20;
      #endif
      auto getLitLevel() -> uint8_t {
        #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
          if (ReaderPaths::fixtureProfile) return fixtureLevel;
          Wire::enter();
          static WireDevice clock(0x51);
          uint8_t level = UINT8_MAX;
          const bool read = clock.is_initialized() && clock.cmd_read(0x03, &level, 1, 50);
          Wire::leave();
          return read ? level : UINT8_MAX;
        #else
          return rtc.get_ram();
        #endif
      }
      static auto saveLitLevel(uint8_t level) -> void {
        #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
          if (ReaderPaths::fixtureProfile) { fixtureLevel = level; return; }
        #endif
        rtc.set_ram(level);
      }

    public:
      BackLit() : pinchDistance(0) {}

      uint8_t requestedLevel() const { return currentLevel; }

      auto setup() -> bool {
        const auto priorRtc = getLitLevel();
        uint8_t litLevel = priorRtc;
        int8_t saved=0, stored=-1;
        config.get(Config::Ident::FRONT_LIGHT_SAVED,&saved);
        config.get(Config::Ident::FRONT_LIGHT,&stored);
        if (saved==1 && stored>=0 && stored<=MAX_LIT_LEVEL) litLevel=stored;
        if (litLevel > MAX_LIT_LEVEL) { litLevel = DEFAULT_LIT_LEVEL; }
        #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
          const bool initialized = PanelFrontlight::request(litLevel);
          currentLevel = litLevel;
          pinchDistance = litLevel * 4;
          if (!ReaderPaths::fixtureProfile)
            std::printf("RRTRACE lamp-source %d,%d,%d,%u\n", int(saved), int(stored),
                        priorRtc == UINT8_MAX ? -1 : int(priorRtc), unsigned(litLevel));
          // Do not replace an unreadable legacy byte with a fallback. A committed card setting
          // may correct a different, readable RTC value.
          if (saved == 1 && stored == litLevel && priorRtc != litLevel && priorRtc != UINT8_MAX) {
            if (initialized && PanelFrontlight::firstFrameOff) saveLitLevel(litLevel);
            else PanelFrontlight::onSelectionVerified=&BackLit::saveLitLevel;
          }
          return initialized;
        #else
          setLevel(litLevel);
          saveLitLevel(litLevel);
          return true;
        #endif
      }

      void setLevel(uint8_t level) {
        level = std::min(level, MAX_LIT_LEVEL);
        pinchDistance = level * 4;
        applyLevel(level);
        currentLevel=level;
      }

      bool commitLevel() {
        #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
          if (!applyLevel(currentLevel)) return false;
        #endif
        int8_t saved=0, old=0;
        config.get(Config::Ident::FRONT_LIGHT_SAVED,&saved);
        config.get(Config::Ident::FRONT_LIGHT,&old);
        if (saved==1 && old==currentLevel) return true;
        config.put(Config::Ident::FRONT_LIGHT,static_cast<int8_t>(currentLevel));
        config.put(Config::Ident::FRONT_LIGHT_SAVED,int8_t(1));
        if (!config.save()) {
          config.put(Config::Ident::FRONT_LIGHT,old);
          config.put(Config::Ident::FRONT_LIGHT_SAVED,saved);
          return false;
        }
        saveLitLevel(currentLevel);
        return true;
      }

      auto adjust(int16_t value) -> void {
        pinchDistance = std::clamp<int>(pinchDistance + value, 0, MAX_LIT_LEVEL * 4);
        int16_t val = (pinchDistance > 0) ? pinchDistance / 4 : 0;

        uint8_t litLevel = (val > MAX_LIT_LEVEL) ? MAX_LIT_LEVEL : val;

        if (applyLevel(litLevel)) {
          currentLevel=litLevel;
          saveLitLevel(litLevel);
        } else {
          setLevel(currentLevel);
        }

        LOG_D("Adjust: {}, litLevel: {}", value, litLevel);
      }

      auto turnOff() -> void {
        applyLevel(0);
      }
  };

  #if __BACK_LIT__
    BackLit backLit;
  #else
    extern BackLit backLit;
  #endif

#endif
