// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#define __BOOKS_DIR_CONTROLLER__ 1
#include "controllers/books_dir_controller.hpp"
#include "picture.hpp"

#include "config.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/book_controller.hpp"
#include "models/books_dir.hpp"
#include "models/nvs_mgr.hpp"
#include "viewers/book_viewer.hpp"
#include "helpers/show_load_icon.hpp"

#include "reader_paths.hpp"
#include "viewers/msg_viewer.hpp"
#include <fstream>
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "viewers/library_shelf.hpp"
#include "viewers/reader_shell.hpp"
#include "controllers/device_pages.hpp"
#include "models/edition_digest.hpp"
#include "models/edition_state.hpp"
#include "models/local_edition_details.hpp"
#include "models/shelf_context.hpp"
#include <unordered_map>
#include <sys/stat.h>
#endif

#if EPUB_INKPLATE_BUILD
  #include "models/nvs_mgr.hpp"
#endif

auto BooksDirController::setup() -> void {
  // Retrieve the information related to the last book read by the user.
  // This is stored in the NVS on the ESP32, or in a flat file on Linux.
  // If the user was reading a book at the last entry to deep sleep, it will be
  // shown on screen instead of the books directory list.

  currentBookIndex        = -1;
  lastReadBookIndex       = -1;
  bookPageId.itemrefIndex = -1;
  bookPageId.offset       = -1;
  bookWasShown            = false;

  #if EPUB_INKPLATE_BUILD

    int16_t dummy;
    if (!booksDir.readBooksDirectory(nullptr, dummy)) {
      LOG_E("There was issues reading books directory.");
    } else {

      NVSMgr::NVSData nvsData;
      uint32_t        id;

      if (nvsMgr.getLast(id, nvsData)) {
        bookPageId.itemrefIndex = nvsData.itemrefIndex;
        bookPageId.offset       = nvsData.offset;
        bookWasShown            = nvsData.wasShown;

        int16_t idx;
        if ((idx = booksDir.getSortedIdxFromId(id)) != -1) {

          lastReadBookIndex = currentBookIndex = idx;
          if (auto record = booksDir.getBookData(idx)) bookFilename = record->filename;

          // LOG_I("last book id: {} page:({}, {}) wasShown:{}", id,
          // bookPageId.itemrefIndex,
          //       bookPageId.offset, bookWasShown ? "yes" : "no");

          LOG_D("Last book ref index: {}", bookPageId.itemrefIndex);
          LOG_D("Last book offset: {}",    bookPageId.offset);
          LOG_D("Show it now: {}",         bookWasShown ? "yes" : "no");
        }
      }
    }

  #else

    std::string   bookFilenameBuffer;
    char *        filename = nullptr;

    std::ifstream f(MAIN_FOLDER "/last_book.txt");
    if (f.is_open() && std::getline(f, bookFilenameBuffer)) {
      if (!bookFilenameBuffer.empty() && (bookFilenameBuffer.back() == '\r')) {
        bookFilenameBuffer.pop_back();
      }

      std::string buffer;
      if (std::getline(f, buffer)) {
        bookPageId.itemrefIndex = atoi(buffer.c_str());

        if (std::getline(f, buffer)) {
          bookPageId.offset = atoi(buffer.c_str());

          if (std::getline(f, buffer)) {
            int8_t wasShown = atoi(buffer.c_str());
            filename        = bookFilenameBuffer.data();
            bookWasShown    = (bool)wasShown;
          }
        }
      }
    }

    int16_t dbIdx = -1;
    // Read the directory, returning the book index (dbIdx).
    if (!booksDir.readBooksDirectory(filename, dbIdx)) {
      LOG_E("There was issues reading books directory.");
    }

    // The retrieved dbIdx is the index in the database of the last book
    // read by the user. We need the
    // index in the sorted list of books as this is what the
    // BookController expect.

    if (dbIdx != -1) {
      lastReadBookIndex = booksDir.getSortedIdx(dbIdx);
      currentBookIndex  = lastReadBookIndex;
      bookFilename      = bookFilenameBuffer;
    }

    LOG_D("Book to show: idx:{} page:({}, {}) wasShown:{}", lastReadBookIndex,
          bookPageId.itemrefIndex, bookPageId.offset, bookWasShown ? "yes" : "no");

  #endif
#if INKPLATE_6PLUS || TOUCH_TRIAL
  shelfDirty=true;
  ShelfContext::State nav;
  if(booksDir.isAvailable() && ShelfContext::load(ReaderPaths::root(),nav)) {
    shelfFirst=nav.first;shelfAnchor=nav.anchor;shelfAnchorDigest=nav.anchorDigest;
    selectedFilename=nav.selected;selectedDigest=nav.selectedDigest;
    resultPage=nav.page;query=nav.query;
    if(nav.results && !query.empty()) {view=View::RESULTS;resultRevision=UINT32_MAX;}
    bookWasShown=false;
    if(!nav.wakeDigest.empty()) {
      int16_t candidate=-1;
      std::string name;
      booksDir.visitEditions([&](int16_t index,const char *alias,const char *edition) {
        if(nav.wakeDigest==edition && (candidate<0 || nav.wakeName==alias)) {candidate=index;name=alias;}
      });
      if(candidate>=0) {
        const auto saved=EditionState::lookup(ReaderPaths::root(),nav.wakeDigest);
        if(saved && saved->recent) {
          bookFilename=name;lastReadBookIndex=currentBookIndex=candidate;bookWasShown=true;wakeDigest=nav.wakeDigest;
        }
      }
    }
  } else if(bookWasShown) {
    if(lastReadBookIndex<0 || bookFilename.empty()) bookWasShown=false;
    else {
      auto actual=BookController::shelfState(std::string(ReaderPaths::books())+"/"+bookFilename);
      bookWasShown=actual.readable && EditionState::trustedLegacy(ReaderPaths::root(),bookFilename,actual.digest);
      if(bookWasShown) wakeDigest=actual.digest;
    }
  }
#endif
}
#include <cstring>

