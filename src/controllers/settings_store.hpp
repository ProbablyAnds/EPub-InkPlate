#pragma once
#include "nvs.h"
#include "reader_paths.hpp"

namespace SettingsStore {
// The catalog and Wi-Fi retain their existing owner schemas. Fixture writes
// require the current USB run to have claimed its own settings namespace.
#if INKPLATE_6PLUS
bool claimFixture();
bool clearFixture();
esp_err_t open(const char *ownerNamespace, nvs_open_mode_t mode, nvs_handle_t *handle);
#else
inline esp_err_t open(const char *ownerNamespace, nvs_open_mode_t mode, nvs_handle_t *handle) {
  return nvs_open(ownerNamespace, mode, handle);
}
#endif
}
