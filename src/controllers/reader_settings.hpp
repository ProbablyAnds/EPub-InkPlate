#pragma once
#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "viewers/reader_shell.hpp"
#include "viewers/reading_form.hpp"
#include <atomic>

class ReaderSettings {
public:
  void open(ReaderShell::Tab tab);
  void all();
  void hostOnline();
  void afterTransition();
  void enter();
  void inputEvent(const EventMgr::Event &event);
  void leave(bool sleep = false);
  bool wantsSlider(uint16_t x,uint16_t y) const;
  bool showingDrawer() const { return view==View::Drawer; }
private:
  enum class View { Drawer, All, Display, Status, Type, HostOnline, HostNetwork };
  View view{View::Drawer};
  ReaderShell::Tab caller{ReaderShell::Tab::Library};
  bool second{}, fromDrawer{}, holding{}, restorePending{};
  int dragStart{};
  // Read by the ELAN input worker only for contact capture.
  std::atomic_int sliderZone{};
  ReadingForm type;
  std::string notice;
  void go(View next);
  void draw();
  void close();
  void restoreDrawer();
  void slider(int px,bool commit);
  void network(bool settings);
  void rotate(bool portrait);
};
extern ReaderSettings readerSettings;
#endif
