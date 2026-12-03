#pragma once
#include <atomic>

// Serialize operations which publish, remove or rebuild books on the mounted card.
namespace CardWriter {
constexpr unsigned activeBit=1, powerBit=2;
inline std::atomic<unsigned> state{};
class Lease {
  bool acquired;
public:
  Lease() {
    unsigned expected=0;
    acquired=state.compare_exchange_strong(expected,activeBit,std::memory_order_acq_rel);
  }
  Lease(const Lease &) = delete;
  Lease &operator=(const Lease &) = delete;
  explicit operator bool() const { return acquired; }
  ~Lease() { if (acquired) state.fetch_and(~activeBit,std::memory_order_release); }
};
inline bool busy() { return state.load(std::memory_order_acquire) & activeBit; }
inline bool powerPaused() { return state.load(std::memory_order_acquire) & powerBit; }
inline void pauseForPower(bool paused) {
  if (paused) state.fetch_or(powerBit,std::memory_order_acq_rel);
  else state.fetch_and(~powerBit,std::memory_order_acq_rel);
}
}
