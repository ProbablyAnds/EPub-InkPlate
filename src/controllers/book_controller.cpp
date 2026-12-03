// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#define __BOOK_CONTROLLER__ 1
#include "controllers/book_controller.hpp"

#include "controllers/app_controller.hpp"
#include "controllers/book_param_controller.hpp"
#include "controllers/books_dir_controller.hpp"
#include "models/epub.hpp"
#include "viewers/book_viewer.hpp"
#include "viewers/msg_viewer.hpp"
#include "viewers/page.hpp"
#include "models/edition_digest.hpp"
#include "models/nvs_mgr.hpp"
#include "reader_paths.hpp"
#include <algorithm>
#include <cstring>
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "controllers/reader_overlay.hpp"
#include "viewers/reader_shell.hpp"
#endif
#include <sys/stat.h>

#if EPUB_INKPLATE_BUILD
  #include "book_controller.hpp"
  #include "nvs.h"
#endif

namespace {
std::string basenameOf(std::string_view path) {
  return std::string(path.substr(path.find_last_of('/') + 1));
}
std::string familyName(int index) {
  FontsDB *db = nullptr;
  config.get(Config::Ident::FONTS_DB, &db);
  if (!db || index < 0 || index >= db->getStandardFontCount()) return {};
  return db->getStandardFontName(index).c_str();
}
void putGlobal(const ReadingStyle &s, HimemString family) {
  config.put(Config::Ident::DEFAULT_FONT, s.font);
  config.put(Config::Ident::READING_FONT_FAMILY, family);
  config.put(Config::Ident::FONT_SIZE, s.fontSize);
  config.put(Config::Ident::LINE_HEIGHT, s.lineHeight);
  config.put(Config::Ident::MARGIN, s.margin);
  config.put(Config::Ident::SHOW_PICTURES, s.showPictures);
  config.put(Config::Ident::USE_FONTS_IN_BOOKS, s.useFontsInBook);
}
ReadingStyle legacyOverrides(const HimemString &name) {
  auto path = name.substr(0,name.find_last_of('.')) + ".pars";
  ReadingStyle s;
  // Open older sidecars read-only; invalid or unrecognized versions remain available for rollback.
  BookParams old(path, false);
  if (!old.read(true)) return s;
  int8_t version{};
  old.get(BookParams::Ident::VERSION,&version);
  if (version != BOOK_PARAMS_VERSION) return s;
  old.get(BookParams::Ident::SHOW_PICTURES, &s.showPictures);
  old.get(BookParams::Ident::FONT_SIZE, &s.fontSize);
  old.get(BookParams::Ident::LINE_HEIGHT, &s.lineHeight);
  old.get(BookParams::Ident::USE_FONTS_IN_BOOK, &s.useFontsInBook);
  old.get(BookParams::Ident::FONT, &s.font);
  return EditionState::validStyle(s,true) ? s : ReadingStyle{};
}
bool uniqueLegacyAlias(const std::string &name) {
  const int16_t index = booksDir.findByFilename(name.c_str());
  uint32_t id{};
  if (index < 0 || !booksDir.getBookId(index,id)) return false;
  std::string basename,edition;
  return booksDir.legacyAlias(id,basename,edition) && basename == name;
}
bool oldPictureSetting(const HimemString &epubPath,bool fallback) {
  const HimemString cache = epubPath.substr(0,epubPath.find_last_of('.'))+".locs";
  FILE *file = std::fopen(cache.c_str(),"rb");
  if (!file) return fallback;
  // Version 4 saved the packed display parameters immediately after its version byte.
  uint8_t prefix[5]{};
  const bool known = std::fread(prefix,1,sizeof(prefix),file)==sizeof(prefix) && prefix[0]==4 && prefix[4]<=1;
  return std::fclose(file)==0 && known ? prefix[4]!=0 : fallback;
}
} // namespace

