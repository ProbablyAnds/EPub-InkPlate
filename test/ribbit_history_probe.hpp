#pragma once

#include "reader_paths.hpp"
#include "models/nvs_mgr.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/book_controller.hpp"
#include "controllers/app_controller.hpp"
#include <array>
#include <algorithm>
#include "models/edition_state.hpp"
#include <cstdio>

// Exercise the normal reader on eleven distinct, disposable editions.
inline const char *runFixtureHistoryTest(bool (*waitForLayout)()) {
  if (!ReaderPaths::fixtureProfile) return "history-profile";
  auto name = [](unsigned n) {
    char path[28];
    snprintf(path,sizeof(path),"rr-size-%03u.epub",n+3);
    return std::string(path);
  };
  auto open = [&](unsigned n) {
    appController.setController(AppController::Ctrl::DIR);
    appController.finishTransitions();
    if (!booksDirController.openShelfBook(name(n).c_str())) return false;
    appController.finishTransitions();
    return appController.current()==AppController::Ctrl::BOOK &&
           bookController.isBookOpen(name(n)) && waitForLayout();
  };
  auto failure = [](const char *stage,unsigned index) -> const char * {
    // Only fixture ordinals and page-map counts leave the board.
    static char text[72];
    std::snprintf(text,sizeof(text),"%s,%u,%lu",stage,index+1,
                  static_cast<unsigned long>(pageLocs.getGeneratedPageEntryCount()));
    return text;
  };
  uint32_t oldId{};
  NVSMgr::NVSData oldLast{};
  bool hadLast=nvsMgr.getLast(oldId,oldLast);
  const PageId start{0,0};
  PageId saved{};
  std::array<std::string,11> digests;
  std::array<uint32_t,11> ids{};
  for (unsigned i=0;i<digests.size();++i) {
    if (!booksDir.getBookId(booksDir.findByFilename(name(i).c_str()),ids[i])) return failure("history-book-id",i);
    if (!open(i) || !bookController.hasRenderedPassage() || !(bookController.logicalAnchor()==start))
      return failure("history-open-passage",i);
    const std::string file=std::string(ReaderPaths::books())+"/"+name(i);
    digests[i]=BookController::shelfState(file).digest;
    if (!EditionState::validDigest(digests[i]) ||
        digests[i]!=bookController.activeBook()->getEditionDigest() ||
        std::find(digests.begin(),digests.begin()+i,digests[i])!=digests.begin()+i)
      return failure("history-edition-identity",i);
    const auto initial=EditionState::lookup(ReaderPaths::root(),digests[i]);
    if (!initial || !initial->revision || !initial->recent || initial->anchor!=EditionState::Anchor{0,0})
      return failure("history-open-journal",i);
    // Each of the three short spine items in rr-a.epub is a single page.
    PageId target;
    if (!pageLocs.atOrdinal(2,target) || !(target==PageId{1,0})) return failure("history-page-map",i);
    using Move = BookController::MoveResult;
    switch (bookController.moveTo(target)) {
    case Move::Waiting: return failure("history-turn-wait",i);
    case Move::Unavailable: return failure("history-turn-prepare",i);
    case Move::DisplayFailed: return failure("history-turn-panel",i);
    case Move::SaveFailed: return failure("history-turn-journal",i);
    case Move::Displayed: break;
    }
    if (!bookController.hasRenderedPassage() || !(bookController.logicalAnchor()==target))
      return failure("history-turn-position",i);
    if (!bookController.checkpoint()) return failure("history-checkpoint",i);
    const auto turned=EditionState::lookup(ReaderPaths::root(),digests[i]);
    if (!turned || turned->revision!=initial->revision+1 || turned->recent!=initial->recent ||
        turned->anchor!=EditionState::Anchor{target.itemrefIndex,target.offset})
      return failure("history-turn-readback",i);
    if (!i) {
      saved=bookController.logicalAnchor();
      if (saved==start || !bookController.addBookmark()) return "history-original-bookmark";
    }
  }
  appController.setController(AppController::Ctrl::DIR);
  appController.finishTransitions();
  if (!nvsMgr.setup() || nvsMgr.idExists(ids.front())) return "history-cache-eviction";
  for (unsigned i=0;i<digests.size();++i) {
    const auto record=EditionState::lookup(ReaderPaths::root(),digests[i]);
    if (!record || !record->recent || record->anchor!=EditionState::Anchor{saved.itemrefIndex,saved.offset})
      return failure("history-card-record",i);
    NVSMgr::NVSData cached{};
    if (i && (!nvsMgr.getLocation(ids[i],cached) || cached.itemrefIndex!=saved.itemrefIndex || cached.offset!=saved.offset))
      return failure("history-cache-retained",i);
  }
  if (!open(0) || !(bookController.logicalAnchor()==saved)) return "history-passage-restore";
  auto marks=bookController.bookmarks();
  if (marks.size()!=1 || !(marks.front()==saved)) return "history-bookmark-restore";
  appController.setController(AppController::Ctrl::DIR);
  appController.finishTransitions();
  bookController.leave(true);
  if (hadLast && !nvsMgr.saveLocation(oldId,oldLast)) return "history-fixture-restore";
  return nullptr;
}
