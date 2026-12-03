// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#define __BOOK_PARAM_CONTROLLER__ 1
#include "controllers/book_param_controller.hpp"

#include "config.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/book_controller.hpp"
#include "controllers/back_lit.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/common_actions.hpp"
#include "controllers/toc_controller.hpp"
#include "controllers/web_server.hpp"
#include "fonts.hpp"
#include "fonts_db.hpp"
#include "models/books_dir.hpp"
#include "models/epub.hpp"
#include "models/page_locs.hpp"
#include "viewers/msg_viewer.hpp"

#if EPUB_INKPLATE_BUILD
  #include "eink.hpp"
  #include "esp.hpp"
  #include "esp_system.h"
// #include "soc/rtc.h"
#endif

#include "book_param_controller.hpp"
#include <sys/stat.h>

static int8_t showPictures;
static int8_t fontSize;
static int8_t useFontsInBook;
static int8_t font;
static int8_t doneRes;
static int8_t lineHeight;
static int8_t columnCount;

static int8_t oldFontSize;
static int8_t oldShowPictures;
static int8_t oldUseFontsInBook;
static int8_t oldFont;
static int8_t oldLineHeight;
static int8_t oldColumnCount;

#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || TOUCH_TRIAL || TOUCH_MENU
  static constexpr int8_t BOOK_PARAMS_FORM_SIZE = 7;
#else
  static constexpr int8_t BOOK_PARAMS_FORM_SIZE = 6;
#endif

// *INDENT-OFF*
static FormEntry bookParamsFormEntries[BOOK_PARAMS_FORM_SIZE] = {
    {.caption   = "Font Size:",
     .u         = {.ch = {.value       = &fontSize,
                          .choiceCount = 4,
                          .choices     = FormChoiceField::fontSizeChoices}},
     .entryType = FormEntryType::HORIZONTAL},
    {.caption   = "Line Height Factor:",
     .u         = {.ch = {.value       = &lineHeight,
                          .choiceCount = 3,
                          .choices     = FormChoiceField::lineHeightChoices}},
     .entryType = FormEntryType::HORIZONTAL},
    {.caption   = "Use fonts in book:",
     .u         = {.ch = {.value       = &useFontsInBook,
                          .choiceCount = 2,
                          .choices     = FormChoiceField::yesNoChoices}},
     .entryType = FormEntryType::HORIZONTAL},
    {.caption = "Font:",
     .u       = {.ch = {.value = &font, .choiceCount = 8, .choices = FormChoiceField::fontChoices}},
     .entryType = FormEntryType::VERTICAL},
    {.caption   = "Show Images in book:",
     .u         = {.ch = {.value       = &showPictures,
                          .choiceCount = 2,
                          .choices     = FormChoiceField::yesNoChoices}},
     .entryType = FormEntryType::HORIZONTAL},
    {.caption   = "Column Count:",
     .u         = {.ch = {.value       = &columnCount,
                          .choiceCount = 4,
                          .choices     = FormChoiceField::columnCountChoices}},
     .entryType = FormEntryType::HORIZONTAL},
#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || TOUCH_TRIAL || TOUCH_MENU
    {.caption   = " DONE ",
     .u         = {.ch = {.value = &doneRes, .choiceCount = 0, .choices = nullptr}},
     .entryType = FormEntryType::DONE}
#endif
};

// *INDENT-ON*

static constexpr char const *BOOK_PARAMS_CAPTION = "Current e-book parameters";

auto BookParamController::bookParameters() -> void {
  BookParams *bookParams = epub->getBookParams();

  bookParams->get(BookParams::Ident::SHOW_PICTURES,     &showPictures);
  bookParams->get(BookParams::Ident::FONT_SIZE,         &fontSize);
  bookParams->get(BookParams::Ident::LINE_HEIGHT,       &lineHeight);
  bookParams->get(BookParams::Ident::USE_FONTS_IN_BOOK, &useFontsInBook);
  bookParams->get(BookParams::Ident::FONT,              &font);
  bookParams->get(BookParams::Ident::COLUMN_COUNT,      &columnCount);

  if (showPictures == -1) { config.get(Config::Ident::SHOW_PICTURES, &showPictures); }
  if (fontSize == -1) { config.get(Config::Ident::FONT_SIZE, &fontSize); }
  if (lineHeight == -1) { config.get(Config::Ident::LINE_HEIGHT, &lineHeight); }
  if (useFontsInBook == -1) { config.get(Config::Ident::USE_FONTS_IN_BOOKS, &useFontsInBook); }
  if (font == -1) { config.get(Config::Ident::DEFAULT_FONT, &font); }
  if (columnCount == -1) { config.get(Config::Ident::COLUMN_COUNT, &columnCount); }

  oldShowPictures   = showPictures;
  oldUseFontsInBook = useFontsInBook;
  oldFont           = font;
  oldFontSize       = fontSize;
  oldLineHeight     = lineHeight;
  oldColumnCount    = columnCount;
  doneRes           = 1;

  formViewer->show(BOOK_PARAMS_CAPTION, bookParamsFormEntries, BOOK_PARAMS_FORM_SIZE,
                   "(Any item change will trigger book refresh)");

  bookParamController.setBookParamsFormIsShown();
}