void BookController::migrateLegacyShelf() {
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
  if (ReaderPaths::fixtureProfile) return;
  const auto older = nvsMgr.legacyRecentBooks();
  for (size_t i=0; i<older.size(); ++i) {
    const auto &[id,position] = older[i];
    std::string name,edition;
    if (!booksDir.legacyAlias(id,name,edition) || EditionState::lookup(ReaderPaths::root(),edition) ||
        !EditionState::trustedLegacy(ReaderPaths::root(),name,edition)) continue;
    HimemString path(ReaderPaths::books());
    path += '/'; path += name.c_str();
    if (Opds::fileDigest(path.c_str()) != edition) continue;
    EditionState::Record recovered;
    recovered.basename = name;
    recovered.recent = EditionState::legacyRecentSlots-i;
    recovered.anchor = {position.itemrefIndex,position.offset};
    recovered.overrides = legacyOverrides(path);
    recovered.fontFamily = familyName(recovered.overrides.font);
    auto book = EPub::Make();
    if (!book) continue;
    book->bindEdition(edition,recovered.overrides,recovered.fontFamily);
    if (!book->open(path) || position.itemrefIndex >= book->getItemCount() ||
        !HTMLInterpreter::translateLegacy(book,recovered.anchor,oldPictureSetting(path,book->getBookFormatParams()->showPictures))) continue;
    if (!EditionState::save(ReaderPaths::root(),edition,recovered)) LOG_W("Could not migrate a verified historical reading position");
  }
#endif
}

BookController::ShelfState BookController::shelfState(std::string_view absolutePath) {
  ShelfState state;
  state.digest = Opds::fileDigest(std::string(absolutePath));
  state.readable = EditionState::validDigest(state.digest);
  if (state.readable) {
    auto saved = EditionState::lookup(ReaderPaths::root(),state.digest);
    if (saved) { state.recent = saved->recent; state.finished = saved->finished; }
  }
  return state;
}

bool BookController::isBookOpen(std::string_view basename) const {
  return epub && !epub->filenameIsEmpty() && basenameOf(epub->getCurrentFilename().c_str()) == basename;
}
bool BookController::persist(EditionState::Record candidate) {
  if (!EditionState::save(ReaderPaths::root(), digest, candidate)) return false;
  record = std::move(candidate);
  return true;
}
void BookController::showFailure(const char *reason) {
  showingError = true;
  MsgViewer::show(MsgViewer::MsgType::ALERT, true, false, "Reading position", "%s", reason);
  finishedWork();
}
void BookController::finishedWork() {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  foregroundWork.reset();
#endif
}
bool BookController::prepare(PageId anchor, PageId &mapped) {
  if (!bookViewer || !epub || anchor.itemrefIndex < 0 || anchor.itemrefIndex >= epub->getItemCount() ||
      anchor.offset < 0) return false;
  if (pageLocs.locateReady(anchor,mapped) != PageLocs::Availability::Ready) return false;
  const auto *info = pageLocs.getPageInfo(mapped);
  return info && info->size >= 0 && bookViewer->preparePage(mapped,epub);
}
void BookController::enter() {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  readerOverlay.reset();
#endif
  showingError = false;
  if (!epub) return;
  bookViewer = BookViewer::Make(epub->getFonts(),epub->getLanguage());
  if (!bookViewer) { showFailure("Cannot prepare this book. Your saved passage is kept."); return; }
  const auto priority = sourceAnchor.itemrefIndex < epub->getItemCount() ? sourceAnchor.itemrefIndex : int16_t(0);
  pageLocs.checkForFormatChanges(epub,priority);
  presentOpen();
}
void BookController::openingFailed(bool displayFailed) {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  if (displayFailed || (opening && record.revision && !sourceAnchor.firstPage())) {
    recovery=displayFailed ? Recovery::RetryDisplay : Recovery::StartOver;
    showingError=true;
    auto p=Page::Make(appFonts);
    if (p) {
      p->start(Page::Format{});
      ReaderShell::text(*p,displayFailed ? "Page could not be displayed" : "Saved passage unavailable",28,139,700,16);
      ReaderShell::text(*p,"Your saved place is unchanged.",28,265,700,11);
      if (!displayFailed) ReaderShell::text(*p,"Read from start saves a new place.",28,309,700,11);
      ReaderShell::button(*p,"Back to Library",28,886,338,86);
      ReaderShell::button(*p,displayFailed ? "Retry" : "Read from start",392,886,338,86,true);
      p->paint();
      finishedWork();
      return;
    }
    recovery=Recovery::None;
  }
#else
  (void)displayFailed;
#endif
  showFailure("This passage could not be prepared. Tap to return.");
}
void BookController::presentOpen(bool allowWait) {
  PageId mapped;
  int16_t wanted=sourceAnchor.itemrefIndex;
  auto availability=pageLocs.locateForOpen(sourceAnchor,mapped,wanted);
  if (availability==PageLocs::Availability::Missing && opening && !record.revision && !sourceAnchor.firstPage()) {
    sourceAnchor = {0,0};
    availability=pageLocs.locateForOpen(sourceAnchor,mapped,wanted);
  }
  if (availability==PageLocs::Availability::Waiting && allowWait) {awaitPage(Pending::Opening,sourceAnchor,0,wanted);return;}
  if (availability!=PageLocs::Availability::Ready || !bookViewer->preparePage(mapped,epub)) {openingFailed();return;}
  if (!bookViewer->displayPage(mapped)) {openingFailed(true);return;}
  currentPageId = mapped;
  auto next = record;
  next.anchor = {sourceAnchor.itemrefIndex,sourceAnchor.offset};
  bool saved = true;
  const bool opened = opening;
  if (opened) {
    saved = EditionState::nextRecent(ReaderPaths::root(),next.recent) && persist(std::move(next));
    opening = false;
  } else if (!(next.anchor == record.anchor)) {
    saved = persist(std::move(next));
  }
#if INKPLATE_6PLUS || TOUCH_TRIAL
  if (saved && opened) booksDirController.readingStarted();
#endif
  if (!saved) showFailure("The card could not save this position. Check available storage and try again.");
  finishedWork();
}

