#pragma once
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS

#include "inkplate_platform.hpp"
#include <cstdint>

namespace PanelFrontlight {
inline uint8_t selected{};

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

// Called only for a requested change or after physical readback failed. The
// first vendor write and the single repair both target the exact selection.
inline bool writeSelected() {
  const auto level = selected;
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

inline bool request(uint8_t level) {
  if (level > 63) return false;
  selected = level;
  return matchesSelected() || writeSelected();
}
}
#endif