auto BooksDirController::saveLastBook(const PageId &pageId, bool goingToDeepSleep) -> void {
  // As we leave, we keep the information required to return to the book
  // in the NVS space. If this is called just before going to deep sleep, we
  // set the "WAS_SHOWN" boolean to true, such that when the device will
  // be booting, it will display the last book at the last page shown.

  bookPageId = pageId;
#if INKPLATE_6PLUS || TOUCH_TRIAL
  shelfDirty=true;
  saveNavigation(goingToDeepSleep);
#endif

  #if EPUB_INKPLATE_BUILD

    uint32_t bookId;

    const int16_t readingIndex = booksDir.findByFilename(bookFilename.c_str());
    if (readingIndex >= 0 && booksDir.getBookId(readingIndex, bookId)) {

      NVSMgr::NVSData nvsData = { .offset       = pageId.offset,
                                  .itemrefIndex = pageId.itemrefIndex,
                                  .wasShown     = static_cast<uint8_t>(goingToDeepSleep ? 1 : 0),
                                  .filler       = 0 };

      if (!nvsMgr.saveLocation(bookId, nvsData)) {
        LOG_E("Unable to save current ebook location");
      }
      lastReadBookIndex = booksDir.getSortedIdxFromId(bookId);

      // LOG_I("Saved last book location: id:{} page:({}, {}) wasShown:{}", bookId,
      //       pageId.itemrefIndex, pageId.offset, goingToDeepSleep ? "yes" : "no");
    }

  #else

    std::ofstream f(MAIN_FOLDER "/last_book.txt");
    if (f.is_open()) {
      f << bookFilename << '\n'
        << pageId.itemrefIndex << '\n'
        << pageId.offset << '\n'
        << (goingToDeepSleep ? 1 : 0) << '\n';
    }
  #endif
}

auto BooksDirController::showLastBook() -> void {

  bookWasShown = false;
  int16_t index = booksDir.findByFilename(bookFilename.c_str());
#if INKPLATE_6PLUS || TOUCH_TRIAL
  // Consume the wake request before opening the EPUB. A completed reader frame re-arms it.
  if (!saveNavigation()) {
    view=View::ERROR;drawError("Cannot resume automatically","Your saved passage is kept. Check the card.");return;
  }
  if (index >= 0) { openIndexedBook(index,&bookPageId,wakeDigest); return; }
  shelfDirty=true;view=View::MISSING;
  drawError("Book no longer on card","Your saved passage is kept for the matching edition.");
#else
  if (index >= 0) openIndexedBook(index,&bookPageId);
#endif
}