void BookController::leave(bool sleeping) {
  finishedWork();
  pending = Pending::None;
  if (styleEdit) {
    if (styleEdit->scope == ReadingScope::All)
      putGlobal(styleEdit->previousDefaults,HimemString(styleEdit->previousFamily.c_str()));
    styleEdit.reset();
    warmLayoutChanged = true;
  }
#if INKPLATE_6PLUS || TOUCH_TRIAL
  readerOverlay.reset();
#endif
  if (bookViewer && !opening && record.revision) booksDirController.saveLastBook(sourceAnchor, sleeping);
  bookViewer.reset();
  if (sleeping) { pageLocs.stopControlTask(); epub.reset(); }
}

bool BookController::openBook(const HimemString &title, const HimemString &path, const PageId &legacy) {
  if (openEdition(title,path,legacy,{}) == OpenResult::Opened) return true;
  MsgViewer::show(MsgViewer::MsgType::ALERT,true,true,"Cannot open book","Check the EPUB and the microSD card.");
  return false;
}
BookController::OpenResult BookController::openEdition(const HimemString &title,const HimemString &path,
                                                     const PageId &legacy,std::string_view expectedEdition) {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  ReaderBusy::Scope busy(ReaderBusy::Action::Opening);
#endif
  const std::string bytes = Opds::fileDigest(path.c_str());
  if (!EditionState::validDigest(bytes) || (!expectedEdition.empty() && bytes != expectedEdition)) {
    if (!expectedEdition.empty()) return OpenResult::MissingEdition;
    return OpenResult::Unreadable;
  }
  const std::string basename = basenameOf(path.c_str());
  auto saved = EditionState::lookup(ReaderPaths::root(),bytes);
  EditionState::Record next = saved.value_or(EditionState::Record{});
  next.basename = basename;
  bool migrate = !saved && EditionState::trustedLegacy(ReaderPaths::root(),basename,bytes);
  if (migrate) {
    next.overrides = legacyOverrides(path);
    next.fontFamily = familyName(next.overrides.font);
    if (uniqueLegacyAlias(basename)) {
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
      uint32_t oldId{};
      NVSMgr::NVSData original{};
      if (booksDir.getBookId(booksDir.findByFilename(basename.c_str()),oldId) &&
          nvsMgr.getLegacyLocation(oldId,original)) next.anchor = {original.itemrefIndex,original.offset};
#else
      if (legacy.itemrefIndex >= 0 && legacy.offset >= 0) next.anchor = {legacy.itemrefIndex,legacy.offset};
#endif
    }
  }

  bool reuse = !warmLayoutChanged && epub && epub->getCurrentFilename() == path && bytes == digest &&
               openedShelfRevision == booksDir.getRevision() && openedResolution == screen.getPixelResolution();
  if (reuse) {
    auto old = *epub->getBookFormatParams();
    epub->bindEdition(bytes,next.overrides,next.fontFamily);
    epub->retrieveBookFormatParams();
    reuse = !std::memcmp(&old,epub->getBookFormatParams(),sizeof(old));
  }
  if (!reuse) {
#if !(INKPLATE_6PLUS || TOUCH_TRIAL)
    MsgViewer::show(MsgViewer::MsgType::BOOK,false,false,"Loading a book","Opening %s.",title.c_str());
#else
    (void)title;
#endif
    pageLocs.stopControlTask();
    if (pageLocs.isRunning()) return OpenResult::Unreadable;
    bookParamController.becomeOwnerOfBook(nullptr);
    epub.reset();
    epub = EPub::Make();
    if (epub) epub->bindEdition(bytes,next.overrides,next.fontFamily);
    if (!epub || !epub->open(path) || epub->getItemCount() < 1) {
      epub.reset();
      return OpenResult::Unreadable;
    }
    if (next.anchor.spine >= epub->getItemCount() && !saved) next.anchor = {};
    if (migrate && next.anchor.offset > 0 && !HTMLInterpreter::translateLegacy(epub,next.anchor,oldPictureSetting(path,epub->getBookFormatParams()->showPictures))) {
      next.anchor = {};
    }
    warmLayoutChanged = false;
    openedShelfRevision = booksDir.getRevision();
    openedResolution = screen.getPixelResolution();
    const auto priority = next.anchor.spine < epub->getItemCount() ? next.anchor.spine : int16_t(0);
    pageLocs.startNewDocument(epub,priority);
  }
  pending = Pending::None;
  digest = bytes;
  openedFilename = path.c_str();
  record = std::move(next);
  sourceAnchor = {record.anchor.spine,record.anchor.offset};
  opening = true;
  recovery=Recovery::None;
  showingError=false;
#if INKPLATE_6PLUS || TOUCH_TRIAL
  if (!foregroundWork) foregroundWork.emplace(ReaderBusy::Action::Opening);
#endif
  return OpenResult::Opened;
}

