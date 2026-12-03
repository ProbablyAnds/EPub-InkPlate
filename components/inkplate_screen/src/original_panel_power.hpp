#pragma once

#if INKPLATE_6PLUS
#include "inkplate_platform.hpp"
#include "panel_frontlight.hpp"
#include "esp_timer.h"
#include <cstdio>

namespace OriginalPanelPower {
inline int64_t lastShutdownUs{};

inline void finished() { lastShutdownUs = esp_timer_get_time(); }

inline void allowDischarge() {
  // TPS65186, page 17: the negative boost stays up for 50 ms after the final down strobe.
  // A zero PG register can precede this interval. Our board rejected adjacent mode-change frames.
  constexpr int64_t gapUs = 100000;
  const auto remaining = lastShutdownUs + gapUs - esp_timer_get_time();
  if (lastShutdownUs && remaining > 0)
    vTaskDelay(pdMS_TO_TICKS((remaining + 999) / 1000) + 1);
}

inline bool powerGood() {
  Wire::enter();
  const bool ready = e_ink.turn_on();
  Wire::leave();
  if (!ready) finished(); // The original driver lowers PWRUP and returns the panel to OFF on timeout.
  return ready;
}

struct Status {
  uint8_t pg{0xff}, faults[2]{};
  bool read() {
    Wire::enter();
    static WireDevice pmic(0x48);
    const bool ok = pmic.is_initialized() && pmic.cmd_read(0x0f, &pg, 1, 50) &&
                    pmic.cmd_read(0x07, faults, sizeof(faults), 50);
    Wire::leave();
    return ok;
  }
  bool hot() const { return (faults[0] & 0x60) != 0; } // TSD or early thermal warning.
  bool shutdownFault() const {
    return hot() || (faults[0] & 0x04) || (faults[1] & 0xa4); // UVLO, VB_UV, VN_UV or VCOMF.
  }
};

inline void shutDown() {
  Wire::enter();
  e_ink.turn_off();
  Wire::leave();
  finished();
}

template <typename BlockInput>
bool start(BlockInput blockInput) {
  allowDischarge();
  if (powerGood()) return true;
  blockInput();
  allowDischarge();
  // TPS65186 8.3.7: after a shutdown fault, read INT1 and INT2 before the next PWRUP edge.
  // Keep WAKEUP in its original-board standby state and leave the sequencer and VCOM settings alone.
  Status first;
  const bool observed = first.read();
  bool recovered = false;
  if (observed && first.pg == 0 && !first.hot() &&
      e_ink.get_panel_state() == EInk::PanelState::OFF && PanelFrontlight::reduce() && PanelFrontlight::prepare()) {
    // The interrupt latches record past events. A persistent fault reasserts after a read (8.3.9).
    // Confirm it is clear at rest and confirm power-good again with the rails actually enabled.
    vTaskDelay(1); // Longer than the PMIC's 32 µs fault reassertion interval.
    Status standby;
    if (standby.read() && standby.pg == 0 && !standby.shutdownFault() && powerGood()) {
      vTaskDelay(pdMS_TO_TICKS(10) + 1);
      Status active;
      recovered = active.read() && active.pg == 0xfa && !active.shutdownFault();
      if (!recovered) shutDown();
      std::printf("RRTRACE panel-recheck 1,%u,%u,%u\n", unsigned(active.faults[0]),
                  unsigned(active.faults[1]), unsigned(active.pg));
    } else {
      std::printf("RRTRACE panel-recheck 0,%u,%u,%u\n", unsigned(standby.faults[0]),
                  unsigned(standby.faults[1]), unsigned(standby.pg));
    }
  }
  std::printf("RRTRACE panel-recovery %d,%d,%d,%d\n", observed ? int(first.faults[0]) : -1,
              observed ? int(first.faults[1]) : -1, observed ? int(first.pg) : -1, int(recovered));
  return recovered;
}
}
#endif