auto BookParamController::revertToDefaults() -> void {
  pageLocs.stopControlTask();

  EPub::BookFormatParams *bookFormatParams = epub->getBookFormatParams();

  BookParams *            bookParams = epub->getBookParams();

  oldShowPictures   = bookFormatParams->showPictures;
  oldFontSize       = bookFormatParams->fontSize;
  oldUseFontsInBook = bookFormatParams->useFontsInBook;
  oldFont           = bookFormatParams->font;
  oldLineHeight     = bookFormatParams->lineHeight;
  oldColumnCount    = bookFormatParams->columnCount;

  constexpr int8_t defaultValue = -1;

  bookParams->put(BookParams::Ident::SHOW_PICTURES,     defaultValue);
  bookParams->put(BookParams::Ident::FONT_SIZE,         defaultValue);
  bookParams->put(BookParams::Ident::LINE_HEIGHT,       defaultValue);
  bookParams->put(BookParams::Ident::FONT,              defaultValue);
  bookParams->put(BookParams::Ident::COLUMN_COUNT,      defaultValue);
  bookParams->put(BookParams::Ident::USE_FONTS_IN_BOOK, defaultValue);

  epub->retrieveBookFormatParams();

  bookParams->save();

  MsgViewer::show(MsgViewer::MsgType::INFO, false, false, "E-book parameters reverted",
                  "E-book parameters reverted to default values.");

  if (oldUseFontsInBook != bookFormatParams->useFontsInBook) {
    pageLocs.stopControlTask();
    if (bookFormatParams->useFontsInBook) {
      epub->loadFonts();
    } else {
      epub->getFonts().clear();
      epub->getFonts().clearGlyphCaches();
    }
  }

  if (oldFont != bookFormatParams->font) {
    pageLocs.stopControlTask();
    epub->getFonts().adjustDefaultFont(bookFormatParams->font);
  }

  if (oldLineHeight != bookFormatParams->lineHeight) {
    pageLocs.stopControlTask();
  }

  if ((oldColumnCount != columnCount) &&
      ((screen.getOrientation() == Screen::Orientation::BOTTOM) ||
       (screen.getOrientation() == Screen::Orientation::TOP))) {
    pageLocs.stopControlTask();
  }
}

auto BookParamController::booksList() -> void {
  // As the DirController will take control, the next
  // time a book will be selected will have the BookControler
  // pointing at the current epub. So we can release the ownership
  // of the current book to the BookController before giving
  // control to the DirController.
  bookController.becomeOwnerOfBook(std::move(epub));
  appController.setController(AppController::Ctrl::DIR);
}

auto BookParamController::deleteBook() -> void {
  confirmData =
    MsgViewer::show(MsgViewer::MsgType::CONFIRM, true, false, "Delete e-book",
                    "The e-book \"%s\" will be deleted. Are you sure?", epub->getTitle());
  bookParamController.setDeleteCurrentBook();
}

auto BookParamController::returnToBook() -> void {
  bookController.becomeOwnerOfBook(std::move(epub));
  appController.setController(AppController::Ctrl::BOOK);
}

auto BookParamController::tocCtrl() -> void {
  tocController.becomeOwnerOfBook(std::move(epub));
  appController.setController(AppController::Ctrl::TOC);
}

auto BookParamController::wifiMode() -> void {
  pageLocs.stopControlTask();

  #if EPUB_INKPLATE_BUILD
    epub->closeFile();
    appFonts.clear(true);
    appFonts.clearGlyphCaches();

    eventMgr.setStayOn(true); // DO NOT sleep

    if (startWebServer()) {
      bookParamController.setWaitForKeyAfterWifi();
    }
  #endif
}