void BookController::redrawCurrent(bool partial) {
  if (!bookViewer || !epub) return;
  if (bookViewer->repaint(currentPageId,partial)) return;
  if (bookViewer->preparePage(currentPageId,epub)) bookViewer->displayPage(currentPageId,partial);
}
bool BookController::loadContents() {
  if (!epub || !pageLocs.isComputationCompleted()) return false;
  if (epub->toc && epub->toc->isReady()) return true;
  epub->toc = TOC::Make();
  return epub->toc && epub->toc->load(epub) && epub->toc->isReady();
}
bool BookController::checkpoint() {
  if (styleEdit) return false;
  if (!epub || !bookViewer || opening) return true;
  EditionState::Anchor current{sourceAnchor.itemrefIndex,sourceAnchor.offset};
  auto onCard = EditionState::lookup(ReaderPaths::root(),digest);
  if (onCard && onCard->revision == record.revision && onCard->anchor == current) return true;
  if (!onCard && record.revision) return false; // Removed, replaced, or damaged card.
  auto next = record;
  next.anchor = current;
  return persist(std::move(next));
}
bool BookController::paintSleep(bool cover) {
  if (!epub) return false;
  auto viewer = BookViewer::Make(epub->getFonts(),epub->getLanguage());
  if (!viewer) return false;
  if (cover) return viewer->paintCover(epub);
  if (!viewer->preparePage(currentPageId,epub)) return false;
  return viewer->displayPage(currentPageId);
}
bool BookController::goTo(PageId anchor) {
  auto result = moveTo(anchor);
  return result == MoveResult::Displayed || result == MoveResult::Waiting;
}
BookController::MoveResult BookController::moveTo(PageId anchor) {
  PageId mapped;
  if (pageLocs.locateReady(anchor,mapped) == PageLocs::Availability::Waiting) {
    awaitPage(Pending::Move,anchor,0,anchor.itemrefIndex);
    return MoveResult::Waiting;
  }
  if (!prepare(anchor,mapped)) return MoveResult::Unavailable;
  if (!bookViewer->displayPage(mapped)) {
    showFailure("The screen could not display that page. Tap to return to your saved passage.");
    return MoveResult::DisplayFailed;
  }
  if (!(anchor == sourceAnchor) || !record.revision) {
    auto next = record;
    next.anchor = {anchor.itemrefIndex,anchor.offset};
    if (!persist(std::move(next))) {
      showFailure("The card could not save this passage. Your previous saved position is retained.");
      return MoveResult::SaveFailed;
    }
  }
  currentPageId = mapped;
  sourceAnchor = anchor;
  return MoveResult::Displayed;
}
int BookController::pageNumber() {
  int number = pageLocs.getPageNbr(currentPageId);
  return number < 0 ? -1 : number + 1;
}
int BookController::pageCount() {
  return pageLocs.isComputationCompleted() ? pageLocs.getPageCountOrPercent() : -1;
}
bool BookController::goToPage(int oneBased) {
  PageId target;
  return pageLocs.atOrdinal(oneBased,target) && goTo(target);
}
bool BookController::turnWithControls(int steps) {
  if (!bookViewer || showingError || pendingPreparation()) return false;
  turn(steps);
  return !showingError && !pendingPreparation();
}
void BookController::turn(int steps) {
  PageId target;
  int16_t wanted = currentPageId.itemrefIndex;
  auto result = pageLocs.turnReady(currentPageId,steps,target,wanted);
  if (result == PageLocs::Availability::Waiting) { awaitPage(Pending::Turn,currentPageId,steps,wanted); return; }
  if (result == PageLocs::Availability::Missing) { showFailure("This passage is unavailable."); return; }
  if (!(target == currentPageId) && !goTo(target) && !showingError) showFailure("This passage could not be prepared.");
}