auto BooksDirController::openIndexedBook(int16_t index,const PageId *resume,std::string_view expectedEdition) -> bool {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  ReaderBusy::Scope busy(ReaderBusy::Action::Opening);
#endif
  auto book = index>=0 && index<booksDir.getBookCount() ? booksDir.getBookData(index) : nullptr;
  if (!book) {
#if INKPLATE_6PLUS || TOUCH_TRIAL
    view=View::MISSING;
    drawError("Book no longer on card","Your saved passage is kept for the matching edition.");
#else
    MsgViewer::show(MsgViewer::MsgType::ALERT, true, true, "Cannot read book information",
                    "Check the microSD card and refresh Library.");
#endif
    return false;
  }
  HimemString path = ReaderPaths::books();
  path += '/';
  path += book->filename;
  PageId location{0, 0};
  if (resume) location = *resume;
  else {
#if EPUB_INKPLATE_BUILD
    NVSMgr::NVSData saved;
    if (nvsMgr.getLocation(book->id, saved)) location = {saved.itemrefIndex, saved.offset};
#else
    if (bookFilename == book->filename) location = bookPageId;
#endif
  }
  const auto opened=bookController.openEdition(book->title,path,location,expectedEdition);
  if (opened!=BookController::OpenResult::Opened) {
#if INKPLATE_6PLUS || TOUCH_TRIAL
    if (opened==BookController::OpenResult::MissingEdition) {
      shelfDirty=true;view=View::MISSING;
      drawError("Book no longer on card","Your saved passage is kept for the matching edition.");
    } else {
      view=View::ERROR;drawError("Cannot open book","Your saved passage is kept. Check the EPUB and the card.");
    }
#else
    MsgViewer::show(MsgViewer::MsgType::ALERT,true,true,"Cannot open book","Check the EPUB and the microSD card.");
#endif
    return false;
  }
  bookFilename = book->filename;
  bookPageId = bookController.logicalAnchor();
  lastReadBookIndex = index;
  currentBookIndex = index;
  appController.setController(AppController::Ctrl::BOOK);
  return true;
}

void BooksDirController::focusShelfBook(const char *filename) {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  view = View::SHELF;
  query.clear();
  matches.clear();
  shelfDirty=true;
  shelfAnchor = filename;
  preserveShelfOrder=false;
  shelfAnchorDigest.clear();
#endif
  currentBookIndex = booksDir.findByFilename(filename);
}

bool BooksDirController::openShelfBook(const char *filename) {
  focusShelfBook(filename);
  return openIndexedBook(currentBookIndex);
}

auto BooksDirController::openBookFromPath(const char *bookPath, const PageId &pageId) -> bool {
  if ((bookPath == nullptr) || (*bookPath == '\0')) { return false; }

  static HimemString bookFilenameLocal;
  static HimemString bookTitleLocal;

  const char *       filenameOnly = std::strrchr(bookPath, '/');
  filenameOnly             = (filenameOnly != nullptr) ? (filenameOnly + 1) : bookPath;

  int16_t found=-1;
  bookTitleLocal.clear();

  for (int16_t idx = 0; idx < booksDir.getBookCount(); ++idx) {
    auto book = booksDir.getBookData(static_cast<uint16_t>(idx));
    if ((book != nullptr) && (std::strcmp(book->filename, filenameOnly) == 0)) {
      found=idx;
      bookTitleLocal    = book->title;
      break;
    }
  }

  if (bookTitleLocal.empty()) {
    bookTitleLocal = filenameOnly;
  }

  bookFilenameLocal = bookPath;

  if (!bookController.openBook(bookTitleLocal, bookFilenameLocal, pageId)) return false;
  bookFilename=filenameOnly;currentBookIndex=lastReadBookIndex=found;
  appController.setController(AppController::Ctrl::BOOK);
  return true;
}

auto BooksDirController::enter() -> void {

  LOG_D("===> enter()...");
  config.get(Config::Ident::DIR_VIEW, &viewerId);
  #if !(INKPLATE_6PLUS || TOUCH_TRIAL)
  if (viewerId == LINEAR_VIEWER) {
    booksDirViewer = LinearBooksDirViewer::Make();
  } else {
    booksDirViewer = MatrixBooksDirViewer::Make();
  }

  showLoadIcon();
  booksDirViewer->setup();
  screen.forceFullUpdate();
  #endif

  if (bookWasShown && (lastReadBookIndex != -1)) {
    showLastBook();
  } else {
    #if INKPLATE_6PLUS || TOUCH_TRIAL
      if (view == View::RESULTS) drawResults();
      else if(view==View::DETAILS) drawDetails();
      else showShelf();
    #else
    if (currentBookIndex == -1) { currentBookIndex = 0; }
    currentBookIndex = booksDirViewer->showPageAndHighlight(currentBookIndex);
    #endif
  }
}

auto BooksDirController::leave(bool goingToDeepSleep) -> void {
  LOG_D("===> leave()...");

#if INKPLATE_6PLUS || TOUCH_TRIAL
  if(goingToDeepSleep) saveNavigation();
#endif
  // Browsing the shelf must never move or evict a saved reading position.

  booksDirViewer.reset();
}

