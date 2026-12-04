#pragma once
#include <cstdint>

namespace ReaderBusy {
enum class Action { Refresh, Display, Orientation, Opening, Layout, Index, Storage, Waveform, Network, Clock,
                    RemoveFiles, StopUpload };

// Foreground operations nest. Waveform guards the physical refresh without drawing another frame.
void begin(Action action);
void end();
bool active();
Action action();
uint32_t generation();
uint32_t presentations();

class Scope {
public:
  explicit Scope(Action action) { begin(action); }
  ~Scope() { end(); }
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;
};

// A foreground progress screen consumes its own Cancel control. Contacts from
// its caller and contacts still queued when the progress screen closes are discarded.
class Modal {
public:
  explicit Modal(Action action);
  ~Modal();
  Modal(const Modal &) = delete;
  Modal &operator=(const Modal &) = delete;
};
} // namespace ReaderBusy
