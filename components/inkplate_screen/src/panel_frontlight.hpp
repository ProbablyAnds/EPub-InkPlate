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
inline bool reduced{};
inline unsigned groups{};
inline int64_t readyAt{};

inline void apply(uint8_t level) {
  if (level == applied) return;
  if (level) front_light.set_level(level);
  else front_light.disable();
  applied = level;
}

inline void request(uint8_t level) {
  requested = level;
  apply(reduced ? std::min(level, refreshLevel) : level);
}

inline bool needsWindow() { return requested > steadyLevel; }

inline void reduce() {
  reduced = true;
  apply(refreshLevel);
  readyAt = esp_timer_get_time() + settleMs * 1000;
}

inline void initialLevel(uint8_t level) {
  requested = level;
  if (needsWindow()) reduce();
  else apply(level);
}

inline void prepare() {
  if (!needsWindow()) return;
  if (!reduced) reduce();
  const auto remaining = readyAt - esp_timer_get_time();
  if (remaining > 0) vTaskDelay(pdMS_TO_TICKS((remaining + 999) / 1000) + 1);
}

inline void restore() {
  if (!reduced || groups) return;
  vTaskDelay(pdMS_TO_TICKS(100));
  for (unsigned level = applied ? applied : 1; level < requested; level += 8) {
    apply(level);
    vTaskDelay(pdMS_TO_TICKS(30));
  }
  apply(requested);
  reduced = false;
}

inline void beginGroup() { ++groups; }
inline void endGroup() {
  if (groups) --groups;
  restore();
}
}
#endif
