#pragma once

#include <cstdint>

// Original 6PLUS fixture. Each interval brackets independent reads of the MCP23017
// GPIO pins and the frontlight DAC. A gap includes both adjacent transaction times.
struct FixtureLampObservation {
  static constexpr int64_t limitUs = 50000;
  // IDF takes a whole-tick wait for each transfer. Both registers share the
  // previous sample's start as their coverage deadline. A late successful read
  // is still rejected by the measured gap in covered().
  static int transferTimeoutMs(int64_t previousBegin, int64_t transferBegin, int tickMs) {
    const auto remaining = limitUs - (transferBegin - previousBegin);
    const int64_t tickUs = int64_t(tickMs) * 1000;
    return remaining > 0 ? int((remaining + tickUs - 1) / tickUs) * tickMs : tickMs;
  }

  unsigned reads{}, powered{}, windows{}, shortest{}, errors{}, disabled{};
  int first{-1}, last{-1}, minimum{-1}, maximum{-1};
  int64_t gapUs{};

  void sample(int64_t begin, int64_t end, bool valid, uint8_t gpioA, uint8_t gpioB, uint8_t wiper) {
    if (begin < 0 || begin < previousEnd || end < begin) { ++errors; return; }
    const auto gap = end - (previousBegin < 0 ? begin : previousBegin);
    if (gap > gapUs) gapUs = gap;
    previousBegin = begin;
    previousEnd = end;
    const bool enabled = gpioB & 0x08; // PB3, active-high lamp enable.
    if (!valid || (enabled && wiper > 63)) { ++errors; return; }
    const int level = enabled ? 63 - wiper : 0;
    // PA4 PWRUP and PA0 OE both high identify the powered, enabled raster.
    const bool active = (gpioA & 0x11) == 0x11;
    if (!reads) { first = minimum = maximum = level; beganPowered = active; }
    ++reads;
    last = level;
    if (level < minimum) minimum = level;
    if (level > maximum) maximum = level;
    if (!enabled) ++disabled;
    if (active) {
      if (!inWindow) ++windows;
      ++inWindow;
      ++powered;
    } else if (inWindow) {
      if (!shortest || inWindow < shortest) shortest = inWindow;
      inWindow = 0;
    }
  }

  bool stable(unsigned target, unsigned full, unsigned partial) const {
    return covered() && minimum == int(target) && maximum == int(target) &&
           disabled == (target ? 0u : reads) && windows && windows == full + partial && shortest >= 3;
  }

  bool sawIdleDip(unsigned target, unsigned low) const {
    return covered() && !windows && !disabled && first == int(target) && last == int(target) &&
           minimum == int(low) && minimum < maximum && maximum == int(target) && reads >= 5;
  }

private:
  int64_t previousBegin{-1}, previousEnd{-1};
  unsigned inWindow{};
  bool beganPowered{};
  bool covered() const { return reads && !errors && !beganPowered && !inWindow && gapUs <= limitUs; }
};
