#pragma once

#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK

  #include "global.hpp"
  #include "config.hpp"
  #include <algorithm>
  #include "reader_paths.hpp"
  #include "inkplate_platform.hpp"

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
      bool lit;
      int16_t pinchDistance;

      // uint8_t getLitLevel() { return saved_lit_level; }
      // void    saveLitLevel(uint8_t level) { saved_lit_level = level; }

      #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
        uint8_t fixtureLevel = 20;
      #endif
      auto getLitLevel() -> uint8_t {
        #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
          if (ReaderPaths::fixtureProfile) return fixtureLevel;
        #endif
        return rtc.get_ram();
      }
      auto saveLitLevel(uint8_t level) -> void {
        #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
          if (ReaderPaths::fixtureProfile) { fixtureLevel = level; return; }
        #endif
        rtc.set_ram(level);
      }

    public:
      BackLit() : lit(false), pinchDistance(0) {}

      uint8_t requestedLevel() const { return currentLevel; }

      auto setup() -> bool {
        uint8_t litLevel = getLitLevel();
        int8_t saved=0, stored=-1;
        config.get(Config::Ident::FRONT_LIGHT_SAVED,&saved);
        config.get(Config::Ident::FRONT_LIGHT,&stored);
        if (saved==1 && stored>=0 && stored<=MAX_LIT_LEVEL) litLevel=stored;
        if (litLevel > MAX_LIT_LEVEL) { litLevel = DEFAULT_LIT_LEVEL; }
        if (litLevel > 0) {
          front_light.enable();
          front_light.set_level(litLevel);
          pinchDistance = litLevel * 4;
          lit           = true;
        } else {
          front_light.disable();
          lit = false;
        }
        currentLevel=litLevel;
        saveLitLevel(litLevel);

        return true;
      }

      void setLevel(uint8_t level) {
        level = std::min(level, MAX_LIT_LEVEL);
        pinchDistance = level * 4;
        if (level) {
          if (!lit) front_light.enable();
          front_light.set_level(level);
        } else {
          front_light.disable();
        }
        lit = level != 0;
        currentLevel=level;
      }

      bool commitLevel() {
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

        if (litLevel == 0) {
          if (lit) {
            lit = false;
            front_light.disable();
          }
        } else {
          if (!lit) {
            lit = true;
            front_light.enable();
          }
          front_light.set_level(litLevel);
          if (litLevel == MAX_LIT_LEVEL) { pinchDistance = MAX_LIT_LEVEL * 4; }
        }
        currentLevel=litLevel;
        saveLitLevel(litLevel);

        LOG_D("Adjust: {}, litLevel: {}", value, litLevel);
      }

      auto turnOff() -> void {
        lit = false;
        front_light.disable();
      }
  };

  #if __BACK_LIT__
    BackLit backLit;
  #else
    extern BackLit backLit;
  #endif

#endif
