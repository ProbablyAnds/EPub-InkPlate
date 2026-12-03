#pragma once
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS

#include "inkplate_platform.hpp"
#include "esp_timer.h"
#include <algorithm>
#include <cstdint>

// The panel supply and lamp share VIN on the original 6PLUS. Keep the selected
// brightness separate from the level applied while the panel supplies start.
namespace PanelFrontlight {
// The owner Library completed cold and warm updates at 32; 40 reset after idle.
constexpr uint8_t steadyLevel = 32;
constexpr uint8_t refreshLevel = 12;
constexpr unsigned settleMs = 1600;
inline uint8_t requested{}, applied{};
inline bool reduced{}, appliedKnown{true};
inline unsigned groups{};
inline int64_t readyAt{}, recentHighUntil{};
struct GuardSample { uint32_t sequence{}, heldMs{}; uint8_t level{}; };
inline GuardSample lastGuard;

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

inline bool apply(uint8_t level) {
  if (appliedKnown && level == applied) return true;
  appliedKnown = false;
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
    if (matches(level)) {
      if (applied > steadyLevel && level <= steadyLevel)
        recentHighUntil = esp_timer_get_time() + int64_t(settleMs) * 1000;
      applied = level;
      appliedKnown = true;
      return true;
    }
  }
  return false;
}

inline void request(uint8_t level) {
  if (requested > steadyLevel && level <= steadyLevel)
    recentHighUntil = esp_timer_get_time() + int64_t(settleMs) * 1000;
  requested = level;
  apply(reduced ? std::min(level, refreshLevel) : level);
}

inline bool needsWindow() {
  return reduced || !appliedKnown || requested > steadyLevel || esp_timer_get_time() < recentHighUntil;
}

inline bool reduce() {
  const uint8_t cap = std::min(requested, refreshLevel);
  if (appliedKnown && applied == cap) {
    appliedKnown = matches(cap);
    if (reduced && readyAt && appliedKnown) return true;
  }
  reduced = true;
  readyAt = 0;
  if (!apply(cap)) return false;
  readyAt = esp_timer_get_time() + int64_t(settleMs) * 1000;
  return true;
}

inline void initialLevel(uint8_t level) {
  requested = level;
  if (needsWindow()) reduce();
  else apply(level);
}

inline bool prepare() {
  if (!needsWindow()) return true;
  if (!reduce()) return false;
  const auto remaining = readyAt - esp_timer_get_time();
  if (remaining > 0) vTaskDelay(pdMS_TO_TICKS((remaining + 999) / 1000) + 1);
  // A missed DAC write or a changed enable must stop the PMIC from starting.
  const uint8_t cap = std::min(requested, refreshLevel);
  if (!matches(cap)) {
    appliedKnown = false;
    readyAt = 0;
    return false;
  }
  ++lastGuard.sequence;
  lastGuard.heldMs = static_cast<uint32_t>((esp_timer_get_time() - readyAt) / 1000 + settleMs);
  lastGuard.level = cap;
  return true;
}

inline bool restore() {
  if (!reduced || groups) return appliedKnown;
  vTaskDelay(pdMS_TO_TICKS(100));
  bool ok = true;
  if (appliedKnown) {
    for (unsigned level = applied ? applied : 1; ok && level < requested; level += 8) {
      ok = apply(level);
      if (ok) vTaskDelay(pdMS_TO_TICKS(30));
    }
  }
  if (ok) ok = apply(requested);
  reduced = false;
  readyAt = 0;
  return ok;
}

inline void beginGroup() { ++groups; }
inline void endGroup() {
  if (groups) --groups;
  restore();
}
}
#endif
