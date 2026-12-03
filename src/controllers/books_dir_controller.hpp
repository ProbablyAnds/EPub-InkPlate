// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#pragma once
#include "global.hpp"

#include "controllers/event_mgr.hpp"
#include "viewers/keyboard_viewer.hpp"
#include "models/epub.hpp"
#include "models/page_locs.hpp"
#include "viewers/books_dir_viewer.hpp"
#include "viewers/linear_books_dir_viewer.hpp"
#include "viewers/matrix_books_dir_viewer.hpp"
#include <string_view>

class BooksDirController {
private:
  static constexpr char const *TAG = "BooksDirController";

  const uint8_t LINEAR_VIEWER = 0;
  const uint8_t MATRIX_VIEWER = 1;

  int32_t bookOffset{0};
  int16_t currentBookIndex{0};
  int16_t lastReadBookIndex{0};
  std::string bookFilename;
  bool bookWasShown{false};

  PageId bookPageId{0, 0};
  BooksDirViewerPtr booksDirViewer{nullptr};

  int8_t viewerId{0};

  bool openIndexedBook(int16_t index, const PageId *resume = nullptr,std::string_view expectedEdition = {});
#if INKPLATE_6PLUS || TOUCH_TRIAL
  enum class View { SHELF, FILTER, KEYBOARD, RESULTS, DETAILS, ERROR, MISSING };
  View view = View::SHELF;
  View detailsBack = View::RESULTS;
  View keyboardBack = View::SHELF;
  KeyboardViewer keyboard;
  BooksDir::Matches matches;
  std::string query, shelfAnchor, shelfAnchorDigest, selectedFilename, selectedDigest, resumeDigest, wakeDigest, notice;
  std::vector<int16_t> shelfOrder;
  int shelfFirst{}, resumeIndex{-1}, detailsActionY{620};
  bool shelfDirty{true}, preserveShelfOrder{};
  uint32_t shelfRevision{};
  void rebuildShelf();
  bool saveNavigation(bool wakingReader=false);
  void shelfInput(const EventMgr::Event &event);
  void pageShelf(int step);
  void startSearch();
  static void previewSearch(Page &page,const std::string &draft);
  void drawError(const char *title, const char *detail);
  size_t resultPage{}, totalMatches{};
  uint32_t resultRevision{};
  bool search();
  void drawResults();
  void drawDetails();
  void showShelf();
  void rememberShelf();
  void searchInput(const EventMgr::Event &event);
#endif

public:
  BooksDirController()  = default;
  ~BooksDirController() = default;

  auto setup() -> void;
  auto inputEvent(const EventMgr::Event &event) -> void;
  auto enter() -> void;
  auto leave(bool goingToDeepSleep = false) -> void;
#if INKPLATE_6PLUS || TOUCH_TRIAL
  void readingStarted();
  bool showingMissing() const { return view==View::MISSING; }
  bool showingDetails() const { return view == View::DETAILS; }
  bool showingShelf() const { return view == View::SHELF; }
  void revisitLibrary() { preserveShelfOrder=false;shelfDirty=true; }
  bool showingFilter() const { return view == View::FILTER; }
  bool showingKeyboard() const { return view == View::KEYBOARD; }
  bool showingResults() const { return view == View::RESULTS; }
  size_t resultCount() const { return matches.size(); }
  size_t currentResultPage() const { return resultPage; }
#endif
  void focusShelfBook(const char *filename);
  bool openShelfBook(const char *filename);
  auto openBookFromPath(const char *bookPath, const PageId &pageId = {0, 0}) -> bool;
  auto saveLastBook(const PageId &pageId, bool goingToDeepSleep) -> void;
  auto showLastBook() -> void;
  auto newOrientation() -> void {
    if (booksDirViewer != nullptr) booksDirViewer->setup();
  }

  [[nodiscard]] inline auto getCurrentBookIndex() -> int16_t { return currentBookIndex; }
  inline auto setCurrentBookIndex(int16_t idx) -> void { currentBookIndex = idx; }
};

#if __BOOKS_DIR_CONTROLLER__
  BooksDirController booksDirController;
#else
  extern BooksDirController booksDirController;
#endif
