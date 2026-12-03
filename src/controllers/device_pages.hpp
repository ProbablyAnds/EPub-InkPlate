#pragma once
#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "controllers/event_mgr.hpp"
#include "models/card_storage.hpp"
#include "viewers/keyboard_viewer.hpp"

class DevicePages {
public:
  enum class View {
    Storage,
    Manage,
    Temporary,
    Confirm,
    Removal,
    Handling,
    Rebuild,
    Power,
    Sleep,
    Time,
    Zones,
    TimeSource,
    System,
    Usb,
    Restart
  };
  void open(View view, bool fromSettings = false);
  void openClockFromCatalog();
  bool powerPage() const { return view == View::Power; }
  void enter();
  void leave(bool sleep = false);
  void inputEvent(const EventMgr::Event &event);

private:
  enum class Field { None, Date, Time, Host, Trim };
  View view = View::Storage, storageParent = View::Storage,
       confirmationParent = View::Manage, sleepParent = View::Power,
       usbParent = View::Usb;
  bool fromSettings = false, timeEdited = false, clockFromCatalog = false;
  Field field = Field::None;
  KeyboardViewer keyboard;
  CardStorage::Snapshot card;
  bool measuringCard = false;
  std::vector<CardStorage::File> chosen;
  std::vector<std::string> outcomes;
  size_t pageNumber = 0;
  std::string volume, notice, date, hour, zone, server;
  void go(View next);
  void back();
  void draw();
  void toggle(const CardStorage::File &file);
  void removeChosen();
  void edit(Field target);
  void loadClock();
  void saveClock();
};
extern DevicePages devicePages;
#endif
