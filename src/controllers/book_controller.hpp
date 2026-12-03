// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#pragma once
#include "global.hpp"

#include "controllers/event_mgr.hpp"
#include "models/epub.hpp"
#include "models/edition_state.hpp"
#include "models/page_locs.hpp"
#include "viewers/book_viewer.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "helpers/reader_busy.hpp"
#endif

class BookController {
public:
  BookController()  = default;
  ~BookController() = default;

  inline auto becomeOwnerOfBook(EPubPtr epubPtr) -> void { epub = std::move(epubPtr); }

  auto inputEvent(const EventMgr::Event &event) -> void;
  auto enter() -> void;
  auto leave(bool goingToDeepSleep = false) -> void;
  bool openBook(const HimemString &bookTitle, const HimemString &bookFilename,
                const PageId &pageId);
  enum class OpenResult { Opened, MissingEdition, Unreadable };
  OpenResult openEdition(const HimemString &title,const HimemString &path,const PageId &legacy,
                         std::string_view expectedEdition);
  // void put_str(const char *str, int xpos, int ypos);

  int currentFontSize() const { return epub ? epub->getBookFormatParams()->fontSize : -1; }
  const char *currentFilename() const { return epub ? epub->getCurrentFilename().c_str() : ""; }
  inline const PageId &getCurrentPageId() { return currentPageId; }
  inline auto setCurrentPageId(const PageId &pageId) -> void { sourceAnchor = pageId; }
  const PageId &logicalAnchor() const { return sourceAnchor; }
  EPub *activeBook() const { return epub.get(); }
  bool isBookOpen(std::string_view basename) const;
  void redrawCurrent(bool partial = false);
  bool checkpoint();
  bool pendingPreparation() const { return pending != Pending::None; }
  bool hasRenderedPassage() const {
    return !opening && !showingError && !pendingPreparation() && bookViewer && bookViewer->hasPresentedPage();
  }
  void pollPreparation();
  bool loadContents();
  bool paintSleep(bool cover);
  enum class MoveResult { Displayed, Waiting, Unavailable, DisplayFailed, SaveFailed };
  MoveResult moveTo(PageId anchor);
  bool goTo(PageId anchor);
  bool turnWithControls(int steps);
  bool goToPage(int oneBased);
  int pageNumber();
  int pageCount();
  std::vector<PageId> bookmarks() const;
  bool addBookmark();
  bool removeBookmark(PageId anchor);
  bool markFinished();
  bool isFinished() const { return record.finished; }
  ReadingStyle readingStyle() const;
  static ReadingStyle defaultReadingStyle();
  bool applyReadingStyle(const ReadingStyle &style, ReadingScope scope);
  struct ShelfState { std::string digest; uint64_t recent{}; bool finished{}, readable{}; };
  static ShelfState shelfState(std::string_view absolutePath);
  static void migrateLegacyShelf();

private:
  static constexpr char const *TAG = "BookController";

  EPubPtr epub{nullptr};
  uint32_t openedShelfRevision{};
  Screen::PixelResolution openedResolution{Screen::PixelResolution::ONE_BIT};

  PageId currentPageId{0, 0};
  PageId sourceAnchor{0, 0};
  EditionState::Record record;
  std::string digest, openedFilename;
  enum class Recovery { None, StartOver, RetryDisplay };
  Recovery recovery{Recovery::None};
  bool opening{}, showingError{}, warmLayoutChanged{};
#if INKPLATE_6PLUS || TOUCH_TRIAL
  std::optional<ReaderBusy::Scope> foregroundWork;
#endif
  void finishedWork();
  struct StyleEdit {
    ReadingScope scope;
    ReadingStyle previousDefaults, overrides;
    std::string previousFamily, family;
  };
  std::optional<StyleEdit> styleEdit;
  bool commitStyle();
  void rollbackStyle();
  bool prepareStyle(const ReadingStyle &overrides, const std::string &family);
  bool finishStyle();
  enum class Pending { None, Opening, Move, Turn, Reflow };
  Pending pending{Pending::None};
  PageId pendingAnchor{};
  int pendingSteps{};
  std::chrono::steady_clock::time_point pendingSince;
  void awaitPage(Pending kind, PageId anchor, int steps, int16_t spine);
  void presentOpen(bool allowWait=true);
  void openingFailed(bool displayFailed=false);

  BookViewerPtr bookViewer{nullptr};
  bool persist(EditionState::Record candidate);
  bool prepare(PageId anchor, PageId &mapped);
  void turn(int steps);
  void showFailure(const char *reason);
};

#if __BOOK_CONTROLLER__
BookController bookController;
#else
extern BookController bookController;
#endif