void BookController::awaitPage(Pending kind, PageId anchor, int steps, int16_t spine) {
  if (pending != Pending::None) return;
  pending = kind;
  pendingAnchor = anchor;
  pendingSteps = steps;
  pendingSince = std::chrono::steady_clock::now();
  pageLocs.prioritize(spine);
#if INKPLATE_6PLUS || TOUCH_TRIAL
  if (!foregroundWork) foregroundWork.emplace(kind==Pending::Opening ? ReaderBusy::Action::Opening : ReaderBusy::Action::Layout);
#else
  MsgViewer::show(MsgViewer::MsgType::BOOK,false,false,"Preparing passage","Tap to cancel.");
#endif
}
void BookController::pollPreparation() {
  if (pending == Pending::None || !epub || !bookViewer) return;
  PageId mapped;
  int16_t wanted = pendingAnchor.itemrefIndex;
  auto ready = pending==Pending::Opening ? pageLocs.locateForOpen(pendingAnchor,mapped,wanted) :
               pending==Pending::Turn ? pageLocs.turnReady(pendingAnchor,pendingSteps,mapped,wanted) :
                                        pageLocs.locateReady(pendingAnchor,mapped);
  const bool timedOut=ready==PageLocs::Availability::Waiting &&
                      std::chrono::steady_clock::now()-pendingSince>=std::chrono::seconds(60);
  if (ready == PageLocs::Availability::Waiting) {
    if (!timedOut) return;
    ready = PageLocs::Availability::Missing;
  }
  const auto action = pending;
  pending = Pending::None;
  if (action == Pending::Opening) { presentOpen(!timedOut); return; }
  if (action == Pending::Reflow) {
    if (ready != PageLocs::Availability::Ready || !finishStyle()) {
      rollbackStyle();
      showFailure("The reading style could not be applied. Your previous settings and passage are retained.");
    }
    if (!pendingPreparation()) finishedWork();
    return;
  }
  if (ready != PageLocs::Availability::Ready) { showFailure("This passage could not be prepared."); return; }
  if (action == Pending::Turn && mapped == currentPageId) {
    redrawCurrent();
  } else if (!goTo(action == Pending::Move ? pendingAnchor : mapped) && !showingError) {
    showFailure("This passage could not be prepared.");
  }
  if (!pendingPreparation()) finishedWork();
}
std::vector<PageId> BookController::bookmarks() const {
  std::vector<PageId> result;
  result.reserve(record.bookmarks.size());
  for (auto a : record.bookmarks) result.emplace_back(a.spine,a.offset);
  return result;
}
bool BookController::addBookmark() {
  if (!bookViewer) return false;
  auto next = record;
  EditionState::Anchor a{sourceAnchor.itemrefIndex,sourceAnchor.offset};
  if (std::find(next.bookmarks.begin(),next.bookmarks.end(),a) != next.bookmarks.end()) return true;
  if (next.bookmarks.size() >= EditionState::maxBookmarks) return false;
  next.bookmarks.push_back(a);
  return persist(std::move(next));
}
bool BookController::removeBookmark(PageId anchor) {
  auto next = record;
  auto it = std::find(next.bookmarks.begin(),next.bookmarks.end(),EditionState::Anchor{anchor.itemrefIndex,anchor.offset});
  if (it == next.bookmarks.end()) return false;
  next.bookmarks.erase(it);
  return persist(std::move(next));
}
bool BookController::markFinished() {
  if (pageCount() < 1 || pageNumber() != pageCount()) return false;
  if (record.finished) return true;
  auto next = record;
  next.finished = true;
  return persist(std::move(next));
}
ReadingStyle BookController::defaultReadingStyle() {
  ReadingStyle s;
  config.get(Config::Ident::DEFAULT_FONT,&s.font);
  config.get(Config::Ident::FONT_SIZE,&s.fontSize);
  config.get(Config::Ident::LINE_HEIGHT,&s.lineHeight);
  config.get(Config::Ident::MARGIN,&s.margin);
  config.get(Config::Ident::SHOW_PICTURES,&s.showPictures);
  config.get(Config::Ident::USE_FONTS_IN_BOOKS,&s.useFontsInBook);
  s.font = EPub::resolvedDefaultFont(s.font);
  return s;
}
ReadingStyle BookController::readingStyle() const {
  if (!epub) return defaultReadingStyle();
  auto &s = *epub->getBookFormatParams();
  return {s.font,s.fontSize,s.lineHeight,s.margin,s.showPictures,s.useFontsInBook};
}
bool BookController::commitStyle() {
  if (!styleEdit) return true;
  if (styleEdit->scope == ReadingScope::All) {
    if (!config.save()) return false;
  } else {
    auto next = record;
    next.overrides = styleEdit->overrides;
    next.fontFamily = styleEdit->family;
    if (!persist(std::move(next))) return false;
  }
  styleEdit.reset();
  return true;
}

