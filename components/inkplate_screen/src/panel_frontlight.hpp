#pragma once
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS

#include "inkplate_platform.hpp"
#include <cstdint>

namespace PanelFrontlight {
inline uint8_t selected{};
inline bool firstFrameOff{};
using SelectionAction = void (*)(uint8_t);
inline SelectionAction onSelectionVerified{};

inline bool readRegister(i2c_master_dev_handle_t &device, uint8_t address, uint8_t reg, uint8_t &value) {
  if (!device) {
    i2c_master_bus_handle_t bus = nullptr;
    i2c_master_dev_handle_t created = nullptr;
    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = address;
    config.scl_speed_hz = 100000;
    config.scl_wait_us = 500;
    if (i2c_master_get_bus_handle(I2C_NUM_1, &bus) != ESP_OK ||
        i2c_master_bus_add_device(bus, &config, &created) != ESP_OK) return false;
    device = created;
  }
  return i2c_master_transmit_receive(device, &reg, 1, &value, 1, 50) == ESP_OK;
}

inline bool matches(uint8_t level) {
  static i2c_master_dev_handle_t mcp{}, dac{};
  uint8_t pins = 0, raw = 0;
  Wire::enter();
  bool ok = readRegister(mcp, 0x20, 0x13, pins) && bool(pins & 0x08) == (level != 0);
  if (ok && level) ok = readRegister(dac, 0x2e, 0, raw) && raw == 63 - level;
  Wire::leave();
  return ok;
}

inline bool matchesSelected() { return matches(selected); }
inline uint8_t frameLevel() { return firstFrameOff ? selected : 0; }

// Both the first vendor write and the single repair use the same physical target.
inline bool writeLevel(uint8_t level) {
  for (unsigned attempt = 0; attempt < 2; ++attempt) {
    if (attempt) {
      // The vendor caches enable and discards write errors. Repair the physical
      // enable pin on the one retry, preserving the other MCP outputs.
      Wire::enter();
      io_expander_int.digital_write(IOExpander::Pin::IOPIN_11, level ? IOExpander::SignalLevel::HIGH :
                                                                   IOExpander::SignalLevel::LOW);
      Wire::leave();
      if (level) vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (level) front_light.set_level(level);
    else front_light.disable();
    if (matches(level)) return true;
  }
  return false;
}

template <class BlockInput>
bool verifyLevel(uint8_t level, BlockInput blockInput) {
  if (matches(level)) return true;
  blockInput();
  return writeLevel(level);
}

template <class BlockInput>
bool confirmSelection(BlockInput blockInput) {
  if (!verifyLevel(selected,blockInput)) return false;
  if (onSelectionVerified) {
    auto notify=onSelectionVerified;
    onSelectionVerified=nullptr;
    notify(selected);
  }
  return true;
}

inline bool request(uint8_t level) {
  if (level > 63) return false;
  if (selected!=level) onSelectionVerified=nullptr;
  selected = level;
  return firstFrameOff ? confirmSelection([]{}) : verifyLevel(0,[]{});
}

inline bool panelIsOff() {
  if (e_ink.get_panel_state()!=EInk::PanelState::OFF) return false;
  static i2c_master_dev_handle_t mcp{}, pmic{};
  uint8_t pins{}, pg{};
  Wire::enter();
  // MCP GPIOA PA4=PWRUP and PA0=OE. PG is a live register, with no fault-clear side effect.
  const bool off = readRegister(mcp,0x20,0x12,pins) && !(pins & 0x11) &&
                   readRegister(pmic,0x48,0x0f,pg) && pg==0;
  Wire::leave();
  return off;
}

// Called only after the production waveform returns. Keep this gate across mode,
// orientation and menu changes. A reset, including deep-sleep wake, starts it anew.
template <class BlockInput>
bool afterFrame(BlockInput blockInput) {
  if (!firstFrameOff) {
    if (!panelIsOff()) return false;
    if (!matches(0)) {
      blockInput();
      writeLevel(0);
      return false; // The first completed dark waveform still needs confirmation.
    }
    firstFrameOff=true;
  }
  return confirmSelection(blockInput);
}
}
#endif
