#pragma once
#include "helpers/reader_busy.hpp"

// Exercise the normal GTK renderer and application dispatcher. Raw held contacts
// are qualified separately by the original touch producer on the device.
static void checkBusyInput() {
  using namespace ReaderBusy;
  const auto before = generation();
  const auto notices = presentations();
  const auto library = AppController::Ctrl::DIR;
  const auto titleInk = ink(24, 46, 705, 98);
  {
    Scope operation(Action::Refresh);
    check(active() && action() == Action::Refresh && generation() == before + 1 && presentations() == notices + 1,
          "a slow foreground action visibly presents one wait frame before it proceeds");
    check(titleInk > 50 && ink(24, 46, 705, 98) == titleInk && ink(48, 485, 662, 61) > 150,
          "the wait notice preserves the caller header and draws legible ink inside its outline");
    capture("changes-in-progress");
    {
      Scope physicalClean(Action::Waveform);
      tap(473, 974);
      check(appController.current() == library && presentations() == notices + 1,
            "the nested physical waveform neither dispatches a tap nor paints another notice");
    }
    check(active(), "ending a nested waveform keeps the enclosing operation guarded");
  }
  check(!active(), "the final foreground scope releases input");
  {
    Modal progress(Action::Index);
    tap(473, 974);
    check(active() && appController.current() == library && presentations() == notices + 1,
          "a cancellable progress screen isolates its underlying controller");
  }
  tap(473, 974);
  check(appController.current() == AppController::Ctrl::SYSTEM && !active(),
        "the first fresh navigation tap after the wait opens Storage");
}