void BookController::rollbackStyle() {
  if (!styleEdit) return;
  if (styleEdit->scope == ReadingScope::All)
    putGlobal(styleEdit->previousDefaults,HimemString(styleEdit->previousFamily.c_str()));
  styleEdit.reset();
  pending = Pending::None;
  if (!openedFilename.empty()) prepareStyle(record.overrides,record.fontFamily);
}

bool BookController::finishStyle() {
  PageId mapped;
  if (!prepare(sourceAnchor,mapped)) { LOG_W("Unable to render the requested reading style"); return false; }
  if (!bookViewer->displayPage(mapped)) return false;
  if (!commitStyle()) { LOG_W("Unable to save the requested reading style"); return false; }
  currentPageId = mapped;
  return true;
}

bool BookController::prepareStyle(const ReadingStyle &overrides,const std::string &family) {
  const HimemString path(openedFilename.c_str());
  if (path.empty()) return false;
  pageLocs.stopControlTask();
  if (pageLocs.isRunning()) return false;
  // Publisher CSS, glyphs and embedded fonts must be rebuilt from original bytes.
  bookViewer.reset();
  epub.reset();
  epub = EPub::Make();
  if (!epub) return false;
  epub->bindEdition(digest,overrides,family);
  if (!epub->open(path)) return false;
  bookViewer = BookViewer::Make(epub->getFonts(),epub->getLanguage());
  if (!bookViewer) return false;
  pageLocs.startNewDocument(epub,sourceAnchor.itemrefIndex);
  PageId target;
  if (pageLocs.locateReady(sourceAnchor,target) == PageLocs::Availability::Waiting) {
    awaitPage(Pending::Reflow,sourceAnchor,0,sourceAnchor.itemrefIndex);
    return true;
  }
  return finishStyle();
}

