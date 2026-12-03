#pragma once

#include <cstddef>
#include <cstdint>

namespace Wire { void enter(); void leave(); }

class WireDevice {
public:
  explicit WireDevice(uint8_t address);
  bool is_initialized() const { return true; }
  bool cmd_read(uint8_t reg, uint8_t *data, size_t size, int timeout);
};

struct EInk {
  enum class PanelState { OFF, ON };
  PanelState state = PanelState::OFF;
  PanelState get_panel_state() const { return state; }
  bool turn_on();
  void turn_off();
};
extern EInk e_ink;

namespace PanelFrontlight { bool reduce(); bool prepare(); }
