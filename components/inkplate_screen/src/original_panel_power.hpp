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

template <typename BlockInput>
bool start(BlockInput blockInput) {
  allowDischarge();
  if (powerGood()) return true;
  blockInput();
  allowDischarge();
  uint8_t faults[2]{}, pg = 0xff;
  // TPS65186 8.3.7: after a shutdown fault, read INT1 and INT2 before the next PWRUP edge.
  // Keep WAKEUP in its original-board standby state and leave the sequencer and VCOM settings alone.
  Wire::enter();
  static WireDevice pmic(0x48);
  const bool observed = pmic.is_initialized() && pmic.cmd_read(0x0f, &pg, 1, 50) &&
                        pmic.cmd_read(0x07, faults, sizeof(faults), 50);
  Wire::leave();
  constexpr uint8_t thermal = (1u << 6) | (1u << 5);
  constexpr uint8_t vcomFault = 1u << 2;
  bool recovered = false;
  if (observed && pg == 0 && !(faults[0] & thermal) && !(faults[1] & vcomFault) &&
      e_ink.get_panel_state() == EInk::PanelState::OFF && PanelFrontlight::reduce() && PanelFrontlight::prepare()) {
    recovered = powerGood(); // Exactly one new power-up edge following verified shutdown and load settling.
  }
  std::printf("RRTRACE panel-recovery %d,%d,%d,%d\n", observed ? int(faults[0]) : -1,
              observed ? int(faults[1]) : -1, observed ? int(pg) : -1, int(recovered));
  return recovered;
}
}
#endif