#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || TOUCH_TRIAL
  auto BooksDirController::inputEvent(const EventMgr::Event &event) -> void {
    #if INKPLATE_6PLUS || TOUCH_TRIAL
      if (view==View::SHELF || view==View::FILTER) shelfInput(event);
      else searchInput(event);
      return;
    #else
    switch (event.kind) {
    case EventMgr::EventKind::SWIPE_RIGHT:
      LOG_D("[SWIPE_RIGHT]");
      currentBookIndex = booksDirViewer->prevPage();
      break;

    case EventMgr::EventKind::SWIPE_LEFT:
      LOG_D("[SWIPE_LEFT]");
      currentBookIndex = booksDirViewer->nextPage();
      break;

    case EventMgr::EventKind::TAP:
      {
        int16_t index = booksDirViewer->getIndexAt(event.x, event.y);
        #if INKPLATE_6PLUS || TOUCH_TRIAL
          rememberShelf();
          if (index >= 0 && index < booksDir.getBookCount() && !openIndexedBook(index)) view = View::ERROR;
        #else
          if ((viewerId == MATRIX_VIEWER || event.x < Screen::getWidth()/3) &&
              index >= 0 && index < booksDir.getBookCount()) openIndexedBook(index);
          else appController.setController(AppController::Ctrl::OPTION);
        #endif
      }
      break;

    case EventMgr::EventKind::HOLD:
      currentBookIndex = booksDirViewer->getIndexAt(event.x, event.y);
      if ((currentBookIndex >= 0) && (currentBookIndex < booksDir.getBookCount())) {
        LOG_D("[HOLD] Book Index: {}", currentBookIndex);
        #if INKPLATE_6PLUS || TOUCH_TRIAL
        auto book = booksDir.getBookData(currentBookIndex);
        if (book) {
          selectedFilename = book->filename;
          rememberShelf();
          detailsBack = View::SHELF;
          drawDetails();
        }
        #else
        booksDirViewer->highlightBook(currentBookIndex);
        #endif
      }
      break;

    case EventMgr::EventKind::RELEASE:
      LOG_D("[RELEASE]");
      #if INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
        ESP::delay(1000);
      #endif

      #if !(INKPLATE_6PLUS || TOUCH_TRIAL)
      booksDirViewer->clearHighlight();
      #endif
      break;

    default:
      break;
    }
    #endif
  }
#else
  auto BooksDirController::inputEvent(const EventMgr::Event &event) -> void {

    switch (event.kind) {
    #if EXTENDED_CASE || BLE_KEYPAD
      case EventMgr::EventKind::PREV:
    #else
      case EventMgr::EventKind::DBL_PREV:
        #endif
        currentBookIndex = booksDirViewer->prevColumn();
        break;

        #if EXTENDED_CASE || BLE_KEYPAD
          case EventMgr::EventKind::NEXT:
        #else
          case EventMgr::EventKind::DBL_NEXT:
            #endif
            currentBookIndex = booksDirViewer->nextColumn();
            break;

            #if EXTENDED_CASE || BLE_KEYPAD
              case EventMgr::EventKind::DBL_PREV:
            #else
              case EventMgr::EventKind::PREV:
                #endif
                currentBookIndex = booksDirViewer->prevItem();
                break;

                #if EXTENDED_CASE || BLE_KEYPAD
                  case EventMgr::EventKind::DBL_NEXT:
                #else
                  case EventMgr::EventKind::NEXT:
                    #endif
                    currentBookIndex = booksDirViewer->nextItem();
                    break;

                  case EventMgr::EventKind::SELECT:
                    openIndexedBook(currentBookIndex);
                    break;

                  case EventMgr::EventKind::DBL_SELECT:
                    appController.setController(AppController::Ctrl::OPTION);
                    break;

                  case EventMgr::EventKind::NONE:
                    break;

                  default:
                    break;
    }
  }