bool BookController::applyReadingStyle(const ReadingStyle &s, ReadingScope scope) {
  if (styleEdit || pendingPreparation()) { LOG_W("A reading style or navigation request is already pending"); return false; }
  if (scope != ReadingScope::Defaults && (!EditionState::validStyle(s,false) || familyName(s.font).empty())) return false;
  if (scope != ReadingScope::All && (!epub || !bookViewer)) return false;
#if INKPLATE_6PLUS || TOUCH_TRIAL
  ReaderBusy::Scope busy(ReaderBusy::Action::Layout);
#endif
  const auto prior = readingStyle();
  HimemString previousFamily;
  config.get(Config::Ident::READING_FONT_FAMILY,previousFamily);
  styleEdit = StyleEdit{scope,defaultReadingStyle(),record.overrides,previousFamily.c_str(),record.fontFamily};
  if (scope == ReadingScope::All) {
    putGlobal(s,HimemString(familyName(s.font).c_str()));
  } else if (scope == ReadingScope::Defaults) {
    styleEdit->overrides = {};
    styleEdit->family.clear();
  } else {
    auto &out = styleEdit->overrides;
    if (s.font != prior.font) { out.font = s.font; styleEdit->family = familyName(s.font); }
    if (s.fontSize != prior.fontSize) out.fontSize = s.fontSize;
    if (s.lineHeight != prior.lineHeight) out.lineHeight = s.lineHeight;
    if (s.margin != prior.margin) out.margin = s.margin;
    if (s.showPictures != prior.showPictures) out.showPictures = s.showPictures;
    if (s.useFontsInBook != prior.useFontsInBook) out.useFontsInBook = s.useFontsInBook;
  }
  if (!epub || !bookViewer) {
    if (commitStyle()) { warmLayoutChanged = true; return true; }
    if (styleEdit->scope == ReadingScope::All)
      putGlobal(styleEdit->previousDefaults,HimemString(styleEdit->previousFamily.c_str()));
    styleEdit.reset();
    return false;
  }
  epub->bindEdition(digest,styleEdit->overrides,styleEdit->family);
  epub->retrieveBookFormatParams();
  if (prior == readingStyle()) {
    if (commitStyle()) return true;
  } else if (prepareStyle(styleEdit->overrides,styleEdit->family)) {
    return true;
  }
  rollbackStyle();
  return false;
}
void BookController::inputEvent(const EventMgr::Event &event) {
  if (pending != Pending::None) {
    if (event.kind == EventMgr::EventKind::NONE) { pollPreparation(); return; }
#if !(INKPLATE_6PLUS || TOUCH_TRIAL)
    const auto action = pending;
    pending = Pending::None;
    if (action == Pending::Opening) appController.setController(AppController::Ctrl::DIR);
    else if (action == Pending::Reflow && styleEdit) rollbackStyle();
    else if (action == Pending::Reflow) appController.setController(AppController::Ctrl::DIR);
    else redrawCurrent();
#endif
    return;
  }
  if (showingError) {
#if INKPLATE_6PLUS || TOUCH_TRIAL
    if (recovery!=Recovery::None) {
      const int x=ReaderShell::designX(event.x),y=ReaderShell::designY(event.y);
      if(event.kind!=EventMgr::EventKind::TAP || y<886 || y>=972) return;
      if(x>=28 && x<366) {recovery=Recovery::None;appController.setController(AppController::Ctrl::DIR);}
      else if(x>=392 && x<730) {
        if (recovery==Recovery::StartOver) sourceAnchor={0,0};
        recovery=Recovery::None;showingError=false;
        if (!foregroundWork) foregroundWork.emplace(ReaderBusy::Action::Opening);
        presentOpen();
      }
      return;
    }
#endif
    if (event.kind != EventMgr::EventKind::NONE) {
      showingError = false;
      if (opening || !record.revision) appController.setController(AppController::Ctrl::DIR);
      else redrawCurrent();
    }
    return;
  }
#if INKPLATE_6PLUS || TOUCH_TRIAL
  if (readerOverlay.input(event)) return;
#endif
#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || TOUCH_TRIAL
  if (event.kind == EventMgr::EventKind::SWIPE_RIGHT) turn(-1);
  if (event.kind == EventMgr::EventKind::SWIPE_LEFT) turn(1);
  if (event.kind == EventMgr::EventKind::TAP) {
    int x = event.x * 4, width = Screen::getWidth();
    if (x < width) turn(-1);
    else if (x >= 3 * width) turn(1);
    else {
#if !(INKPLATE_6PLUS || TOUCH_TRIAL)
      bookParamController.becomeOwnerOfBook(std::move(epub));
      appController.setController(AppController::Ctrl::PARAM);
#endif
    }
  }
#else
  switch (event.kind) {
    #if EXTENDED_CASE
    constexpr int normalStep = 10, doubleStep = 1;
#else
    constexpr int normalStep = 1, doubleStep = 10;
#endif
    case EventMgr::EventKind::PREV: turn(-normalStep); break;
    case EventMgr::EventKind::DBL_PREV: turn(-doubleStep); break;
    case EventMgr::EventKind::NEXT: turn(normalStep); break;
    case EventMgr::EventKind::DBL_NEXT: turn(doubleStep); break;
    case EventMgr::EventKind::SELECT: turn(1); break;
    case EventMgr::EventKind::DBL_SELECT:
      bookParamController.becomeOwnerOfBook(std::move(epub));
      appController.setController(AppController::Ctrl::PARAM);
      break;
    default: break;
  }
#endif
}