auto BookParamController::powerOff() -> void {
  booksDirController.saveLastBook(bookController.getCurrentPageId(), true);
  // pageLocs.stopControlTask();

  CommonActions::powerItOff();
}

// IMPORTANT!!
// The first (menu[0]) and the last menu entry (the one before END_MENU) MUST ALWAYS BE VISIBLE!!!

static MenuViewer::MenuEntry menu[10] = {
  { MenuViewer::Icon::RETURN,      true,  true, nullptr, "Return to the e-books reader"               },
  { MenuViewer::Icon::TOC,         false, true, nullptr, "Table of Content"                           },
  { MenuViewer::Icon::BOOK_LIST,   true,  true, nullptr, "Back to Library"                               },
  { MenuViewer::Icon::FONT_PARAMS, true,  true, nullptr, BOOK_PARAMS_CAPTION                          },
  { MenuViewer::Icon::REVERT,      true,  true, nullptr, "Revert e-book parameters to default values" },
  { MenuViewer::Icon::DELETE,      true,  true, nullptr, "Delete the current e-book"                  },
  { MenuViewer::Icon::WIFI,        true,  true, nullptr, "WiFi Access to the e-books folder"          },
  { MenuViewer::Icon::INFO,        true,  true, nullptr, "About the EPub-InkPlate application"        },
  // This entry must be the last one before END_MENU and MUST ALWAYS BE VISIBLE!!
  { MenuViewer::Icon::POWEROFF,    true,  true, nullptr, "Power OFF (Deep Sleep)"                     },
  { MenuViewer::Icon::END_MENU,    false, true, nullptr, nullptr                                      } };

auto BookParamController::setFontCount(uint8_t count) -> void {
  // Caution: The index is hard coded. Must be updated when the
  // form entries are changed.
  bookParamsFormEntries[3].u.ch.choiceCount = count;
}

#if INKPLATE_6PLUS || TOUCH_TRIAL
namespace {
constexpr int OTHER_ACTIONS_Y = 245;
constexpr int LIGHT_Y = 374;
} // namespace
void BookParamController::showReadingActions() {
  using namespace TouchControls;
  auto page = Page::Make(appFonts);
  page->start(Page::Format{});
  const int w = Screen::getWidth(), h = Screen::getHeight(), y = h - 2 * ROW;
  if (moreActions) {
    heading(*page, "Book options");
    const char *labels[] = {"Restore text defaults", "Upload from browser", "About this reader",
                            "Delete this book", "Sleep"};
    for (int i = 0; i < 5; ++i)
      action(*page, 0, 1, NAV_Y + i * ROW, labels[i]);
    action(*page, 0, 1, y, "Back to reading controls", true);
  } else {
    std::string progress;
    if (pageLocs.isComputationCompleted()) {
      const int n = pageLocs.getPageNbr(bookController.getCurrentPageId()),
                count = pageLocs.getPageCountOrPercent();
      if (n >= 0 && count > 0)
        progress = std::to_string(n + 1) + " / " + std::to_string(count);
    }
    heading(*page, "Reading controls", progress);
    const char *title = epub->getTitle(), *author = epub->getAuthor();
    if (!title || !*title) {
      const char *filename = epub->getCurrentFilename().c_str();
      const char *slash = strrchr(filename, '/');
      title = slash ? slash + 1 : filename;
    }
    label(*page, title, GUTTER, 151, w - 2 * GUTTER, 18);
    if (author && *author)
      label(*page, author, GUTTER, 203, w - 2 * GUTTER, 12, SYSTEM_ITALIC_FONT_INDEX);
    rule(*page, 230);
    if (menu[1].visible)
      action(*page, 0, 2, OTHER_ACTIONS_Y, "Contents");
    action(*page, menu[1].visible ? 1 : 0, menu[1].visible ? 2 : 1, OTHER_ACTIONS_Y, "Book options");
#if INKPLATE_6PLUS
    const int level = backLit.requestedLevel();
    label(*page, "Frontlight", GUTTER, LIGHT_Y - 8, w - 2 * GUTTER, 14);
    page->putStrAt(std::to_string((level * 100 + 31) / 63) + "%", Pos(w - GUTTER, LIGHT_Y - 8),
                   Page::Format{.fontSize = 11, .align = HAlign::RIGHT});
    page->putHighlight(Dim(w - 2 * GUTTER, 10), Pos(GUTTER, LIGHT_Y + 9));
    const int filled = (w - 2 * GUTTER - 4) * level / 63;
    if (filled > 0)
      page->setRegion(Dim(filled, 6), Pos(GUTTER + 2, LIGHT_Y + 11));
    action(*page, 0, 2, LIGHT_Y + 31, "Dimmer");
    action(*page, 1, 2, LIGHT_Y + 31, "Brighter");
#endif
    rule(*page, y - 16);
    action(*page, 0, 3, y, "Library");
    action(*page, 1, 3, y, "Text settings");
    action(*page, 2, 3, y, "Resume book", true);
    label(*page, "Tap the page edges to turn. Tap the centre for controls.", GUTTER, h - 26,
          w - 2 * GUTTER, 9);
  }
  page->paint();
}

