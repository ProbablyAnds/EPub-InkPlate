#pragma once

#include <cstddef>
#include <cstdint>
#include "esp_timer.h"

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

using i2c_master_bus_handle_t = int *;
using i2c_master_dev_handle_t = const uint8_t *;
constexpr int ESP_OK=0, I2C_NUM_1=1, I2C_ADDR_BIT_LEN_7=7;
struct i2c_device_config_t { int dev_addr_length, device_address, scl_speed_hz, scl_wait_us; };
int i2c_master_get_bus_handle(int index, i2c_master_bus_handle_t *bus);
int i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg, i2c_master_dev_handle_t *dev);
int i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *reg, size_t tx, uint8_t *out, size_t rx, int timeout);

struct IOExpander {
  enum class Pin { IOPIN_11 };
  enum class SignalLevel { HIGH, LOW };
  void digital_write(Pin pin, SignalLevel state);
};
struct FrontLight { void set_level(uint8_t level); void disable(); };
extern IOExpander io_expander_int;
extern FrontLight front_light;
