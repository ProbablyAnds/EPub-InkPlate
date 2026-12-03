#pragma once
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
#include "inkplate_platform.hpp"
#include "esp_timer.h"
#include "helpers/reader_battery.hpp"
#include "esp_rom_sys.h"
#include "driver/rtc_io.h"
#include <cstring>

namespace Original6Plus {
inline bool panelReady=false, rtcDetected=true;
// Original 6PLUS Wire::setup uses I2C_NUM_1 and external pulls on these pads.
constexpr auto sda = GPIO_NUM_21;
constexpr auto scl = GPIO_NUM_22;

struct BusSample { int data, clock; unsigned edges; };

inline BusSample sampleBus(unsigned durationUs) {
  BusSample sample{gpio_get_level(sda), gpio_get_level(scl), 0};
  const auto stop = esp_timer_get_time() + durationUs;
  do {
    esp_rom_delay_us(5);
    const int data = gpio_get_level(sda), clock = gpio_get_level(scl);
    if (sample.data != data || sample.clock != clock) ++sample.edges;
    sample.data = data;
    sample.clock = clock;
  } while (esp_timer_get_time() < stop);
  return sample;
}

inline void busTrace(const char *stage, const BusSample &sample, unsigned pulses = 0) {
  printf("\nRR-I2C %s %d,%d,%u,%u\n", stage, sample.data, sample.clock, sample.edges, pulses);
}
inline void tracePins(const char *stage) { busTrace(stage, sampleBus(100)); }

inline bool passiveBootBus() {
  gpio_config_t pads{};
  pads.pin_bit_mask = (1ULL << sda) | (1ULL << scl);
  pads.mode = GPIO_MODE_INPUT;
  if (gpio_config(&pads) != ESP_OK) return false;
  esp_rom_delay_us(10);
  auto idle = sampleBus(1000);
  busTrace("boot", idle);
  if (idle.data && idle.clock && !idle.edges) return true;
  idle = sampleBus(25000);
  busTrace("settled", idle);
  return idle.data && idle.clock && !idle.edges;
}

struct PeripheralAck {
  esp_err_t mcp, rtc;
  bool ready() const { return mcp == ESP_OK && rtc == ESP_OK; }
};
inline PeripheralAck probe(i2c_master_bus_handle_t bus, const char *stage, int64_t start, unsigned attempt) {
  // Fixed onboard addresses from inkplate_platform.hpp. Address-only writes do not change registers.
  PeripheralAck ack{};
  ack.mcp = i2c_master_probe(bus, 0x20, 50);
  ack.rtc = i2c_master_probe(bus, 0x51, 50);
  printf("\nRR-ACK %s %u,%d,%d,%lld\n", stage, attempt, int(ack.mcp), int(ack.rtc),
         static_cast<long long>((esp_timer_get_time() - start) / 1000));
  return ack;
}
inline bool traceAck(const char *stage) {
  i2c_master_bus_handle_t bus = nullptr;
  if (i2c_master_get_bus_handle(I2C_NUM_1, &bus) != ESP_OK) return false;
  const auto ack=probe(bus,stage,esp_timer_get_time(),1);
  return ack.mcp==ESP_OK && (!rtcDetected || ack.rtc==ESP_OK);
}
inline const char *waitForPeripherals() {
  i2c_master_bus_handle_t bus = nullptr;
  if (i2c_master_get_bus_handle(I2C_NUM_1, &bus) != ESP_OK) return "i2c-handle";
  const int64_t start = esp_timer_get_time();
  bool reset = false;
  for (unsigned attempt = 1; attempt <= 12; ++attempt) {
    const auto ack = probe(bus, "boot", start, attempt);
    if (ack.ready()) return nullptr;
    if (attempt>=3 && ack.mcp==ESP_OK && ack.rtc!=ESP_OK) {
      rtcDetected=false;
      return nullptr;
    }
    // A single addressing failure does not justify resetting a responding bus.
    if (attempt >= 3 && !reset && ack.mcp != ESP_OK && ack.rtc != ESP_OK) {
      const auto idle = sampleBus(1000);
      if (idle.clock && idle.data && !idle.edges) {
        const auto status = i2c_master_bus_reset(bus);
        printf("\nRR-I2C-RESET %d\n", int(status));
        if (status != ESP_OK) return "i2c-controller-reset";
        reset = true;
      }
    }
    if (attempt < 12) vTaskDelay(pdMS_TO_TICKS(150));
  }
  return "i2c-peripheral-ack";
}

// Preserve the pinned platform setup order and use the original drivers for all operation.
inline const char *setup() {
  // The board's sleep/restart paths isolate SD MISO (GPIO12), and EXT0 owns the
  // touch interrupt pad (GPIO36) across deep sleep. Restore the digital mux before I/O.
  if (rtc_gpio_hold_dis(GPIO_NUM_12) != ESP_OK || rtc_gpio_deinit(GPIO_NUM_12) != ESP_OK ||
      rtc_gpio_hold_dis(TouchScreen::INTERRUPT_PIN) != ESP_OK ||
      rtc_gpio_deinit(TouchScreen::INTERRUPT_PIN) != ESP_OK) return "platform-rtc-pads";
  if (!passiveBootBus()) return "i2c-busy";
  wire.setup();
  tracePins("wire");
  if (const char *failure = waitForPeripherals()) return failure;
  if (!e_ink.setup()) return "platform-display";
  panelReady=true;
  tracePins("display");
  if (!traceAck("display")) return "i2c-after-display";
  ReaderBattery::ready=battery.setup();
  tracePins("battery");
  if (!traceAck("battery")) return "i2c-after-battery";
  if (!touch_screen.setup(true)) {
    tracePins("touch-fail");
    traceAck("touch-fail");
    return "touch-driver";
  }
  if (!front_light.setup()) return "platform-frontlight";
  if (rtcDetected) rtc.setup();
  return nullptr;
}
}
#endif