void BookParamController::readingAction(const EventMgr::Event &event) {
  using namespace TouchControls;
  if (event.kind != EventMgr::EventKind::TAP)
    return;
  const int x = event.x, y = event.y, w = Screen::getWidth(), actionsY = Screen::getHeight() - 2 * ROW;
  if (dismissNotice) {
    dismissNotice = false;
    showReadingActions();
    return;
  }
  if (moreActions) {
    if (y >= actionsY && y < actionsY + ROW) {
      moreActions = false;
      showReadingActions();
    } else if (y >= NAV_Y && y < NAV_Y + 5 * ROW) {
      switch ((y - NAV_Y) / ROW) {
      case 0:
        revertToDefaults();
        dismissNotice = true;
        break;
      case 1:
        wifiMode();
        break;
      case 2:
        CommonActions::about();
        dismissNotice = true;
        break;
      case 3:
        deleteBook();
        break;
      case 4:
        powerOff();
        break;
      }
    }
    return;
  }
  if (y >= actionsY && y < actionsY + ROW) {
    switch (x * 3 / w) {
    case 0:
      booksList();
      break;
    case 1:
      bookParameters();
      break;
    case 2:
      returnToBook();
      break;
    }
  } else if (y >= OTHER_ACTIONS_Y && y < OTHER_ACTIONS_Y + ROW) {
    if (menu[1].visible && x < w / 2)
      tocCtrl();
    else {
      moreActions = true;
      showReadingActions();
    }
  }
#if INKPLATE_6PLUS
  else if (y >= LIGHT_Y + 31 && y < LIGHT_Y + 31 + ROW) {
    const int current = backLit.requestedLevel();
    const int step = x < w / 2 ? -4 : 4;
    const int next = std::clamp(current + step, 0, 63);
    if (next != current)
      backLit.adjust((next - current) * 4);
    showReadingActions();
  }
#endif
}
#endif

auto BookParamController::enter() -> void {
  // Check if the TOC file exists for the current book.
  // If it doesn't, the TOC menu entry will not be shown.
  auto filePath = epub->getCurrentFilename();
  struct stat fileStat;
  auto dotPos = filePath.find_last_of('.');
  filePath.replace(dotPos, 5, ".toc");
  menu[1].visible = stat(filePath.c_str(), &fileStat) != -1;

  FontsDB *fontsDB{nullptr};
  config.get(Config::Ident::FONTS_DB, &fontsDB);
  setFontCount(fontsDB ? fontsDB->getStandardFontCount() : 0);

  menuViewer = MenuViewer::Make();
  formViewer = FormViewer::Make();

  if (menuViewer) {
    menu[0].func = [this]() { this->returnToBook(); };
    menu[1].func = [this]() { this->tocCtrl(); };
    menu[2].func = [this]() { this->booksList(); };
    menu[3].func = [this]() { this->bookParameters(); };
    menu[4].func = [this]() { this->revertToDefaults(); };
    menu[5].func = [this]() { this->deleteBook(); };
    menu[6].func = [this]() { this->wifiMode(); };
    menu[7].func = CommonActions::about;
    menu[8].func = [this]() { this->powerOff(); };

    #if INKPLATE_6PLUS || TOUCH_TRIAL
      moreActions=dismissNotice=false;
      showReadingActions();
    #else
      menuViewer->show(menu);
    #endif
  }
  bookParamsFormIsShown = false;
}

auto BookParamController::leave(bool goingToDeepSleep) -> void {
  confirmData.reset();
  menuViewer.reset();
  formViewer.reset();
}

