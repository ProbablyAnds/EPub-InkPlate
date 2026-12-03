// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#pragma once

#include "global.hpp"
#include "himem.hpp"
#include "models/books_dir.hpp"
#include "viewers/touch_controls.hpp"

using BooksDirViewerPtr = HimemUniquePtr<class BooksDirViewer>;
class BooksDirViewer {
public:
  BooksDirViewer()          = default;
  virtual ~BooksDirViewer() = default;

  std::string continueTitle, continueAuthor;
  bool canContinue() const { return !continueTitle.empty(); }
  int shelfTop() const {
    return (canContinue() ? 295 : 178) +
           (booksDir.skippedBooks() || booksDir.getBookCount() > 200 ? 40 : 0);
  }
  void shelfHeader(Page &page) const {
    using namespace TouchControls;
    const int w = Screen::getWidth();
    const auto count = booksDir.getBookCount();
    heading(page, "Library", std::to_string(count) + (count == 1 ? " book" : " books"));
    action(page, 0, 3, NAV_Y, "Find a book");
    action(page, 1, 3, NAV_Y, "Get books / Wi-Fi");
    action(page, 2, 3, NAV_Y, "Settings");
    if (canContinue()) {
      page.putHighlight(Dim(w - 2 * GUTTER, 112), Pos(GUTTER, RESUME_Y));
      page.setRegion(Dim(6, 112), Pos(GUTTER, RESUME_Y));
      label(page, "Continue reading", GUTTER + 23, RESUME_Y + 29, w - 2 * GUTTER - 68, 9);
      label(page, continueTitle, GUTTER + 23, RESUME_Y + 71, w - 2 * GUTTER - 85, 15);
      label(page, continueAuthor, GUTTER + 23, RESUME_Y + 101, w - 2 * GUTTER - 85, 9,
            SYSTEM_ITALIC_FONT_INDEX);
      page.putStrAt(">", Pos(w - GUTTER - 35, RESUME_Y + 76), Page::Format{.fontSize = 15});
    }
    if (!booksDir.isAvailable()) {
      label(page, "Cannot open Library", GUTTER, shelfTop() + 66, w - 2 * GUTTER, 18);
      label(page, "Check the microSD card and its books folder.", GUTTER, shelfTop() + 120,
            w - 2 * GUTTER, 11);
    } else if (!count) {
      label(page, "Your shelf is empty", GUTTER, shelfTop() + 66, w - 2 * GUTTER, 18);
      label(page, "Choose Get books to add your first EPUB.", GUTTER, shelfTop() + 120, w - 2 * GUTTER,
            11);
    } else if (booksDir.skippedBooks() || count > 200) {
      std::string status = booksDir.skippedBooks() ? std::to_string(booksDir.skippedBooks()) +
                                                         " files skipped. Check EPUBs and their names."
                                                   : "Find shows the first 200 matches.";
      label(page, status, GUTTER, shelfTop() - 12, w - 2 * GUTTER, 9);
    }
  }

  virtual auto setup() -> void = 0;

  virtual int16_t showPageAndHighlight(int16_t bookIdx) = 0;
  virtual auto highlightBook(int16_t bookIdx) -> void = 0;
  virtual auto clearHighlight() -> void = 0;

  virtual int16_t nextPage() = 0;
  virtual int16_t prevPage()   = 0;
  virtual int16_t nextItem()   = 0;
  virtual int16_t prevItem()   = 0;
  virtual int16_t nextColumn() = 0;
  virtual int16_t prevColumn() = 0;

  virtual int16_t getIndexAt(uint16_t x, uint16_t y) = 0;
};
