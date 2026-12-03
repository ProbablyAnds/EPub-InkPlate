#pragma once
#include <cstdint>
#include <optional>

namespace ReaderBattery {
struct Calibration {
  uint16_t criticalMv{}, warningMv{}, recoveryMv{};
  uint8_t confirmations{};
  uint32_t minIntervalMs{}, maxGapMs{};
  constexpr bool qualified() const {
    return criticalMv && criticalMv<warningMv && warningMv<recoveryMv &&
           confirmations>=2 && minIntervalMs && maxGapMs>=minIntervalMs;
  }
};
// No discharge thresholds or reliable charge-status signal have been qualified for the fitted pack.
inline constexpr Calibration productionCalibration{};
enum class Charging { Unknown, Charging, NotCharging };
constexpr Charging chargeState(bool signalQualified,std::optional<bool> liveSignal) {
  if (!signalQualified || !liveSignal.has_value()) return Charging::Unknown;
  return *liveSignal ? Charging::Charging : Charging::NotCharging;
}
constexpr const char *chargeLabel(Charging state) {
  switch (state) {
  case Charging::Charging: return "charging";
  case Charging::NotCharging: return "not charging";
  default: return "charging state unavailable";
  }
}
enum class Level { Unknown, Normal, Low, Critical };
class Policy {
  Calibration calibration;
  Level level_ = Level::Unknown, candidate = Level::Unknown;
  uint8_t count{};
  uint64_t lastSample{}, lastAttempt{};
  bool sampled{}, validSample{}, attempted{}, dismissed{}, saved{};
public:
  explicit constexpr Policy(Calibration measured) : calibration(measured) {}
  bool qualified() const { return calibration.qualified(); }
  Level level() const { return level_; }
  bool warning() const { return level_==Level::Low && !dismissed; }
  void dismiss() { if (level_==Level::Low) dismissed=true; }

  void observe(int millivolts,uint64_t timestampMs) {
    if (!qualified() || (sampled && timestampMs<=lastSample)) return;
    if (millivolts>0 && sampled && timestampMs-lastSample<calibration.minIntervalMs) return;
    if (!sampled || timestampMs-lastSample>calibration.maxGapMs) count=0;
    sampled=true;
    lastSample=timestampMs;
    validSample=millivolts>0;
    if (!validSample) { count=0; return; }
    Level next;
    if (millivolts<=calibration.criticalMv) next=Level::Critical;
    else if (millivolts>=calibration.recoveryMv) next=Level::Normal;
    else if (level_==Level::Critical) next=Level::Critical;
    else if (millivolts<=calibration.warningMv || level_==Level::Low) next=Level::Low;
    else next=Level::Normal;
    if (next==level_) { count=0; return; }
    if (!count || next!=candidate) { candidate=next; count=1; }
    else ++count;
    if (count<calibration.confirmations) return;
    level_=next;
    count=0;
    saved=dismissed=attempted=false;
  }

  template<class Checkpoint> bool saveWarning(Checkpoint checkpoint) {
    if (level_==Level::Low && !saved) saved=checkpoint();
    return saved;
  }
  // Once admissions are blocked, existing writers may complete their abort/publication and release.
  // Do not sleep after a failed checkpoint. Fresh readings allow retry or confirmed recovery.
  template<class Prepare, class Sleep> bool attemptSleep(bool writerActive,Prepare prepare,Sleep sleep) {
    if (level_!=Level::Critical || !validSample || writerActive || (attempted && lastAttempt==lastSample)) return false;
    attempted=true;
    lastAttempt=lastSample;
    if (!prepare()) return false;
    sleep();
    return true;
  }
};
}