auto BookParamController::inputEvent(const EventMgr::Event &event) -> void {
  if (bookParamsFormIsShown) {
    if (formViewer->event(event)) {
      bookParamsFormIsShown = false;
      // if (ok) {
      BookParams *bookParams = epub->getBookParams();

      if (showPictures != oldShowPictures) {
        bookParams->put(BookParams::Ident::SHOW_PICTURES, showPictures);
      }
      if (fontSize != oldFontSize) { bookParams->put(BookParams::Ident::FONT_SIZE, fontSize); }
      if (lineHeight != oldLineHeight) { bookParams->put(BookParams::Ident::LINE_HEIGHT, lineHeight); }
      if (font != oldFont) { bookParams->put(BookParams::Ident::FONT, font); }
      if (columnCount != oldColumnCount) { bookParams->put(BookParams::Ident::COLUMN_COUNT, columnCount); }
      if (useFontsInBook != oldUseFontsInBook) {
        bookParams->put(BookParams::Ident::USE_FONTS_IN_BOOK, useFontsInBook);
      }

      if (bookParams->isModified()) { epub->retrieveBookFormatParams(); }

      bookParams->save();

      if (oldUseFontsInBook != useFontsInBook) {
        pageLocs.stopControlTask();
        if (useFontsInBook) {
          epub->loadFonts();
        } else {
          epub->getFonts().clear();
          epub->getFonts().clearGlyphCaches();
        }
      }

      if (oldFont != font) {
        pageLocs.stopControlTask();
        epub->getFonts().adjustDefaultFont(font);
      }
      // }
      // menuViewer.clearHighlight();
      #if INKPLATE_6PLUS || TOUCH_TRIAL
        showReadingActions();
      #else
        menuViewer->show(menu, 3, true);
      #endif
    }
  } else if (deleteCurrentBook) {
    if (confirmData) {

      bool result;
      std::tie(result, confirmData) = MsgViewer::confirm(event, std::move(confirmData));
      if (result) {
        if (confirmData->ok) {
          const HimemString filePath = epub->getCurrentFilename();
          struct stat       fileStat;

          if (stat(filePath.c_str(), &fileStat) != -1) {
            LOG_I("Deleting {}...", filePath);

            pageLocs.stopControlTask();
            epub.reset();
            unlink(filePath.c_str());

            int16_t     dotPos = filePath.find_last_of('.');

            HimemString paramsFilePath = filePath;
            paramsFilePath.replace(dotPos, 5, ".pars");

            if (stat(paramsFilePath.c_str(), &fileStat) != -1) {
              LOG_I("Deleting file : {}", paramsFilePath);
              unlink(paramsFilePath.c_str());
            }

            HimemString locsFilePath = filePath;
            locsFilePath.replace(dotPos, 5, ".locs");

            if (stat(locsFilePath.c_str(), &fileStat) != -1) {
              LOG_I("Deleting file : {}", locsFilePath);
              unlink(locsFilePath.c_str());
            }

            HimemString tocFilePath = filePath;
            tocFilePath.replace(dotPos, 5, ".toc");

            if (stat(tocFilePath.c_str(), &fileStat) != -1) {
              LOG_I("Deleting file : {}", tocFilePath);
              unlink(tocFilePath.c_str());
            }

            int16_t refreshIndex;
            booksDir.refresh(nullptr, refreshIndex, false);

            appController.setController(AppController::Ctrl::DIR);
          }
        } else {
          MsgViewer::show(MsgViewer::MsgType::INFO, false, false, "Canceled",
                          "The e-book was not deleted.");
        }
        deleteCurrentBook = false;
      }
    }
  }
  #if EPUB_INKPLATE_BUILD
    else if (waitForKeyAfterWifi) {
      MsgViewer::show(MsgViewer::MsgType::INFO, false, true, "Restarting",
                      "The device is now restarting. Please wait.");
      waitForKeyAfterWifi = false;
      stopWebServer();
      inkplate_platform.restart();
    }
  #endif
  else {
    #if INKPLATE_6PLUS || TOUCH_TRIAL
      readingAction(event);
      return;
    #endif
    if (menuViewer->event(event)) {
      LOG_D("Returning to book controller with updated EPub...");
      bookController.becomeOwnerOfBook(std::move(epub));
      appController.setController(AppController::Ctrl::BOOK);
    }
  }
}
