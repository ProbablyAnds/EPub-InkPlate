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
  uint32_t firstId;
  if (!booksDir.getBookId(booksDir.findByFilename(name(0).c_str()),firstId))
    return "history-first-id";
  uint32_t oldId{};
  NVSMgr::NVSData oldLast{};
  bool hadLast=nvsMgr.getLast(oldId,oldLast);
  const PageId start{0,0};
  PageId saved{};
  std::array<std::string,11> digests;
  for (unsigned i=0;i<digests.size();++i) {
    if (!open(i) || !(bookController.logicalAnchor()==start)) return "history-edition-open";
    const std::string file=std::string(ReaderPaths::books())+"/"+name(i);
    digests[i]=BookController::shelfState(file).digest;
    if (!EditionState::validDigest(digests[i]) ||
        std::find(digests.begin(),digests.begin()+i,digests[i])!=digests.begin()+i)
      return "history-edition-identity";
    if (!bookController.goToPage(2) || !bookController.checkpoint()) return "history-turn-save";
    if (!i) {
      saved=bookController.logicalAnchor();
      if (saved==start || !bookController.addBookmark()) return "history-original-bookmark";
    }
  }
  appController.setController(AppController::Ctrl::DIR);
  appController.finishTransitions();
  if (!nvsMgr.setup() || nvsMgr.idExists(firstId)) return "history-cache-eviction";
  for (const auto &digest:digests) {
    auto record=EditionState::lookup(ReaderPaths::root(),digest);
    if (!record || !record->recent || !record->revision) return "history-card-record";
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
