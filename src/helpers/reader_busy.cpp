#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "helpers/reader_busy.hpp"
#include "viewers/reader_shell.hpp"
#include <atomic>
#if INKPLATE_6PLUS
#include "controllers/original_touch.hpp"
#include "helpers/reader_selftest.hpp"
#include "panel_frontlight.hpp"
#endif

namespace ReaderBusy {
namespace {
// The UI task owns the scopes and paints the panel. The touch producer and
// qualification task can observe state without accessing the framebuffer.
unsigned depth = 0;
unsigned touchHolds = 0;
std::atomic<bool> blocked{};
std::atomic<Action> current{Action::Waveform};
std::atomic<uint32_t> sequence{}, painted{};

bool paintNotice() {
  auto page = Page::Make(appFonts);
  if (!page) return false;
  page->setComputeMode(Page::ComputeMode::DISPLAY);
  page->start(Page::Format{});
  ReaderShell::box(*page, 38, 441, 682, 139, true);
  ReaderShell::center(*page, "Changes are in progress, please wait", 379, 525, 12);
  page->paint(false, true);
#if INKPLATE_6PLUS
  if (!screen.lastUpdateSucceeded()) return false;
#endif
#if EPUB_LINUX_BUILD
  if (auto *window = gtk_widget_get_window(GTK_WIDGET(screen.getPicture()))) {
    // Present the queued GTK redraw without dispatching queued input into the caller.
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gdk_window_process_updates(window, true);
    G_GNUC_END_IGNORE_DEPRECATIONS
    gdk_display_flush(gdk_window_get_display(window));
  }
#endif
  return true;
}

bool enter(Action operation) {
  if (depth++ != 0) return false;
  current.store(operation);
  blocked.store(true);
  ++sequence;
  return true;
}

void leave() {
  if (depth && --depth == 0) blocked.store(false);
}

void sourceBarrier(bool enabled) {
#if INKPLATE_6PLUS
  OriginalTouch::setBusy(enabled);
#else
  (void)enabled;
#endif
}

void fence() {
  if (touchHolds) return;
  sourceBarrier(true);
  sourceBarrier(false);
}
}

bool active() { return blocked.load(); }
Action action() { return current.load(); }
uint32_t generation() { return sequence.load(); }
uint32_t presentations() { return painted.load(); }

void begin(Action operation) {
  const bool outer = enter(operation);
  if (touchHolds++ == 0) {
    sourceBarrier(true);
#if INKPLATE_6PLUS
    PanelFrontlight::beginGroup();
#endif
  }
  if (outer && operation != Action::Waveform && paintNotice()) {
    ++painted;
#if INKPLATE_6PLUS
    ReaderSelfTest::busyPresented();
#endif
  }
}

void end() {
  if (!touchHolds) return;
  if (--touchHolds == 0) {
#if INKPLATE_6PLUS
    PanelFrontlight::endGroup();
#endif
    sourceBarrier(false);
  }
  leave();
}

Modal::Modal(Action operation) {
  enter(operation);
  fence();
}

Modal::~Modal() {
  fence();
  leave();
}
}
#endif
