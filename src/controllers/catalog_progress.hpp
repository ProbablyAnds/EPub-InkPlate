#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace Catalog {
enum class Phase { Preparing, Joining, Tunnel, Resolving, TLS, Reading, Receiving, Checking, Indexing };
void phase(Phase step, int32_t total = -1);
Phase phase();

// A catalog operation may make several requests. Synchronize a new radio
// join with a previous EPUB progress refresh, which runs on the UI task.
class ProgressPaint {
public:
  void beginRequest() {
    std::lock_guard lock(panel);
    received(0);
    shown = 0;
    phase(Phase::Joining);
  }
  void received(size_t count) { transferred.store(count); }
  size_t bytes() const { return transferred.load(); }

  template <typename Paint> bool update(bool native, Paint paint) {
    std::lock_guard lock(panel);
    const auto current = phase();
    const size_t count = bytes();
    if (native && (current != Phase::Receiving || count <= shown))
      return false;
    if (current == previous && count == shown)
      return false;
    paint(current, count);
    previous = current;
    shown = count;
    return true;
  }

private:
  std::mutex panel;
  std::atomic<size_t> transferred{};
  Phase previous = Phase::Preparing;
  size_t shown = 0;
};
} // namespace Catalog
