#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "config.hpp"
#include "reader_health.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/book_controller.hpp"
#include "controllers/clock.hpp"
#include "controllers/device_pages.hpp"
#include "helpers/reader_busy.hpp"
#include "controllers/ntp.hpp"
#include "models/books_dir.hpp"
#include "models/card_writer.hpp"
#include "viewers/reader_shell.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#if EPUB_INKPLATE_BUILD
#include "controllers/wifi.hpp"
#include "esp_app_desc.h"
#include "helpers/goto_deep_sleep.hpp"
#include "helpers/reader_battery.hpp"
#include "inkplate_platform.hpp"
#endif

DevicePages devicePages;
namespace {
using V = DevicePages::View;
using namespace ReaderShell;
using CardStorage::sizeLabel;
constexpr int pageSize = 6, footer = 924;
constexpr int8_t minutes[] = {5, 10, 15, 30, 0};
constexpr const char *zones[] = {
    "UTC",          "Africa/Johannesburg", "Europe/London",
    "Europe/Paris", "America/New_York",    "America/Los_Angeles",
    "Asia/Kolkata", "Asia/Tokyo"};
constexpr const char *rules[] = {"UTC0",
                                 "SAST-2",
                                 "GMT0BST,M3.5.0/1,M10.5.0",
                                 "CET-1CEST,M3.5.0,M10.5.0/3",
                                 "EST5EDT,M3.2.0,M11.1.0",
                                 "PST8PDT,M3.2.0,M11.1.0",
                                 "IST-5:30",
                                 "JST-9"};
std::string zoneName(const std::string &rule) {
  if (rule.empty())
    return zones[0];
  for (size_t i = 0; i < std::size(zones); ++i)
    if (rule == rules[i])
      return zones[i];
  return rule;
}
const char *title(V view) {
  switch (view) {
  case V::Storage:
    return "Storage";
  case V::Manage:
    return "Manage books";
  case V::Temporary:
    return "Temporary files";
  case V::Confirm:
    return "Confirm removal";
  case V::Removal:
    return "Removal result";
  case V::Handling:
    return "Card handling";
  case V::Rebuild:
    return "Rescan Library";
  case V::Power:
    return "Power & sleep";
  case V::Sleep:
    return "Sleep";
  case V::Time:
    return "Date & time";
  case V::Zones:
    return "Time zone";
  case V::TimeSource:
    return "Time source";
  case V::System:
    return "System";
  case V::Usb:
    return "USB maintenance";
  case V::Restart:
    return "Restart";
  }
  return "";
}
void pairButtons(Page &p, const char *left, const char *right) {
  button(p, left, 24, footer, 347, 78);
  button(p, right, 387, footer, 347, 78, true);
}
void cardText(Page &p, int top, const char *heading, const std::string &first,
              const std::string &second = {}) {
  box(p, 24, top, 710, second.empty() ? 110 : 146);
  text(p, heading, 43, top + 43, 671, 13);
  text(p, first, 43, top + 82, 671, 11);
  if (!second.empty())
    text(p, second, 43, top + 118, 671, 11);
}
void row(Page &p, int top, const std::string &name, const std::string &detail,
         const ReaderIcons::Icon *art = nullptr) {
  if (art)
    icon(p, *art, 44, top + 44);
  const int start = art ? 76 : 27;
  text(p, name, start, top + 38, 660 - start, 13);
  text(p, detail, start, top + 76, 665 - start, 10);
  text(p, ">", 710, top + 55, 25, 13);
  rule(p, 24, top + 94, 710);
}
void pager(Page &p, size_t page, size_t count) {
  if (count <= pageSize)
    return;
  button(p, "<", 24, 826, 102, 73);
  center(p,
         std::to_string(page + 1) + " / " +
             std::to_string((count + pageSize - 1) / pageSize),
         379, 874, 10);
  button(p, ">", 632, 826, 102, 73);
}
int8_t setting(Config::Ident id) {
  int8_t v = 0;
  config.get(id, &v);
  return v;
}
std::string textSetting(Config::Ident id) {
  HimemString v;
  config.get(id, v);
  return v.c_str();
}
void putText(Config::Ident id, const std::string &s) {
  HimemString v(s.c_str());
  config.put(id, v);
}
bool saveByte(Config::Ident id, int8_t value) {
  int8_t previous = setting(id);
  config.put(id, value);
  if (config.save())
    return true;
  config.put(id, previous);
  ReaderHealth::record(ReaderHealth::Fault::Settings);
  return false;
}
std::string batteryText() {
#if EPUB_INKPLATE_BUILD
  double volts = ReaderBattery::voltage();
  if (std::isfinite(volts) && volts >= 2.0 && volts <= 5.0) {
    char out[65];
    snprintf(out, sizeof(out), "%.2f V  ·  %s", volts, ReaderBattery::chargeLabel(ReaderBattery::charging()));
    return out;
  }
#endif
  return "Battery reading unavailable";
}
std::pair<std::string, std::string> describe(const CardStorage::File &f) {
  if (f.kind == CardStorage::Kind::Book) {
    int i = booksDir.findByFilename(f.name.c_str());
    if (i >= 0)
      if (auto rec = booksDir.getBookData(i))
        if (f.name == rec->filename && uint64_t(rec->fileSize) == f.size)
          return {rec->title[0] ? rec->title : f.name,
                  rec->author[0] ? rec->author : "Unknown author"};
  }
  return {f.name, {}};
}
} // namespace
void DevicePages::open(View next, bool settings) {
  clockFromCatalog = false;
  fromSettings = settings;
  storageParent = View::Storage;
  usbParent = View::Usb;
  sleepParent = View::Power;
  if (next == View::Time)
    loadClock();
  view = next;
  pageNumber = 0;
  notice.clear();
  field = Field::None;
  if (appController.current() == AppController::Ctrl::SYSTEM)
    enter();
  else
    appController.setController(AppController::Ctrl::SYSTEM);
}
void DevicePages::openClockFromCatalog() {
  open(View::Time);
  clockFromCatalog = true;
}
void DevicePages::enter() {
  std::optional<ReaderBusy::Scope> busy;
  if (view == View::Storage) {
    card = CardStorage::capacity();
    if (card.mounted) {
      measuringCard = true;
      draw();
      busy.emplace(ReaderBusy::Action::Storage);
      CardStorage::measure(card);
      measuringCard = false;
    }
  } else if (view == View::Manage || view == View::Temporary || view == View::System) {
    busy.emplace(ReaderBusy::Action::Storage);
    card = CardStorage::inspect();
  }
  draw();
}
void DevicePages::leave(bool) {
  card = {};
  chosen.clear();
  outcomes.clear();
  keyboard.clear();
  field = Field::None;
}
void DevicePages::go(View next) {
  view = next;
  pageNumber = 0;
  notice.clear();
  if (next == View::Manage || next == View::Temporary) {
    chosen.clear();
    volume.clear();
  }
  if (next == View::Time)
    loadClock();
  enter();
}
void DevicePages::back() {
#if EPUB_INKPLATE_BUILD
  if (view==View::Time && clockFromCatalog) {
    clockFromCatalog=false;
    appController.setController(AppController::Ctrl::CATALOG);
    return;
  }
#endif
  switch (view) {
  case View::Storage:
    if (storageParent == View::System) {
      go(View::System);
      return;
    }
    break;
  case View::Manage:
  case View::Temporary:
  case View::Handling:
  case View::Rebuild:
    go(View::Storage);
    return;
  case View::Confirm:
    view = confirmationParent;
    pageNumber = 0;
    notice.clear();
    draw();
    return;
  case View::Removal:
    go(confirmationParent);
    return;
  case View::Sleep:
    go(sleepParent);
    return;
  case View::Restart:
    go(View::System);
    return;
  case View::Usb:
    if (!fromSettings || usbParent == View::System) {
      go(View::System);
      return;
    }
    break;
  case View::Zones:
  case View::TimeSource:
    view = View::Time;
    notice.clear();
    draw();
    return;
  default:
    break;
  }
  if (fromSettings)
    ReaderShell::allSettings();
  else
    appController.setController(AppController::Ctrl::DIR);
}
void DevicePages::draw() {
  using namespace ReaderShell;
  auto page = Page::Make(appFonts);
  if (!page)
    return;
  auto &p = *page;
  p.start(Page::Format{});
  status(p);
  if (view != View::Storage)
    text(p, "‹", 38, 102, 42, 18);
  text(p, title(view), view == View::Storage ? 24 : 116, 102, 604, 20);
  switch (view) {
  case View::Storage: {
    if (!card.mounted || (!card.complete && !measuringCard))
      cardText(p, 136, "Card unavailable",
               "Check the card and its books folder.",
               "Open Card handling for recovery.");
    else {
      text(p, "FAT32 · " + sizeLabel(card.total) + " total", 24, 164, 710, 10);
      text(p, sizeLabel(card.free) + " free", 24, 231, 710, 22);
      uint64_t used = card.total - card.free;
      box(p, 24, 259, 710, 12);
      if (card.total && used)
        rule(p, 24, 259, std::max<int>(1, used * 710 / card.total), 12);
      text(p, sizeLabel(used) + " used", 24, 310, 710, 11);
      const uint64_t classified = card.booksBytes + card.temporaryBytes;
      const std::string values[] = {
          sizeLabel(card.booksBytes),
          sizeLabel(used > classified ? used - classified : 0),
          sizeLabel(card.temporaryBytes)};
      const char *labels[] = {"Books", "Other / fonts / cache",
                              "Incomplete transfers"};
      for (int i = 0; i < 3; ++i) {
        text(p, labels[i], 24, 372 + i * 38, 485, 11);
        text(p, measuringCard ? "Measuring…" : values[i], 555, 372 + i * 38, 179, 11);
      }
    }
    row(p, 466, "Manage books",
        measuringCard ? "Counting books…" : std::to_string(card.books.size()) + " local books",
        &ReaderIcons::library);
    row(p, 562, "Temporary files", "Reclaim interrupted transfers",
        &ReaderIcons::storage);
    row(p, 658, "Rescan Library", "Rebuild the index", &ReaderIcons::contents);
    row(p, 754, "Card handling", "Safe replacement and recovery",
        &ReaderIcons::settings);
    mainNav(p, Tab::Storage);
    break;
  }
  case View::Manage:
  case View::Temporary: {
    const bool books = view == View::Manage;
    const auto &files = books ? card.books : card.temporary;
    uint64_t bytes = 0;
    for (const auto &f : chosen)
      bytes += f.size;
    text(p,
         std::to_string(chosen.size()) + " selected · " + sizeLabel(bytes) +
             " · " + std::to_string(files.size()) +
             (books ? " local books" : " incomplete"),
         24, 164, 710, 10);
    if (!card.complete)
      cardText(p, 190, "Card unavailable",
               "Return to Storage to check the card.");
    else if (files.empty())
      cardText(p, 190, books ? "No local books" : "No incomplete files",
               books ? "Added EPUBs appear here."
                     : "No abandoned transfer data to discard.");
    for (size_t i = 0; i < pageSize && pageNumber * pageSize + i < files.size();
         ++i) {
      const auto &f = files[pageNumber * pageSize + i];
      const int top = 188 + 76 * i;
      auto [name, author] = describe(f);
      bool selected =
          std::any_of(chosen.begin(), chosen.end(),
                      [&](const auto &c) { return c.name == f.name; });
      button(p, selected ? "✓" : "", 24, top + 9, 42, 42, selected);
      text(p, name, 80, top + 32, 641, 12);
      text(p,
           (author.empty() ? std::string{} : author + " · ") +
               (books ? "EPUB" : "Abandoned transfer") + " · " +
               sizeLabel(f.size),
           80, top + 64, 641, 10);
      rule(p, 24, top + 75, 710);
    }
    if (!books)
      row(p, 675, "Rebuild derived index",
          "Books and reading progress are retained");
    pager(p, pageNumber, files.size());
    pairButtons(p, "Select all on page",
                books ? "Review removal" : "Review discard");
    break;
  }
  case View::Confirm: {
    uint64_t bytes = 0;
    for (const auto &f : chosen)
      bytes += f.size;
    cardText(p, 136,
             confirmationParent == View::Temporary ? "Discard incomplete files?"
                                                   : "Remove selected books?",
             std::to_string(chosen.size()) + " selected · " + sizeLabel(bytes) +
                 " on this card");
    for (size_t i = 0;
         i < pageSize && pageNumber * pageSize + i < chosen.size(); ++i) {
      auto &f = chosen[pageNumber * pageSize + i];
      auto [name, author] = describe(f);
      int top = 278 + i * 67;
      text(p, name, 24, top + 20, 710, 12);
      text(p, f.name + " · " + sizeLabel(f.size), 24, top + 52, 710, 9);
    }
    const size_t first = pageNumber * pageSize;
    const size_t shown = first < chosen.size() ? std::min<size_t>(pageSize, chosen.size() - first) : 0;
    const int warningTop = std::max(455, 322 + 67 * int(shown));
    text(p, "Your reading position and bookmarks are kept.", 24, warningTop, 710, 10);
    text(p, "Reimport the exact edition to use them again.", 24, warningTop + 38, 710, 10);
    pager(p, pageNumber, chosen.size());
    pairButtons(p, "Cancel", "Remove");
    break;
  }
  case View::Removal:
    for (size_t i = 0;
         i < pageSize && pageNumber * pageSize + i < outcomes.size(); ++i)
      text(p, outcomes[pageNumber * pageSize + i], 24, 195 + 76 * i, 710, 11);
    pager(p, pageNumber, outcomes.size());
    pairButtons(p, "Back", chosen.empty() ? "Done" : "Retry retained");
    break;
  case View::Handling:
    cardText(p, 136, "Before removing a card",
             "Finish or cancel transfers. Shut the reader down",
             "before exchanging the SD card.");
    cardText(p, 299, "Prepare the card",
             "Use a prepared FAT32 card with the reader fonts",
             "and configuration. Back up files on your computer.");
    text(p, card.mounted ? "The card is mounted." : "Card is unavailable.", 24,
         492, 710, 11);
    pairButtons(p, "Check card", "Sleep / power down");
    break;
  case View::Rebuild:
    cardText(p, 136, "Rescan Library",
             "Rebuild the book index and cover cache.",
             "Keep EPUBs, preferences and reading progress.");
    text(p, "Large collections may take several minutes.", 24, 332, 710, 11);
    pairButtons(p, "Back", "Start rescan");
    break;
  case View::Power: {
    cardText(p, 136, "Battery", batteryText());
    text(p, "Automatic sleep", 24, 290, 710, 13);
    const int8_t timeout = setting(Config::Ident::TIMEOUT),
                 image = setting(Config::Ident::SLEEP_IMAGE);
    const char *options[] = {"5 min", "10 min", "15 min", "30 min", "Never"};
    for (int i = 0; i < 5; ++i)
      button(p, options[i], 24 + 143 * i, 312, 136, 76, timeout == minutes[i]);
    text(p, "Sleep screen", 24, 471, 710, 13);
    const char *images[] = {"Plain", "Book cover", "Current page"};
    for (int i = 0; i < 3; ++i)
      button(p, images[i], 24 + 238 * i, 495, 230, 76, image == i);
    text(p, "Plain hides the page. Press Wake to resume.", 24, 613,
         710, 10);
    button(p, "Sleep now", 24, 646, 710, 78);
    break;
  }
  case View::Sleep:
  case View::Restart: {
    bool sleep = view == View::Sleep;
    cardText(p, 136, sleep ? "Ready to sleep?" : "Restart reader?",
             "Your position and settings will be saved.",
             "Finish or cancel active transfers first.");
    pairButtons(p, sleep ? "Back" : "Cancel",
                sleep ? "Save & sleep" : "Save & restart");
    break;
  }
  case View::Time: {
    char clock[16]{};
    Clock::localStatus(clock, sizeof(clock));
    cardText(p, 136, "Clock",
             std::string(clock) == "--:--"
                 ? "Time has not been set"
                 : std::string(clock) + " · " +
                       zoneName(textSetting(Config::Ident::TIME_ZONE)));
    const std::string values[] = {date, hour, zoneName(zone)};
    const char *labels[] = {"Date (YYYY-MM-DD)", "Time (24-hour)", "Time zone"};
    for (int i = 0; i < 3; ++i) {
      text(p, labels[i], 24, 292 + 132 * i, 710, 11);
      button(p, values[i], 24, 312 + 132 * i, 710, 76);
    }
    row(p, 676, "Time source", server.empty() ? "Manual" : "NTP · " + server);
    pairButtons(p, "Sync time", "Save");
    break;
  }
  case View::Zones:
    for (size_t i = 0; i < std::size(zones); ++i)
      button(p, zones[i], 24, 143 + 85 * i, 710, 72,
             zoneName(zone) == zones[i]);
    break;
  case View::TimeSource:
    cardText(p, 136, "Time synchronization",
             "Sync runs only when you request it.");
    button(p, "Manual", 24, 285, 710, 76, server.empty());
    button(p, server.empty() ? "Set NTP host" : server, 24, 379, 710, 76,
           !server.empty());
    break;
  case View::System: {
    cardText(p, 136, "Device", "Inkplate 6PLUS · original I6P");
#if EPUB_INKPLATE_BUILD
    cardText(p, 262, "Firmware", esp_app_get_description()->version);
#else
    cardText(p, 262, "Firmware", "Linux touch preview");
#endif
    cardText(p, 388, "Card",
             card.mounted ? "FAT32 · " + sizeLabel(card.total) : "Unavailable");
    char clock[16]{};
    Clock::localStatus(clock, sizeof(clock));
#if EPUB_INKPLATE_BUILD
    cardText(p, 514, "Connection",
             std::string(wifi.connected() ? "Wi-Fi connected" : "Offline") +
                 " · Clock " + clock);
#else
    cardText(p, 514, "Connection", std::string("Offline · Clock ") + clock);
#endif
    if (*ReaderHealth::lastProblem()) text(p, std::string("Last problem · ")+ReaderHealth::lastProblem(), 28, 633, 705, 8);
    row(p, 636, "USB maintenance", "Update or recover using a computer");
    row(p, 732, "Storage", "Inspect the card");
    row(p, 828, "Restart", "Save state and restart");
    text(p, "Service · battery voltage trim", 24, 983, 710, 10);
    break;
  }
  case View::Usb:
    cardText(p, 136, "USB maintenance", "Use the original I6P firmware image.",
             "Connect a USB data cable and use reliable power.");
    cardText(p, 298, "Before updating",
             "Back up the SD card and personal reading state.",
             "Use the matching computer recovery guide.");
    text(p, "Recovery also works from the computer if the screen fails.", 24,
         498, 710, 10);
    button(p, "Back", 24, 540, 710, 78);
    break;
  }
  if (!notice.empty()) {
    box(p, 24, 783, 710, 49, true);
    text(p, notice, 34, 815, 692, 10);
  }
  p.paint();
}
void DevicePages::toggle(const CardStorage::File &target) {
  auto it = std::find_if(chosen.begin(), chosen.end(),
                         [&](auto &f) { return f.name == target.name; });
  if (it != chosen.end()) {
    chosen.erase(it);
    return;
  }
  CardWriter::Lease lease;
  if (!lease) {
    notice = "A transfer is using the card.";
    return;
  }
  if (volume.empty())
    volume = CardStorage::volumeId(true);
  if (volume.empty() || CardStorage::volumeId(false) != volume) {
    notice = "Card changed or unavailable. Open Storage again.";
    return;
  }
  if (target.kind == CardStorage::Kind::Book &&
      bookController.isBookOpen(target.name)) {
    notice = "Close the open book before removing it.";
    return;
  }
  auto file = target;
  if (!CardStorage::identify(file)) {
    notice = "File changed or could not be read.";
    return;
  }
  chosen.push_back(std::move(file));
}
void DevicePages::removeChosen() {
  CardWriter::Lease lease;
  if (!lease) {
    notice = "A transfer is using the card. Try again.";
    draw();
    return;
  }
  ReaderBusy::Scope busy(ReaderBusy::Action::Storage);
  std::vector<CardStorage::File> retained;
  outcomes.clear();
  bool changed = false;
  for (const auto &f : chosen) {
    // Leaving the reader can retain its EPUB for a faster reopen. Release that
    // handle when the owner confirms removal of this exact edition.
    if (f.kind == CardStorage::Kind::Book && bookController.isBookOpen(f.name) && bookController.checkpoint())
      bookController.leave(true);
    bool removed = !(f.kind == CardStorage::Kind::Book &&
                     bookController.isBookOpen(f.name)) &&
                   CardStorage::removeVerified(f, volume);
    outcomes.push_back((removed ? "Removed · " : "Retained · ") + f.name);
    if (!removed)
      retained.push_back(f);
    else if (f.kind == CardStorage::Kind::Book)
      changed = true;
  }
  chosen = std::move(retained);
  int16_t idx = -1;
  notice = changed && !booksDir.refresh(nullptr, idx, false, false)
               ? "Files removed. Rescan Library to finish indexing."
               : "";
  card = CardStorage::inspect();
  view = View::Removal;
  pageNumber = 0;
  draw();
}
void DevicePages::loadClock() {
  time_t t;
  Clock::getDateTime(t);
  struct tm local{};
  char d[20]{}, h[12]{};
  if (Clock::valid(t) && localtime_r(&t, &local)) {
    strftime(d, sizeof(d), "%Y-%m-%d", &local);
    strftime(h, sizeof(h), "%H:%M", &local);
  }
  date = d;
  hour = h;
  timeEdited = false;
  zone = textSetting(Config::Ident::TIME_ZONE);
  server = textSetting(Config::Ident::NTP_SERVER);
}
void DevicePages::edit(Field target) {
  field = target;
  switch (field) {
  case Field::Date:
    keyboard.begin("Date (YYYY-MM-DD)", date, 10);
    break;
  case Field::Time:
    keyboard.begin("Time (HH:MM)", hour, 5);
    break;
  case Field::Host:
    keyboard.begin("NTP host", server, 31);
    break;
  case Field::Trim: {
    double value = 0;
    config.get(Config::Ident::BATTERY_TRIM, &value);
    char buf[18];
    snprintf(buf, sizeof(buf), "%.6f", value);
    keyboard.begin("Service · battery voltage trim", buf, 12);
    break;
  }
  default:
    break;
  }
  keyboard.show();
}
void DevicePages::saveClock() {
  auto previous = textSetting(Config::Ident::TIME_ZONE),
       oldHost = textSetting(Config::Ident::NTP_SERVER);
  auto setZone = [](const std::string &v) {
    setenv("TZ", v.empty() ? "UTC0" : v.c_str(), 1);
    tzset();
  };
  setZone(zone);
  time_t instant = 0;
  if (timeEdited && !Clock::parseLocal(date + " " + hour, instant)) {
    setZone(previous);
    notice = "Enter a valid, unambiguous local date and time.";
    draw();
    return;
  }
  putText(Config::Ident::TIME_ZONE, zone);
  putText(Config::Ident::NTP_SERVER, server);
  if (!config.save()) {
    putText(Config::Ident::TIME_ZONE, previous);
    putText(Config::Ident::NTP_SERVER, oldHost);
    setZone(previous);
    notice = "Settings could not be saved.";
    draw();
    return;
  }
  if (timeEdited && !Clock::setDateTime(instant)) {
    notice = "Clock could not be set.";
    draw();
    return;
  }
  loadClock();
  if (clockFromCatalog) {back();return;}
  notice = "Saved";
  draw();
}
void DevicePages::inputEvent(const EventMgr::Event &event) {
  using K = EventMgr::EventKind;
  if (field != Field::None) {
    auto result = keyboard.inputEvent(event);
    if (result == KeyboardViewer::Result::EDITING)
      return;
    if (result == KeyboardViewer::Result::ACCEPTED) {
      const auto &s = keyboard.text();
      if (field == Field::Date) {
        date = s;
        timeEdited = true;
      }
      if (field == Field::Time) {
        hour = s;
        timeEdited = true;
      }
      if (field == Field::Host) {
        if (!s.empty() &&
            s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRST"
                                "UVWXYZ0123456789.-") == s.npos)
          server = s;
        else
          notice = "Enter a hostname or IPv4 address.";
      }
      if (field == Field::Trim) {
        char *end = nullptr;
        double value = strtod(s.c_str(), &end), old = 0;
        if (s.empty() || *end || !std::isfinite(value) || value <= 0 ||
            value >= 2)
          notice = "Enter a value greater than 0 and less than 2.";
        else {
          config.get(Config::Ident::BATTERY_TRIM, &old);
          config.put(Config::Ident::BATTERY_TRIM, value);
          if (!config.save()) {
            config.put(Config::Ident::BATTERY_TRIM, old);
            notice = "Could not save voltage trim.";
          } else {
#if EPUB_INKPLATE_BUILD
            battery.set_voltage_trim(value);
#endif
            notice = "Voltage trim saved.";
          }
        }
      }
    }
    field = Field::None;
    keyboard.clear();
    draw();
    return;
  }
  if (view == View::Storage &&
      ReaderShell::tapMainNav(event, ReaderShell::Tab::Storage))
    return;
  if (event.kind != K::TAP)
    return;
  int x = ReaderShell::designX(event.x), y = ReaderShell::designY(event.y);
  if (view != View::Storage && y >= 45 && y < 127 && x < 112) {
    back();
    return;
  }
  notice.clear();
  size_t count = 0;
  if (view == View::Manage)
    count = card.books.size();
  if (view == View::Temporary)
    count = card.temporary.size();
  if (view == View::Confirm)
    count = chosen.size();
  if (view == View::Removal)
    count = outcomes.size();
  if (count > pageSize && y >= 826 && y < 900) {
    if (x < 139 && pageNumber)
      --pageNumber;
    if (x > 620 && (pageNumber + 1) * pageSize < count)
      ++pageNumber;
    draw();
    return;
  }
  const bool left = x < 379;
  std::optional<ReaderBusy::Scope> busy;
  std::optional<ReaderBusy::Modal> progress;
  switch (view) {
  case View::Storage:
    if (y < 466 || y >= 850)
      return;
    go(std::array{View::Manage, View::Temporary, View::Rebuild,
                  View::Handling}[(y - 466) / 96]);
    return;
  case View::Manage:
  case View::Temporary: {
    auto &files = view == View::Manage ? card.books : card.temporary;
    const auto selected = [&](const auto &file) {
      return std::any_of(chosen.begin(), chosen.end(), [&](const auto &item) { return item.name == file.name; });
    };
    if (view == View::Temporary && y >= 675 && y < 770) {
      go(View::Rebuild);
      return;
    }
    if (y >= 188 && y < 188 + pageSize * 76) {
      size_t index = pageNumber * pageSize + (y - 188) / 76;
      if (index < files.size()) {
        if (!selected(files[index])) busy.emplace(ReaderBusy::Action::Storage);
        toggle(files[index]);
      }
    } else if (y >= footer && left) {
      size_t start = pageNumber * pageSize,
             end = std::min(files.size(), start + pageSize);
      bool all = start < end && std::all_of(files.begin() + start,
                                            files.begin() + end, selected);
      if (!all && start < end) busy.emplace(ReaderBusy::Action::Storage);
      for (size_t i = start; i < end; ++i)
        if (all || !selected(files[i]))
          toggle(files[i]);
    } else if (y >= footer && !chosen.empty()) {
      confirmationParent = view;
      go(View::Confirm);
      return;
    }
    break;
  }
  case View::Confirm:
    if (y >= footer) {
      if (left)
        back();
      else
        removeChosen();
      return;
    }
    break;
  case View::Removal:
    if (y >= footer) {
      if (left || chosen.empty())
        back();
      else {
        go(View::Confirm);
      }
      return;
    }
    break;
  case View::Handling:
    if (y >= footer) {
      if (left) {
        busy.emplace(ReaderBusy::Action::Storage);
        card = CardStorage::inspect();
        notice = card.complete ? "Card is readable."
                               : "Power down and check the card.";
      } else {
        sleepParent = view;
        go(View::Sleep);
        return;
      }
    }
    break;
  case View::Rebuild:
    if (y >= footer) {
      if (left) {
        back();
        return;
      }
      CardWriter::Lease lease;
      if (!lease)
        notice = "A transfer is still using the card.";
      else if (!bookController.checkpoint())
        notice = "Save the current reading position before rescanning.";
      else {
        progress.emplace(ReaderBusy::Action::Index);
        bookController.leave(true);
        notice = "Changes are in progress, please wait";
        draw();
        bool ok = booksDir.rebuild();
        notice = ok ? "Rescan complete · " +
                          std::to_string(booksDir.skippedBooks()) + " skipped"
                    : "Rescan failed. Last complete index retained.";
      }
    }
    break;
  case View::Power:
    if (y >= 312 && y < 388 && x >= 24 && x < 734) {
      if (!saveByte(Config::Ident::TIMEOUT,
                    minutes[std::min(4, (x - 24) / 143)]))
        notice = "Could not save timeout.";
    } else if (y >= 495 && y < 571 && x >= 24 && x < 734) {
      if (!saveByte(Config::Ident::SLEEP_IMAGE, std::min(2, (x - 24) / 238)))
        notice = "Could not save sleep image.";
    } else if (y >= 646 && y < 724) {
      sleepParent = view;
      go(View::Sleep);
      return;
    }
    break;
  case View::Sleep:
  case View::Restart:
    if (y >= footer) {
      if (left) {
        back();
        return;
      }
#if EPUB_INKPLATE_BUILD
      if (!prepareReaderShutdown(view == View::Sleep))
        notice = "Finish the current task or check storage, then retry.";
      else if (view == View::Restart)
        inkplate_platform.restart();
      else
        inkplate_platform.deep_sleep(EInk::WAKE_UP_PIN, 0);
#else
      notice = "Power control requires the physical reader.";
#endif
    }
    break;
  case View::Zones:
    if (y >= 143 && y < 143 + int(std::size(zones)) * 85) {
      zone = rules[(y - 143) / 85];
      view = View::Time;
    }
    break;
  case View::TimeSource:
    if (y >= 285 && y < 361) {
      server.clear();
      view = View::Time;
    } else if (y >= 379 && y < 455) {
      edit(Field::Host);
      return;
    }
    break;
  case View::Time:
    if (y >= 312 && y < 388) {
      edit(Field::Date);
      return;
    }
    if (y >= 444 && y < 520) {
      edit(Field::Time);
      return;
    }
    if (y >= 576 && y < 652) {
      view = View::Zones;
      break;
    }
    if (y >= 676 && y < 770) {
      view = View::TimeSource;
      break;
    }
    if (y >= footer) {
      if (!left) {
        saveClock();
        return;
      }
      if (server.empty()) {
        notice = "Choose an NTP host in Time source.";
        break;
      }
      progress.emplace(ReaderBusy::Action::Clock);
      notice = "Changes are in progress, please wait · Back cancels";
      draw();
      auto old = textSetting(Config::Ident::NTP_SERVER);
      putText(Config::Ident::NTP_SERVER, server);
#if EPUB_INKPLATE_BUILD
      bool cancelled = false;
      bool ok = ntp.getAndSetTime([&] {
        if (eventMgr.someEventWaiting()) {
          auto input = eventMgr.getEvent();
          if (input.kind == K::WAKEUP_BUTTON ||
              (input.kind == K::TAP && ReaderShell::designY(input.y) < 128))
            cancelled = true;
        }
        return cancelled;
      });
#else
      bool cancelled = false, ok = false;
#endif
      putText(Config::Ident::NTP_SERVER, old);
      if (ok) {
        loadClock();
        notice = "Clock synchronized.";
      } else
        notice = cancelled ? "Sync cancelled."
                           : "Time sync unavailable. Check Wi-Fi and host.";
    }
    break;
  case View::System:
    if (y >= 636 && y < 732) {
      usbParent = view;
      go(View::Usb);
      return;
    }
    if (y >= 732 && y < 828) {
      storageParent = view;
      go(View::Storage);
      return;
    }
    if (y >= 828 && y < 924) {
      go(View::Restart);
      return;
    }
    if (y >= 932) {
      edit(Field::Trim);
      return;
    }
    break;
  case View::Usb:
    if (y >= 540 && y < 618) {
      back();
      return;
    }
    break;
  }
  draw();
}
#endif
