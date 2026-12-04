#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace Catalog {
enum class Phase { Preparing, Joining, Tunnel, Resolving, TLS, OpeningShelf, RequestingBook, Reading, Receiving, Checking, Indexing };
void phase(Phase step, int32_t total = -1);
Phase phase();
inline const char *progressStage(Phase p) {
  switch (p) {
  case Phase::Preparing: return "prepare";
  case Phase::Joining: case Phase::Tunnel: return "connect";
  case Phase::Resolving: return "resolve";
  case Phase::TLS: return "tls";
  case Phase::OpeningShelf: case Phase::Reading: return "shelf";
  case Phase::RequestingBook: case Phase::Receiving: return "transfer";
  case Phase::Checking: return "check";
  case Phase::Indexing: return "index";
  default: return nullptr;
  }
}

// A catalog operation may make several requests. Synchronize a new radio
// join with a previous EPUB progress refresh, which runs on the UI task.
class ProgressPaint {
public:
  void presented(Phase p, int64_t nowMs) { previous = p; lastPaint = nowMs; }
  void beginRequest(Phase first = Phase::Joining) {
    std::lock_guard lock(panel);
    received(0);
    shown = 0;
    newPhase = true;
    followingRequest = started;
    started = true;
    phase(first);
  }
  void received(size_t count) { transferred.store(count); }
  size_t bytes() const { return transferred.load(); }

  template <typename Paint> bool update(bool native, bool warmShelf, int64_t nowMs, int32_t expected, Paint paint) {
    std::lock_guard lock(panel);
    const auto current = phase();
    if (newPhase || observed!=current) {
      observed = current;
      since = nowMs;
      newPhase = false;
    }
    const size_t count = bytes();
    // Selecting a new request waits for this paint. An optional frame is safe
    // after authenticated response headers or while checking the card.
    if (current == Phase::Joining ||
        (native && current != Phase::Reading && current != Phase::Receiving && current != Phase::Checking))
      return false;
    const bool response = current == Phase::Reading || current == Phase::Receiving;
    if (response && expected > 0 && count >= static_cast<size_t>(expected)) return false;
    const bool smallBook = current == Phase::Receiving && expected > 0 && expected <= 64 * 1024;
    const bool deferredShelf = warmShelf || (followingRequest && current == Phase::Reading);
    const int64_t dwell = smallBook ? 3000 : deferredShelf ? 2400 : 900;
    if (nowMs-since < dwell || nowMs-lastPaint < 1800) return false;
    if (current == previous && (current != Phase::Receiving || count <= shown ||
        (shown && count - shown < 64 * 1024)))
      return false;
    paint(current, count);
    previous = current;
    shown = count;
    lastPaint = nowMs;
    return true;
  }

private:
  std::mutex panel;
  std::atomic<size_t> transferred{};
  Phase previous = Phase::Preparing;
  Phase observed = Phase::Preparing;
  bool newPhase = true, started = false, followingRequest = false;
  int64_t since = 0, lastPaint = -1800;
  size_t shown = 0;
};
} // namespace Catalog
