#pragma once

#include <cstdint>

int64_t esp_timer_get_time();
// The fixture uses a one-millisecond tick and advances virtual time on delay.
constexpr int64_t pdMS_TO_TICKS(int64_t ms) { return ms; }
void vTaskDelay(int64_t ticks);