#endif
#if INKPLATE_6PLUS || TOUCH_TRIAL
namespace {
using namespace ReaderShell;
constexpr int resultsTop=294,resultPitch=98,resultsPerPage=6;
void searchHeader(Page &p,const char *heading) {
  button(p,"‹ Back",28,30,112,75);
  center(p,heading,412,78,12);
  rule(p,28,122,702);
}
void resultRow(Page &p,const BooksDir::PartialRecord &row,int top) {
  box(p,28,top,702,91);
  text(p,row.title[0]?row.title:row.filename,47,top+39,664,11);
  std::string second=row.author;
  if(!second.empty()) second+=" · ";
  second+=row.filename;
  text(p,second,47,top+75,664,9);
}
}
void BooksDirController::rememberShelf() {
  preserveShelfOrder=true;
  if(shelfFirst>=0 && shelfFirst<int(shelfOrder.size())) {
    if(auto record=booksDir.getBookData(shelfOrder[shelfFirst])) {
      shelfAnchor=record->filename;shelfAnchorDigest=record->edition;
    }
  }
}
void BooksDirController::readingStarted() {
  saveNavigation(true);
}
bool BooksDirController::saveNavigation(bool wakingReader) {
  if(!booksDir.isAvailable()) return false;
  ShelfContext::State nav;
  nav.results=view==View::RESULTS || (view==View::DETAILS && detailsBack==View::RESULTS) ||
              (view==View::KEYBOARD && keyboardBack==View::RESULTS);
  nav.first=shelfFirst;nav.page=resultPage;nav.anchor=shelfAnchor;nav.anchorDigest=shelfAnchorDigest;
  if(wakingReader && bookController.isBookOpen(bookFilename)) {
    nav.wakeName=bookFilename;nav.wakeDigest=bookController.activeBook()->getEditionDigest();
  }
  nav.selected=selectedFilename;nav.selectedDigest=selectedDigest;nav.query=query;
  if(ShelfContext::save(ReaderPaths::root(),nav)) return true;
  LOG_W("Could not save library context");
  return false;
}
void BooksDirController::rebuildShelf() {
  std::vector<int16_t> origin;
  if(preserveShelfOrder && shelfRevision==booksDir.getRevision()) origin=std::move(shelfOrder);
  shelfOrder.clear();resumeIndex=-1;resumeDigest.clear();
  if(!booksDir.isAvailable()) {
    shelfFirst=0;shelfDirty=false;shelfRevision=booksDir.getRevision();
    return;
  }
  auto recents=EditionState::recents(ReaderPaths::root());
  std::unordered_map<std::string_view,size_t> rank;
  for(size_t i=0;i<recents.size();++i) rank.emplace(recents[i].digest,i);
  std::vector<int16_t> candidates(recents.size(),-1);
  std::vector<bool> added(booksDir.getBookCount());
  int16_t anchor=-1;
  booksDir.visitEditions([&](int16_t index,const char *name,const char *edition) {
    if((!shelfAnchorDigest.empty() && shelfAnchorDigest==edition) || (shelfAnchorDigest.empty() && shelfAnchor==name))
      if(anchor<0 || shelfAnchor==name) anchor=index;
    auto match=rank.find(edition);
    if(match==rank.end()) return;
    auto ordinal=match->second;
    if(candidates[ordinal]<0 || recents[ordinal].basename==name) candidates[ordinal]=index;
  });
  for(size_t i=0;i<recents.size();++i) {
    auto index=candidates[i];
    if(index<0 || added[index]) continue;
    if(resumeIndex<0 && !recents[i].finished) {
      auto indexed=booksDir.getBookData(index);
      if(!indexed) continue;
      auto actual=BookController::shelfState(std::string(ReaderPaths::books())+"/"+indexed->filename);
      if(!actual.readable || actual.digest!=recents[i].digest) continue;
      resumeIndex=index;resumeDigest=actual.digest;
    }
    shelfOrder.push_back(index);added[index]=true;
  }
  for(int16_t i=0;i<booksDir.getBookCount();++i) if(!added[i]) shelfOrder.push_back(i);
  if(!origin.empty()) shelfOrder=std::move(origin);
  auto match=std::find(shelfOrder.begin(),shelfOrder.end(),anchor);
  if(match!=shelfOrder.end()) shelfFirst=int(match-shelfOrder.begin());
  shelfFirst=std::clamp(shelfFirst,0,std::max(0,int(shelfOrder.size())-1));
  shelfDirty=false;shelfRevision=booksDir.getRevision();
}
void BooksDirController::showShelf() {
  view=View::SHELF;
  if(shelfDirty || shelfRevision!=booksDir.getRevision()) rebuildShelf();
  // Resolve an edition anchor to the page containing it under the current layout.
  // A restored index inside a page must not hide that page's earlier editions.
  const int slots=viewerId==MATRIX_VIEWER?6:4;
  shelfFirst-=shelfFirst%slots;
  if(!shelfOrder.empty()) currentBookIndex=shelfOrder[shelfFirst];
  LibraryShelf::draw(shelfOrder,shelfFirst,viewerId==MATRIX_VIEWER,resumeIndex,false);
}
void BooksDirController::pageShelf(int step) {
  int pageSize=viewerId==MATRIX_VIEWER?6:4;
  if((step>0 && shelfFirst+pageSize>=int(shelfOrder.size())) || (step<0 && shelfFirst==0)) return;
  shelfFirst=std::max(0,shelfFirst+step*pageSize);
  rememberShelf();showShelf();
}
void BooksDirController::startSearch() {
  keyboardBack=view==View::RESULTS?View::RESULTS:View::SHELF;
  if(keyboardBack==View::SHELF) {
    query.clear();selectedFilename.clear();selectedDigest.clear();
    resultPage=0;matches.clear();totalMatches=0;
  }
  view=View::KEYBOARD;
  keyboard.begin("Find by title or author",query,80,false,previewSearch);
}
void BooksDirController::shelfInput(const EventMgr::Event &e) {
  using namespace ReaderShell;
  int px=designX(e.x),py=designY(e.y);
  if(view==View::FILTER) {
    if(e.kind!=EventMgr::EventKind::TAP) return;
    if(px>=409 && px<735 && py>=460 && py<707) {
      int option=(py-460)/82;
      if(option==0) revisitLibrary();
      if(option>=1) {
        const int8_t previous=viewerId;
        viewerId=option==1?MATRIX_VIEWER:LINEAR_VIEWER;
        config.put(Config::Ident::DIR_VIEW,viewerId);
        if(!config.save()) {
          viewerId=previous;config.put(Config::Ident::DIR_VIEW,previous);
          view=View::ERROR;drawError("Layout could not be saved","Check the card before trying again.");return;
        }
      }
    }
    showShelf();return;
  }
  if(shelfRevision!=booksDir.getRevision()) rebuildShelf();
  if(e.kind==EventMgr::EventKind::SWIPE_LEFT) {pageShelf(1);return;}
  if(e.kind==EventMgr::EventKind::SWIPE_RIGHT) {pageShelf(-1);return;}
  if(e.kind!=EventMgr::EventKind::TAP && e.kind!=EventMgr::EventKind::HOLD) return;
  const bool tap=e.kind==EventMgr::EventKind::TAP;
  if(tap && py>=933) {rememberShelf();tapMainNav(e,Tab::Library);return;}
  if(tap && py>=126 && py<200) {rememberShelf(); startSearch();return;}
  if(tap && py>=244 && py<377 && resumeIndex>=0) {
    rememberShelf();detailsBack=View::SHELF;
    openIndexedBook(resumeIndex,nullptr,resumeDigest);
    return;
  }
  if(tap && px>=654 && py>=382 && py<458) {
    rememberShelf();view=View::FILTER;
    LibraryShelf::draw(shelfOrder,shelfFirst,viewerId==MATRIX_VIEWER,resumeIndex,true);return;
  }
  if(shelfOrder.empty()) {
    if(tap && py>=484 && py<583) {
      if(px<375 && booksDir.isAvailable()) {
        EventMgr::Event target{EventMgr::EventKind::TAP,uint16_t(x(283)),uint16_t(y(977)),0};
        tapMainNav(target,Tab::Library);
      } else devicePages.open(booksDir.isAvailable()?DevicePages::View::Rebuild:DevicePages::View::Handling);
    }
    return;
  }
  if(tap && py>=856 && py<932) {if(px<170) pageShelf(-1); else if(px>=588) pageShelf(1);return;}
  int slot=LibraryShelf::bookAt(px,py,viewerId==MATRIX_VIEWER);
  if(slot>=0 && shelfFirst+slot<int(shelfOrder.size())) {
    if(auto b=booksDir.getBookData(shelfOrder[shelfFirst+slot])) {
      rememberShelf();detailsBack=View::SHELF;selectedFilename=b->filename;selectedDigest.clear();drawDetails();
    }
  }
}
void BooksDirController::drawError(const char *title,const char *detail) {
  using namespace ReaderShell;
  auto p=Page::Make(appFonts);p->start(Page::Format{});
  text(*p,title,28,139,700,16);text(*p,detail,28,265,700,11);
  button(*p,"Back to Library",28,890,702,83);p->paint();
}
bool BooksDirController::search() {
  resultRevision=booksDir.getRevision();
  if(!booksDir.find(query,matches,totalMatches)) {
    view=View::ERROR;drawError("Cannot read Library","Check the card, then return to Library.");return false;
  }
  if(!selectedFilename.empty()) {
    BooksDir::PartialRecord row;
    size_t chosen=matches.size();
    std::string matchedName;
    for(size_t i=0;i<matches.size();++i) {
      if(!booksDir.projection(matches[i],row)) continue;
      bool exactName=selectedFilename==row.filename;
      bool exactEdition=!selectedDigest.empty() && selectedDigest==row.edition;
      if(exactEdition && chosen==matches.size()) {chosen=i;matchedName=row.filename;}
      if(exactName && (selectedDigest.empty() || exactEdition)) {chosen=i;matchedName=row.filename;break;}
    }
    if(chosen<matches.size()) {resultPage=chosen/resultsPerPage;selectedFilename=std::move(matchedName);}
  }
  resultPage=std::min(resultPage,matches.empty()?size_t(0):(matches.size()-1)/resultsPerPage);
  return true;
}
void BooksDirController::previewSearch(Page &p,const std::string &draft) {
  using namespace ReaderShell;
  p.clearRegion(Dim(x(704),y(573)-y(229)),Pos(x(27),y(229)));
  BooksDir::Matches draftHits;size_t count=0;
  if(!draft.empty()) {
    if(!booksDir.find(draft,draftHits,count))
      text(p,"Cannot read Library",29,272,690,10);
    else {
      text(p,std::to_string(count)+(count==1?" result":" results"),29,269,690,10);
      BooksDir::PartialRecord row;
      for(size_t i=0;i<draftHits.size() && i<2;++i)
        if(booksDir.projection(draftHits[i],row)) resultRow(p,row,resultsTop+int(i)*resultPitch);
    }
  }
}
void BooksDirController::drawResults() {
  using namespace ReaderShell;
  if(resultRevision!=booksDir.getRevision() && !search()) return;
  view=View::RESULTS;
  auto p=Page::Make(appFonts);p->start(Page::Format{});searchHeader(*p,"Search");
  box(*p,28,146,702,78);text(*p,query,48,195,530,12);
  button(*p,"Clear",580,146,150,78);
  text(*p,std::to_string(totalMatches)+(totalMatches==1?" result":" results")+
            (totalMatches>matches.size()?" · first "+std::to_string(matches.size())+" shown":""),28,270,702,10);
  size_t first=resultPage*resultsPerPage;
  BooksDir::PartialRecord row;
  for(size_t i=first;i<matches.size() && i<first+resultsPerPage;++i) {
    if(!booksDir.projection(matches[i],row)) {view=View::ERROR;drawError("Cannot read search results","Check the card, then return to Library.");return;}
    int top=resultsTop+(i-first)*resultPitch;
    resultRow(*p,row,top);
    if(selectedFilename==row.filename && selectedDigest==row.edition) rule(*p,29,top+6,3,78);
  }
  if(matches.empty()) {
    text(*p,"No books found",28,379,702,15);
    text(*p,"Try part of a title or author’s name.",28,452,702,10);
  }
  if(resultPage) button(*p,"Previous",28,918,205,74);
  if(first+resultsPerPage<matches.size()) button(*p,"Next",525,918,205,74);
  if(matches.size()>resultsPerPage) center(*p,std::to_string(resultPage+1)+" / "+std::to_string((matches.size()+resultsPerPage-1)/resultsPerPage),379,966,10);
  p->paint();
}
void BooksDirController::drawDetails() {
  using namespace ReaderShell;
  int idx=booksDir.findByFilename(selectedFilename.c_str());
  auto record=idx>=0?booksDir.getBookData(idx):nullptr;
  auto state=BookController::shelfState(std::string(ReaderPaths::books())+"/"+selectedFilename);
  if(!record || !state.readable || state.digest!=record->edition || (!selectedDigest.empty() && selectedDigest!=state.digest)) {
    view=View::MISSING;drawError("Book no longer on card","Return to the shelf or reimport the matching edition.");return;
  }
  selectedDigest=state.digest;view=View::DETAILS;
  auto data=LocalEdition::describe((std::string(ReaderPaths::books())+"/"+selectedFilename).c_str());
  auto p=Page::Make(appFonts);p->start(Page::Format{});searchHeader(*p,"Book details");
  LibraryShelf::cover(*p,*record,29,157,168,195);
  Page::Format title{.fontSize=15,.screenLeft=uint16_t(x(217)),.screenRight=uint16_t(x(28)),.screenTop=uint16_t(y(149)),.screenBottom=uint16_t(y(755))};
  p->setLimits(title);p->newParagraph(title);p->addText(data.title.empty()?(record->title[0]?record->title:record->filename):data.title.c_str(),title);p->endParagraph(title);
  text(*p,data.authors.empty()?(record->author[0]?record->author:"Author unknown"):data.authors,220,300,505,10);
  std::vector<std::string> lines;
  if(!data.publisher.empty() || !data.date.empty()) lines.push_back(data.publisher+(data.publisher.empty()||data.date.empty()?"":" · ")+data.date);
  if(!data.edition.empty()) lines.push_back(data.edition);
  if(!data.series.empty()) lines.push_back("Series · "+data.series);
  lines.push_back("EPUB · "+std::to_string(record->fileSize)+" bytes");
  const auto source=Opds::provenance(ReaderPaths::root(),selectedFilename,selectedDigest);
  const char *sourceLabel="Local SD card";
  if(source==Opds::Provenance::Browser) sourceLabel="Paired upload";
  if(source==Opds::Provenance::Catalog) sourceLabel="Private catalog";
  lines.emplace_back(std::string("Source · ")+sourceLabel);
  lines.push_back("File · "+selectedFilename);
  box(*p,28,393,702,70+int(lines.size())*47);
  text(*p,"Edition",49,437,658,12);
  for(size_t i=0;i<lines.size();++i) text(*p,lines[i],49,483+i*47,658,10);
  detailsActionY=479+int(lines.size())*47;
  if(state.finished) {
    text(*p,"Finished",28,detailsActionY+30,702,11);
    detailsActionY+=55;
  }
  button(*p,state.recent && !state.finished?"Continue":"Read book",28,detailsActionY,201,78,true);
  if(record->description[0] && detailsActionY<794) {
    Page::Format body{.fontSize=10,.screenLeft=uint16_t(x(28)),.screenRight=uint16_t(x(28)),.screenTop=uint16_t(y(detailsActionY+103)),.screenBottom=uint16_t(y(32))};
    p->setLimits(body);p->newParagraph(body);p->addText(record->description,body);p->endParagraph(body);
  }
  p->paint();
}
void BooksDirController::searchInput(const EventMgr::Event &e) {
  using namespace ReaderShell;
  bool tap=e.kind==EventMgr::EventKind::TAP;int px=designX(e.x),py=designY(e.y);
  if(view==View::KEYBOARD) {
    auto result=keyboard.inputEvent(e);
    if(result==KeyboardViewer::Result::EDITING) {
      if(keyboard.clearedSearch()) {query.clear();selectedFilename.clear();showShelf();}
      return;
    }
    if(result==KeyboardViewer::Result::CANCELLED) {
      if(keyboardBack==View::RESULTS) drawResults();else showShelf();return;
    }
    query=keyboard.text();keyboard.clear();selectedFilename.clear();selectedDigest.clear();resultPage=0;
    if(query.empty()) {showShelf();return;}
    if(search()) drawResults();
    return;
  }
  if(view==View::ERROR || view==View::MISSING) {
    if(tap) {shelfDirty=true;if(view==View::MISSING && detailsBack==View::RESULTS) {resultRevision=0;drawResults();} else showShelf();}
    return;
  }
  if(view==View::DETAILS) {
    if(tap && px<160 && py<117) {if(detailsBack==View::SHELF) showShelf();else drawResults();}
    else if(tap && px>=27 && px<233 && py>=detailsActionY-5 && py<detailsActionY+84) {
      view=detailsBack;
      openIndexedBook(booksDir.findByFilename(selectedFilename.c_str()),nullptr,selectedDigest);
    }
    return;
  }
  if(view!=View::RESULTS) return;
  if(tap && px<160 && py<117) {showShelf();return;}
  if(tap && py>=141 && py<229) {
    if(px>=575) {query.clear();selectedFilename.clear();showShelf();} else startSearch();
    return;
  }
  if(e.kind==EventMgr::EventKind::SWIPE_RIGHT || (tap && py>=913 && px<238)) {
    if(resultPage) {--resultPage;drawResults();}return;
  }
  if(e.kind==EventMgr::EventKind::SWIPE_LEFT || (tap && py>=913 && px>518)) {
    if((resultPage+1)*resultsPerPage<matches.size()) {++resultPage;drawResults();}return;
  }
  if(tap && py>=resultsTop && py<resultsTop+resultsPerPage*resultPitch) {
    size_t idx=resultPage*resultsPerPage+(py-resultsTop)/resultPitch;BooksDir::PartialRecord row;
    if(idx<matches.size() && booksDir.projection(matches[idx],row)) {
      detailsBack=View::RESULTS;selectedFilename=row.filename;selectedDigest.clear();drawDetails();
    }
  }
}
#endif
