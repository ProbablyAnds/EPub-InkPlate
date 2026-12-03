#pragma once
#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "controllers/event_mgr.hpp"
#include "models/page_locs.hpp"
#include "viewers/keyboard_viewer.hpp"
#include "viewers/reading_form.hpp"
#include "viewers/reader_shell.hpp"
#include <atomic>
#include <chrono>

class ReaderOverlay {
public:
  bool input(const EventMgr::Event &event);
  void reset();
  bool visible() const;
  bool toolbarVisible() const { return view == View::Tools || view == View::Light; }
  bool lightVisible() const { return view == View::Light; }
  bool sliderHeld() const { return brightness.held(); }
  bool wantsSlider(uint16_t x, uint16_t y) const;
  unsigned waitMs() const;
  void expire();
private:
  enum class View { Page, Tools, Light, Contents, Marks, Progress, Jump, ConfirmJump, Remove, Finish, Type };
  View view{View::Page};
  std::atomic_bool sliderVisible{};
  ReaderShell::BrightnessDrag brightness;
  int listPage{}, pendingPage{}, selectedMark{};
  std::chrono::steady_clock::time_point deadline{};
  std::string message;
  KeyboardViewer keyboard;
  ReadingForm type;
  void drawTools();
  void drawMenu();
  void show(View next);
  void dismiss();
  void restartTimer();
  void finishLight(int designX);
};
extern ReaderOverlay readerOverlay;
#endif
