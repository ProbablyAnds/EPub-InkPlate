#include "config.hpp"
#define __EVENT_MGR__ 1
#include "controllers/event_mgr.hpp"
#include "controllers/book_controller.hpp"
#include "models/edition_digest.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

void exitApp() {}
bool EventMgr::setup() { return true; }
void EventMgr::loop() { std::abort(); }
void EventMgr::setOrientation(Screen::Orientation) {}
bool EventMgr::someEventWaiting() { return false; }

namespace fs = std::filesystem;
static void check(bool ok, const char *step) {
  if (!ok) { std::cerr << "FAIL " << step << std::endl; std::exit(1); }
  std::cout << "PASS " << step << std::endl;
}
static void ready() {
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(25);
  while ((!pageLocs.isComputationCompleted() || bookController.pendingPreparation()) &&
         std::chrono::steady_clock::now() < until) {
    bookController.pollPreparation();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
  check(pageLocs.isComputationCompleted() && !bookController.pendingPreparation(),"page map ready");
  pageLocs.stopControlTask();
}
static void open(const fs::path &path) {
  check(bookController.openBook("Reader fixture",path.c_str(),{0,0}),"open by verified EPUB bytes");
  bookController.enter();
  ready();
}
int main(int argc,char **argv) {
  fs::path root = MAIN_FOLDER, path = root / "books/model.epub";
  check(fs::exists(root / ".fixture-only"),"disposable volume");
  check(config.read() && appFonts.setup(),"installed real font assets");
  FontsDB *fonts = nullptr;
  config.get(Config::Ident::FONTS_DB,&fonts);
  check(fonts && fonts->resolveFamily(0,"roboto sans")==fonts->findFamily("ROBOTO SANS") &&
        fonts->resolveFamily(1,"")==1 && fonts->resolveFamily(-1,"missing family")==0,
        "installed family case, explicit legacy choice and usable missing-family fallback");
  screen.setup(Screen::PixelResolution::ONE_BIT,Screen::Orientation::LEFT);
  if (argc > 1 && std::string(argv[1]) == "legacy") {
    PageId expected;
    std::ifstream(root / "expected") >> expected.itemrefIndex >> expected.offset;
    auto legacy = EPub::Make();
    check(legacy && legacy->open(path.c_str()),"open original EPUB for v4 migration");
    check(legacy->getFileObfuscation("OPS/type.otf")==EPub::ObfuscationType::IDPF &&
          legacy->loadFont("OPS/type.otf","Embedded Crimson Pro",FaceStyle::NORMAL),
          "registered IDPF publisher font loads from the local edition");
    EditionState::Anchor hidden{expected.itemrefIndex,expected.offset+int32_t(std::strlen("Detailed alternate illustration")-1)};
    check(HTMLInterpreter::translateLegacy(legacy,hidden,false) && hidden.offset == expected.offset,
          "rr2 alternate-text locator migrates to the same XHTML fragment");
    EditionState::Anchor illustrated{expected.itemrefIndex,expected.offset};
    check(HTMLInterpreter::translateLegacy(legacy,illustrated,true) && illustrated.offset == expected.offset,
          "rr2 illustrated locator migrates to the same XHTML fragment");
    return 0;
  }
  if (argc > 1 && std::string(argv[1]) == "reopen") {
    open(path);
    PageId expected;
    std::ifstream(root / "expected") >> expected.itemrefIndex >> expected.offset;
    check(bookController.logicalAnchor() == expected && bookController.bookmarks() == std::vector<PageId>{expected},
          "fresh process restores exact passage and bookmark after interrupted foreground session");
    check(bookController.checkpoint(),"durable restored position");
    return 0;
  }
  open(path);
  check(bookController.pageCount() > 4 && bookController.pageNumber() == 1,"real reflowable text and page count");
  auto left = EventMgr::Event{EventMgr::EventKind::TAP,1,350,0};
  auto right = EventMgr::Event{EventMgr::EventKind::TAP,uint16_t(Screen::getWidth()-1),350,0};
  bookController.inputEvent(left);
  check(bookController.pageNumber() == 1 && !bookController.isFinished(),"bounded first page");
  bookController.inputEvent(right);
  check(bookController.pageNumber() == 2 && bookController.checkpoint(),"accepted touch turn immediately durable");
  check(bookController.loadContents(),"EPUB3 toc on a separate nav subdirectory");
  const auto &entries = bookController.activeBook()->toc->getEntries();
  check(entries.size() == 3 && entries[1].level == 1 && entries[1].pageId.offset > 0 &&
        PageId(entries[1].pageId) == PageId(entries[2].pageId),
        "nested, duplicate and URL-escaped navigation targets resolve within the EPUB");
  PageId anchor = entries[1].pageId;
  check(bookController.goTo(anchor) && bookController.addBookmark() && bookController.addBookmark() &&
        bookController.bookmarks().size() == 1,"jump and idempotent bookmark");
  auto defaults = bookController.defaultReadingStyle();
  auto changed = defaults;
  changed.fontSize = defaults.fontSize == 15 ? 10 : 15;
  changed.lineHeight = defaults.lineHeight == 2 ? 0 : 2;
  changed.showPictures = 1 - defaults.showPictures;
  changed.margin = defaults.margin == 2 ? 0 : 2;
  check(bookController.applyReadingStyle(changed,ReadingScope::Book),"apply per-book font, illustrations, spacing and margin");
  ready();
  check(bookController.logicalAnchor() == anchor && bookController.readingStyle() == changed &&
        bookController.defaultReadingStyle() == defaults,"same logical passage after reflow and global values unchanged");
  check(bookController.loadContents() && PageId(bookController.activeBook()->toc->getEntries()[1].pageId) == anchor,
        "same semantic XHTML fragment offset across image toggle");
  check(bookController.applyReadingStyle(defaults,ReadingScope::Defaults),"clear edition overrides");
  ready();
  check(bookController.logicalAnchor() == anchor && bookController.readingStyle() == defaults,
        "return to initial layout without passage drift");
  auto key = Opds::fileDigest(path.string());
  auto before = EditionState::lookup(root,key).value();
  auto victim = root / "reader_state" / (key + ((before.revision % 2) ? ".b" : ".a"));
  fs::path backup = victim.string()+".test";
  if (fs::exists(victim)) fs::rename(victim,backup);
  fs::create_directory(victim);
  // The inactive record cannot be opened for writing. A staged layout must roll back.
  bookController.applyReadingStyle(changed,ReadingScope::Book);
  ready();
  check(bookController.readingStyle() == defaults && bookController.logicalAnchor() == anchor &&
        EditionState::lookup(root,key)->overrides == before.overrides,"storage failure rolls active style back");
  fs::remove(victim);
  if (fs::exists(backup)) fs::rename(backup,victim);
  bookController.inputEvent({EventMgr::EventKind::TAP,1,350,0});
  auto global = defaults;
  global.font = defaults.font == 0 ? 1 : 0;
  global.fontSize = 8;
  check(bookController.applyReadingStyle(global,ReadingScope::All),"apply global family and size");
  ready();
  HimemString chosenFamily; config.get(Config::Ident::READING_FONT_FAMILY,chosenFamily);
  check(!chosenFamily.empty() && bookController.defaultReadingStyle() == global &&
        bookController.readingStyle() == global && bookController.logicalAnchor()==anchor,
        "inherited active book tracks global style by installed family name");
  check(bookController.applyReadingStyle(defaults,ReadingScope::All),"restore global fixture defaults");
  ready();
  check(bookController.paintSleep(true) && bookController.logicalAnchor()==anchor,
        "real EPUB3 cover sleep paint preserves passage");
  check(bookController.paintSleep(false) && bookController.logicalAnchor()==anchor,
        "current page sleep paint preserves passage");
  check(!bookController.goTo({-1,0}) && !bookController.goToPage(0) &&
        !bookController.goToPage(bookController.pageCount()+1) && bookController.logicalAnchor() == anchor,
        "invalid jumps preserve saved passage");
  check(bookController.goToPage(bookController.pageCount()),"jump to verified final page");
  bookController.inputEvent(right);
  check(bookController.pageNumber() == bookController.pageCount() && !bookController.isFinished(),
        "last page stays reachable without implicit completion");
  check(bookController.markFinished() && bookController.isFinished(),"explicit finish recorded");
  check(bookController.goTo(anchor) && bookController.checkpoint(),"return to bookmarked passage");
  auto state = bookController.shelfState(path.string());
  check(state.recent && state.finished && state.readable,"shelf metadata reads verified edition");
  fs::path alias = root / "books/alias.epub";
  fs::copy_file(path,alias);
  auto identical = bookController.shelfState(alias.string());
  check(identical.digest == state.digest && identical.recent == state.recent,"identical bytes under new filename");
  check(bookController.removeBookmark(anchor) && bookController.bookmarks().empty() && bookController.addBookmark(),
        "remove only selected bookmark and re-add");
  std::ofstream(root / "expected") << anchor.itemrefIndex << ' ' << anchor.offset;
  std::_Exit(0); // No controller leave(), sleep path or shutdown flush.
}
