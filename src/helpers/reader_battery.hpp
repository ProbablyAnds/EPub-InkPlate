#pragma once
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
#include "battery.hpp"
#include "helpers/battery_policy.hpp"
#include "models/card_writer.hpp"
#include "esp_timer.h"
#include <cmath>
#include <limits>
namespace ReaderBattery {
inline bool ready = false;
struct Sample { int64_t at; double volts; };
inline Sample sample() {
  const auto unknown=std::numeric_limits<double>::quiet_NaN();
  if (!ready) return {-1,unknown};
  static int64_t last = -10000000;
  static double volts = 0;
  const auto now=esp_timer_get_time();
  if (now-last>=10000000) { volts=battery.read_level();last=now; }
  return {last,std::isfinite(volts) && volts>=2 && volts<=5 ? volts : unknown};
}
inline double voltage() { return sample().volts; }
inline constexpr Charging charging() { return chargeState(false,std::nullopt); }
inline Policy policy(productionCalibration);
// Foreground only. Workers read the atomic admission bit and never touch the ADC.
inline bool pollCritical() {
  if (!policy.qualified()) return false;
  auto reading=sample();
  if (reading.at>=0)
    policy.observe(std::isfinite(reading.volts)?int(std::lround(reading.volts*1000)):-1,reading.at/1000);
  const bool critical=policy.level()==Level::Critical;
  if (critical!=CardWriter::powerPaused()) CardWriter::pauseForPower(critical);
  return critical;
}
}
#endif
