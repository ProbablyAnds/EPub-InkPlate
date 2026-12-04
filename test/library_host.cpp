// tools/test_library_host.py supplies an isolated card and GTK display.
#include "config.hpp"
#define __EVENT_MGR__ 1
#include "controllers/event_mgr.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/book_controller.hpp"
#include "controllers/reader_overlay.hpp"
#include "controllers/reader_settings.hpp"
#include "viewers/reader_shell.hpp"
#include "models/library_search.hpp"
#include "models/shelf_context.hpp"
#include "models/edition_digest.hpp"
#include "viewers/html_interpreter.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>
#include <csignal>
#include <sys/resource.h>
#include <sys/statvfs.h>

namespace fs = std::filesystem;
using TickClock = std::chrono::steady_clock;
const fs::path card = MAIN_FOLDER, books = card / "books";
static bool useReferenceCardCapacity = false;
extern "C" int __real_statvfs(const char *, struct statvfs *);
extern "C" int __wrap_statvfs(const char *path, struct statvfs *volume) {
  const int result = __real_statvfs(path, volume);
  if (result == 0 && useReferenceCardCapacity && path == card && volume->f_frsize) {
    // A screenshot of this fixture should not report the host's changing free
    // space. The mount check, file enumeration and measured book sizes stay real.
    volume->f_blocks = (uint64_t{4} << 30) / volume->f_frsize;
    volume->f_bavail = volume->f_bfree = (uint64_t{3} << 30) / volume->f_frsize;
    useReferenceCardCapacity = false;
  }
  return result;
}
void exitApp() {}
// The Linux port lacks an input source for TOUCH_TRIAL. Send gestures directly
// to the normal application dispatcher, with the real model and renderer.
bool EventMgr::setup() { return true; }
void EventMgr::loop() { std::abort(); }
void EventMgr::setOrientation(Screen::Orientation) {}
bool EventMgr::someEventWaiting() { return false; }

static void check(bool ok, const char *step) {
  if (!ok) { std::cerr << "FAIL " << step << std::endl; std::exit(1); }
  std::cout << "PASS " << step << std::endl;
}
static void capture(const char *name) {
  const char *folder=std::getenv("RR_HOST_SCREENS");
  if (!folder) return;
  const auto file=fs::path(folder)/(std::string(name)+".png");
  auto pixbuf=gtk_image_get_pixbuf(screen.getPicture());
  check(pixbuf && gdk_pixbuf_save(pixbuf,file.c_str(),"png",nullptr,nullptr),name);
}
static int ink(int left,int top,int width,int height) {
  auto *image=gtk_image_get_pixbuf(screen.getPicture());
  const auto *pixels=gdk_pixbuf_read_pixels(image);
  const int stride=gdk_pixbuf_get_rowstride(image),channels=gdk_pixbuf_get_n_channels(image);
  int count=0;
  for(int y=top;y<top+height;++y)
    for(int x=left;x<left+width;++x)
      if(pixels[y*stride+x*channels]<128) ++count;
  return count;
}
static void equalLengthBook(const fs::path &source,const fs::path &target,size_t bytes) {
  std::ifstream in(source,std::ios::binary);
  std::string zip((std::istreambuf_iterator<char>(in)),{});
  size_t end=zip.rfind(std::string("PK\x05\x06",4));
  check(end!=zip.npos && bytes>=zip.size() && bytes-end-22<65536,"prepared equal-size ZIP fixture");
  unsigned comment=bytes-end-22;
  zip[end+20]=char(comment&255);zip[end+21]=char(comment>>8);
  zip.resize(bytes,' ');
  std::ofstream out(target,std::ios::binary|std::ios::trunc);out.write(zip.data(),zip.size());
}
static void refresh() {
  int16_t idx;
  check(booksDir.refresh(nullptr, idx), "refresh");
}
static std::string firstPageFilenames(const std::string &query) {
  BooksDir::Matches matches;
  size_t total=0;
  if(!booksDir.find(query,matches,total)) return {};
  std::string rows;
  for(size_t i=0;i<std::min<size_t>(6,matches.size());++i) {
    BooksDir::PartialRecord row;
    if(!booksDir.projection(matches[i],row)) return {};
    rows+=row.filename;
    rows+='\n';
  }
  return rows;
}
static void tap(int x, int y) {
  appController.inputEvent({EventMgr::EventKind::TAP, uint16_t(x), uint16_t(y), 0});
  appController.finishTransitions();
}
static void slide(EventMgr::EventKind kind,int x,int y) {
  appController.inputEvent({kind,uint16_t(ReaderShell::x(x)),uint16_t(ReaderShell::y(y)),0});
  appController.finishTransitions();
}
static void checkSlider(int left,int width,int y) {
  using Kind=EventMgr::EventKind;
  const auto before=ReaderShell::light();
  const auto writes=fs::last_write_time(card/"config.txt");
  const int target=before<32?48:12;
  const int x=left+(width*target+31)/63;
  uint32_t paints=screen.updateCount();
  slide(Kind::SLIDER_DOWN,x,y);
  for(int i=0;i<32;++i) slide(Kind::SLIDER_MOVE,x+(i%3)-1,y);
  check(ReaderShell::light()==target && screen.updateCount()==paints && fs::last_write_time(card/"config.txt")==writes,
        "a held noisy slider previews the lamp without repainting or saving");
  slide(Kind::SLIDER_UP,x,y);
  check(ReaderShell::light()==target && screen.updateCount()==paints+1 && fs::last_write_time(card/"config.txt")!=writes,
        "a changed brightness release paints once and publishes the level");
  const auto committed=fs::last_write_time(card/"config.txt");
  slide(Kind::SLIDER_UP,x,y);
  slide(Kind::SLIDER_DOWN,x,y);slide(Kind::SLIDER_UP,x,y);
  const int boundary=left+((2*target+1)*width+63)/126;
  for(int i=0;i<12;++i) {
    int noisy=boundary+(i%3)-1;
    slide(Kind::SLIDER_DOWN,noisy,y);slide(Kind::SLIDER_UP,noisy,y);
  }
  check(screen.updateCount()==paints+1 && fs::last_write_time(card/"config.txt")==committed,
        "duplicate releases and repeated noisy contact at a step boundary produce no paint or write");
  slide(Kind::SLIDER_DOWN,left,y);slide(Kind::SLIDER_MOVE,left+width,y);
  slide(Kind::SLIDER_CANCEL,left+width,y);slide(Kind::SLIDER_UP,left,y);
  check(ReaderShell::light()==target && screen.updateCount()==paints+1 && fs::last_write_time(card/"config.txt")==committed,
        "cancelled drag restores brightness and consumes a late release");
  const int restore=left+(width*before+31)/63;
  slide(Kind::SLIDER_DOWN,restore,y);slide(Kind::SLIDER_UP,restore,y);
}
static void settled() {
  const auto deadline=TickClock::now()+std::chrono::seconds(20);
  while(bookController.pendingPreparation() && TickClock::now()<deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    bookController.pollPreparation();
  }
  check(!bookController.pendingPreparation(),"reader preparation settled");
}
static void findText(const std::string &query) {
  static bool firstSearch=true;
  const int w=screen.getWidth();
  tap(w/2,164);
  if(firstSearch) {
    check(ink(479,864,34,19)>150,"compact keyboard paints the atlas backspace artwork with the installed face");
    check(ink(42,223,670,1)==670,"empty search field retains its bottom border");
  }
  const std::string rows[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
  for (char ch : query) {
    for (int i = 0; i < 3; ++i) {
      const size_t index = rows[i].find(ch);
      if (index != std::string::npos)
        tap((758-int(rows[i].size())*68)/2+int(index)*68+32,621+i*84);
    }
  }
  if (firstSearch) {
    check(ink(42,223,670,1)==670,"search field border survives partial search previews");
    capture("keyboard"); firstSearch=false;
  }
  tap(691,873);
}
#include "reader_busy_checks.hpp"
#include "reader_panel_checks.hpp"
int main(int argc, char **argv) {
  check(fs::exists(card / ".fixture-only"), "exclusive disposable card");
  if (argc == 2 && std::string(argv[1]) == "bad-font") {
    // FontsDB can read an OTF byte stream that FreeType then refuses.
    auto damaged = card / "fonts/FiraSans-Italic.otf";
    check(!fs::is_symlink(damaged) && !fs::is_symlink(card/"fonts"), "disposable font copy");
    fs::rename(card/"fonts_list.xml",card/"original-manifest.xml");
    fs::copy_file("SDCard/fonts_list_orig.xml",card/"fonts_list.xml");
    {
      FontsDB legacy;
      check(legacy.load(-1,"Crimson Pro") && legacy.findFamily("cRiMsOn PrO")>=0 &&
            legacy.findFamily("cRiMsOn PrO")==legacy.findFamily("CRIMSON S") &&
            legacy.resolveFamily(1,"")==1,
            "registered legacy Crimson alias resolves case-insensitively and an existing selection keeps its index");
    }
    fs::rename(card/"original-manifest.xml",card/"fonts_list.xml");
    std::ofstream(damaged, std::ios::binary | std::ios::trunc) << "invalid OTF";
    check(config.read(), "font manifest loads with malformed face");
    check(!appFonts.setup(), "malformed required font selects storage fallback");
    return 0;
  }
  const std::string stage=argc==2?argv[1]:"";
  const bool resume=stage=="resume-before-reset" || stage=="resume";
  if (stage.empty()) check(fs::is_empty(books), "empty fixture directory");
  check(config.read() && appFonts.setup(), "settings and fonts");
  screen.setup(Screen::PixelResolution::ONE_BIT, Screen::Orientation::LEFT);
  if (stage=="panel-resume" || stage=="panel-wake") {
    checkFailedPanelRefresh(stage=="panel-wake");
    return 0;
  }
  if (stage.starts_with("rich-")) {
    const auto file=books/"rr-resume-probe.epub";
    const auto digest=Opds::fileDigest(file);
    check(EditionState::validDigest(digest),"long EPUB is on the disposable card");
    if (stage=="rich-resume") {
      auto book=EPub::Make();
      EditionState::Record record;
      record.basename=file.filename();
      record.anchor={6,3819};
      check(book && book->open(file.c_str()) && book->getItemCount()>=63 &&
            HTMLInterpreter::translateLegacy(book,record.anchor,true),"resolve a nonzero legacy anchor in a long EPUB2 spine");
      record.bookmarks.push_back(record.anchor);
      check(EditionState::nextRecent(card,record.recent) && EditionState::save(card,digest,record) &&
            ShelfContext::save(card,{}),"prepare an authenticated saved passage on the shelf");
    }
    auto record=EditionState::lookup(card,digest);
    check(record && !record->bookmarks.empty(),"saved edition and bookmark");
    if (stage=="rich-invalid" || stage=="rich-interrupt") {
      if (stage=="rich-invalid") {record->anchor={30000,25};check(EditionState::save(card,digest,*record),"store an unmappable locator");}
      ShelfContext::State wake;wake.wakeName=file.filename();wake.wakeDigest=digest;
      check(ShelfContext::save(card,wake),"store verified automatic wake target");
    }
    booksDirController.setup();
    appController.startRegression();
    ShelfContext::State nav;
    if (stage=="rich-interrupt") {
      check(ShelfContext::load(card,nav) && nav.wakeDigest.empty(),"an interrupted automatic open cannot repeat itself on next boot");
      std::_Exit(0);
    }
    appController.finishTransitions();
    if (stage=="rich-invalid") {
      check(appController.current()==AppController::Ctrl::BOOK && !ReaderBusy::active(),"failed resume releases the touch barrier");
      tap(379,315);
      check(appController.current()==AppController::Ctrl::BOOK,"stale Resume-row coordinates cannot dismiss recovery");
      tap(100,930);
      check(appController.current()==AppController::Ctrl::DIR && EditionState::lookup(card,digest)->anchor==record->anchor &&
            ShelfContext::load(card,nav) && nav.wakeDigest.empty(),"Back retains the unmappable saved position and clears automatic retry");
      tap(637,315);tap(555,930);settled();
      auto recovered=EditionState::lookup(card,digest);
      check(appController.current()==AppController::Ctrl::BOOK && recovered && recovered->anchor==EditionState::Anchor{0,0} &&
            recovered->bookmarks==record->bookmarks,"explicit start-over renders the first passage and retains bookmarks");
    } else {
      check(appController.current()==AppController::Ctrl::DIR && booksDirController.showingShelf(),"fresh shelf ready for the dedicated Resume button");
      const auto notices=ReaderBusy::presentations();
      tap(637,315);
      check(appController.current()==AppController::Ctrl::BOOK && ReaderBusy::presentations()>notices,"Resume starts opening the selected edition");
      if (bookController.pendingPreparation()) {
        for (int n=0;n<6;++n) bookController.inputEvent({EventMgr::EventKind::TAP,uint16_t(n%2?379:726),512,0});
        appController.finishTransitions();
      }
      settled();
      check(appController.current()==AppController::Ctrl::BOOK && !ReaderBusy::active() && !readerOverlay.visible() &&
            bookController.logicalAnchor()==PageId{record->anchor.spine,record->anchor.offset} && bookController.activeBook()->getEditionDigest()==digest &&
            ShelfContext::load(card,nav) && nav.wakeDigest==digest,"cold dedicated Resume renders and re-arms the exact nonzero passage after queued taps");
      tap(379,512);check(readerOverlay.toolbarVisible(),"first fresh tap opens reader controls");
      tap(100,888);
      check(appController.current()==AppController::Ctrl::DIR && EditionState::lookup(card,digest)->bookmarks==record->bookmarks,
            "leaving the resumed edition preserves its bookmarks");
    }
    pageLocs.stopControlTask();
    return 0;
  }
  if (stage.empty()) {
    const auto path=card/"svg-jpeg-bands.epub";
    fs::copy_file("test/fixtures/svg-jpeg-bands.epub",path);
    auto fixture=EPub::Make();
    check(fixture && fixture->open(path.c_str()), "open EPUB containing SVG with embedded JPEG");
    HimemString name="bands.svg";
    auto bands=fixture->getPicture(name,true);
    check(bands && bands->getBitmap() && bands->getDim().width==16 && bands->getDim().height==8 && bands->getBitsPerPixel()==8,
          "decode JPEG-in-SVG through EPUB picture loader");
    const auto pixels=bands->getBitmap();
    check(pixels[4*16+3] <= 16 && pixels[4*16+12] >= 239, "embedded JPEG renders black and white bands");
  }
  booksDirController.setup();
  appController.startRegression();
  appController.finishTransitions();
  if (stage=="busy") {
    checkBusyInput();
    return 0;
  }
  if (stage=="after-back") {
    check(appController.current()==AppController::Ctrl::DIR && booksDirController.showingResults() &&
          booksDirController.resultCount()==BooksDir::SEARCH_LIMIT,
          "fresh process after explicit reader Back opens the saved search");
    tap(379,336);tap(112,660);settled();
    check(bookController.goToPage(bookController.pageCount()),"open the last page to review finished status");
    tap(379,512);tap(379,888);tap(379,723);tap(557,960);
    check(bookController.isFinished(),"explicit final-page confirmation marks the exact edition finished");
    tap(379,960);tap(379,512);tap(100,888);tap(379,336);
    tap(112,640);
    check(appController.current()==AppController::Ctrl::DIR && booksDirController.showingDetails(),
          "finished indication appears before the finished book's Read action");
    tap(112,720);settled();
    check(appController.current()==AppController::Ctrl::BOOK && bookController.isFinished(),
          "read a finished edition again from its details");
    pageLocs.stopControlTask();
    return 0;
  }
  if (resume) {
    settled();
    check(fs::file_size(books/"a.locs") > 0, "reopened with existing page-location cache");
    check(pageLocs.isComputationCompleted(), "cached pagination ready on fresh boot");
    int item, offset;
    std::ifstream expected(card / "expected");
    check(bool(expected >> item >> offset) && appController.current() == AppController::Ctrl::BOOK &&
          fs::path(bookController.currentFilename()) == books/"a.epub" &&
          bookController.getCurrentPageId() == PageId{int16_t(item), offset},
          "ordinary startup resumes exact book, spine and offset");
    if (stage=="resume-before-reset") {
      ShelfContext::State nav;
      check(ShelfContext::load(card,nav) && nav.wakeName=="a.epub" && nav.results &&
            nav.selectedDigest==nav.wakeDigest && nav.query=="ada",
            "first abrupt restart retains verified active edition and its search caller");
      pageLocs.stopControlTask();
      return 0;
    }
    tap(379,512);tap(100,888);
    check(booksDirController.showingResults() && booksDirController.currentResultPage()==0 &&
          booksDirController.resultCount()==BooksDir::SEARCH_LIMIT,
          "Back from fresh-process sleep restores submitted local search");
    std::ifstream rows(card/"expected-results");
    const std::string previousRows((std::istreambuf_iterator<char>(rows)),{});
    check(!previousRows.empty() && firstPageFilenames("ada")==previousRows,
          "all six visible result filenames keep their order after successive fresh processes");
    ShelfContext::State nav;
    check(ShelfContext::load(card,nav) && nav.wakeDigest.empty() && nav.results && nav.query=="ada",
          "explicit reader Back clears the durable wake target and preserves the query");
    pageLocs.stopControlTask();
    return 0;
  }
  check(booksDir.isAvailable() && booksDir.getBookCount() == 0, "empty library");
  capture("empty-library");
  fs::copy_file("src/embed/rr-a.epub", books / "a.epub");
  refresh();
  check(booksDir.getBookCount() == 1, "one book");
  fs::copy_file("src/embed/rr-b.epub", books / "b.epub");
  fs::copy_file("test/fixtures/bad_mimetype.epub", books / "bad.epub");
  std::string longName;
  for (int i=0; i<62; ++i) longName += "é";
  fs::copy_file("src/embed/rr-b.epub", books / (longName + ".epub"));
  refresh();
  check(booksDir.getBookCount() == 2 && booksDir.skippedBooks() == 2, "invalid and long names reported; duplicate titles retained");
  BooksDir::Matches hits;
  size_t total = 0;
  check(booksDir.find("PoNd", hits, total) && total == 2, "partial mixed-case title");
  check(booksDir.find("aSiL", hits, total) && total == 1, "partial mixed-case author");
  check(LibrarySearch::contains("Étude", "ÉT") && !LibrarySearch::contains("Étude", "ét"), "UTF-8 bytes preserved");
  check(booksDir.find("xyzzy", hits, total) && !total, "zero results");
  const int w = screen.getWidth(), h = screen.getHeight();
  findText("pond");
  check(booksDirController.showingResults() && booksDirController.resultCount() == 2, "keyboard and two result rows");
  capture("results");
  tap(w/2,437);
  capture("details");
  tap(112,660);
  settled();
  check(appController.current() == AppController::Ctrl::BOOK && fs::path(bookController.currentFilename()) == books/"b.epub",
        "opened second same-title EPUB from details");
  ShelfContext::State active;
  check(ShelfContext::load(card,active) && active.wakeName=="b.epub" && active.wakeDigest==active.selectedDigest &&
        active.results && active.query=="pond","a committed ordinary book open is durable before clean sleep");
  const auto deadline = TickClock::now() + std::chrono::seconds(20);
  while (!pageLocs.isComputationCompleted() && TickClock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  check(pageLocs.isComputationCompleted(), "pagination complete");
  settled();
  const auto first = bookController.getCurrentPageId();
  tap(w-32, h/2);
  const auto next = bookController.getCurrentPageId();
  check(!(first == next), "turn page");
  tap(w/2, h/2);
  check(readerOverlay.toolbarVisible() && bookController.logicalAnchor()==next,"centre shows controls without advancing");
  capture("reading-controls");
  tap(569,512);
  settled();
  check(readerOverlay.toolbarVisible() && bookController.pageNumber()==3,"next-page edge outside visible toolbar");
  tap(189,512);settled();
  check(readerOverlay.toolbarVisible() && bookController.logicalAnchor()==next,"previous edge restores original passage with controls");
  tap(658,888);
  check(readerOverlay.lightVisible(),"Light opens slider above toolbar");
  capture("reader-light");
  checkSlider(411,294,730);
  const int savedLight=ReaderShell::light();
  slide(EventMgr::EventKind::SLIDER_DOWN,701,730);tap(100,888);
  slide(EventMgr::EventKind::SLIDER_MOVE,411,730);slide(EventMgr::EventKind::SLIDER_UP,411,730);
  check(booksDirController.showingResults() && ReaderShell::light()==savedLight,
        "reader Back cancels preview and stale slider events cannot change the caller's lamp");
  tap(w/2,437);tap(112,660);settled();tap(379,512);tap(658,888);
  appController.inputEvent({EventMgr::EventKind::SLIDER_DOWN,411,730,0});
  appController.inputEvent({EventMgr::EventKind::SLIDER_MOVE,705,730,0});
  std::this_thread::sleep_for(std::chrono::milliseconds(4100));
  readerOverlay.expire();
  check(readerOverlay.sliderHeld() && ReaderShell::light()==63,"four-second timer suspended during held slider");
  appController.inputEvent({EventMgr::EventKind::SLIDER_UP,559,730,0});
  std::this_thread::sleep_for(std::chrono::milliseconds(4100));
  readerOverlay.expire();
  check(!readerOverlay.visible() && bookController.logicalAnchor()==next,"idle expiry restores exact passage");
  tap(w/2,h/2);tap(240,888);capture("contents");
  tap(582,180);tap(375,832);
  check(bookController.bookmarks().size()==1,"save current passage from Contents");
  tap(644,287);tap(190,960);
  check(bookController.bookmarks().size()==1,"cancel removing single bookmark");
  tap(644,287);tap(557,960);
  check(bookController.bookmarks().empty(),"confirm removal of one bookmark");
  tap(144,958);
  tap(w/2,h/2);tap(379,888);capture("progress");
  tap(379,515);tap(70,500);tap(560,960);
  tap(190,960);
  check(bookController.logicalAnchor()==next,"Cancel a confirmed numeric jump without moving");
  tap(379,515);tap(70,500);tap(560,960);tap(560,960);settled();
  check(bookController.pageNumber()==1 && !readerOverlay.visible(),"confirmed mapped jump to first page");
  tap(w-31,h/2);settled();
  auto style=bookController.readingStyle();
  tap(w/2,h/2);tap(518,888);capture("type");
  tap(640,475);tap(181,960);
  check(!readerOverlay.visible(),"Cancel returns to clean reader page");
  check(bookController.readingStyle()==style && bookController.logicalAnchor()==next,"Cancel typography leaves style and locator intact");
  tap(w/2,h/2);tap(518,888);
  tap(style.fontSize==15?461:642,475);tap(563,960);settled();
  check(bookController.currentFontSize()==(style.fontSize==15?12:15) && bookController.logicalAnchor()==next,
        "Apply this-book size preserves the exact logical anchor");
  tap(w/2,h/2);tap(518,888);tap(379,206);tap(563,960);settled();
  check(bookController.readingStyle()==style,"Use defaults restores inherited style");
  tap(w/2,h/2);
  check(readerOverlay.toolbarVisible(),"toolbar visible before Back");
  tap(100,888);
  if(!booksDirController.showingResults()) std::cerr<<"Back destination ctrl="<<int(appController.current())<<" shelf="<<booksDirController.showingShelf()<<" overlay="<<readerOverlay.visible()<<std::endl;
  check(booksDirController.showingResults() && booksDirController.currentResultPage() == 0, "Back to same results page");
  tap(82,68);
  check(booksDirController.showingShelf(),"results Back restores the originating shelf");
  uint32_t currentId{};
  check(booksDir.getBookId(booksDir.findByFilename("b.epub"),currentId),"find exact edition before updating device reading order");
  booksDir.setTrackOrder(currentId,0);
  check(firstPageFilenames("pond")=="a.epub\nb.epub\n","legacy NVS recency leaves equal-title search results in caller order");
  findText("marsh");
  check(booksDirController.showingResults() && booksDirController.resultCount()==1,
        "new shelf search matches author independently of the previous title query");
  tap(379,180);tap(691,873);
  check(booksDirController.showingResults() && booksDirController.resultCount()==1,
        "editing existing results retains the submitted author query");
  tap(379,336);
  check(booksDirController.showingDetails(),"single author result opens book details after a device recency reorder");
  tap(112,660);
  settled();
  check(appController.current()==AppController::Ctrl::BOOK && fs::path(bookController.currentFilename())==books/"b.epub" &&
        bookController.logicalAnchor()==next,"Continue reopens the warm author result at its saved passage");
  tap(w/2,h/2);tap(100,888);
  check(booksDirController.showingResults() && booksDirController.resultCount()==1,
        "reader Back restores the single author result");
  tap(82,68);
  booksDirController.focusShelfBook("a.epub");booksDirController.enter();
  check(booksDirController.getCurrentBookIndex()==booksDir.findByFilename("b.epub"),
        "two editions share one tile page when the restored anchor sorts second");
  tap(379,528);
  check(booksDirController.showingDetails(),"the second tile on a restored two-book shelf remains tappable");
  tap(82,68);
  capture("library");
  for (int mode : {1,0}) {
    tap(714,420);
    check(booksDirController.showingFilter(),"filter popover opened");
    capture("filter");
    tap(555,mode?580:664);
    int8_t stored=-1;config.get(Config::Ident::DIR_VIEW,&stored);
    check(stored==mode,"Tile/List saved through the real filter");
    capture(mode?"cover-shelf":"list-shelf");
    tap(150,528);
    check(booksDirController.showingDetails(),mode?"select cover for details":"select list row for details");
    tap(82,68);
    check(booksDirController.showingShelf(),"details Back returns to original shelf");
  }
  tap(665,971);check(readerSettings.showingDrawer(),"bottom Settings opens right-edge drawer");
  capture("settings-drawer");
  checkSlider(327,311,486);
  const int committedDrawer=ReaderShell::light();
  slide(EventMgr::EventKind::SLIDER_DOWN,630,486);
  tap(94,442);check(booksDirController.showingShelf() && appController.current()==AppController::Ctrl::DIR,"outside tap returns to underlying shelf");
  slide(EventMgr::EventKind::SLIDER_UP,630,486);
  check(ReaderShell::light()==committedDrawer,"closing the Settings drawer cancels a live preview before its late release");
  tap(665,971);tap(400,897);capture("all-settings");
  tap(379,184);tap(560,430);
  check(screen.getWidth()==1024 && screen.getHeight()==758,"landscape display uses rotated canvas");
  capture("display-landscape");
  checkSlider(28,701,225);
  const int savedDisplay=ReaderShell::light();
  slide(EventMgr::EventKind::SLIDER_DOWN,696,225);tap(ReaderShell::x(53),ReaderShell::y(90));
  slide(EventMgr::EventKind::SLIDER_UP,696,225);
  check(ReaderShell::light()==savedDisplay && !readerSettings.wantsSlider(ReaderShell::x(696),ReaderShell::y(225)),
        "Display Back cancels its drag and a stale lift cannot change brightness");
  tap(ReaderShell::x(379),ReaderShell::y(184));
  tap(ReaderShell::x(186),ReaderShell::y(430));
  check(screen.getWidth()==758 && screen.getHeight()==1024,"portrait canvas restored");
  tap(692,962);tap(379,511);capture("status-settings");tap(53,90);tap(53,90);
  tap(371,373); // All settings, Power
  check(appController.current()==AppController::Ctrl::SYSTEM,"Power form from settings");
  capture("power");
  tap(379,681);tap(187,967); // Cancel sleep before action
  tap(56,89); // Power → All settings
  tap(53,90); // Back to the Library main screen
  useReferenceCardCapacity = std::getenv("RR_HOST_SCREENS") != nullptr;
  tap(477,975);
  check(appController.current()==AppController::Ctrl::SYSTEM,"Storage bottom tab");
  if (std::getenv("RR_HOST_SCREENS"))
    check(!useReferenceCardCapacity, "Storage screenshot uses the disposable card and its reference capacity");
  capture("storage");
  tap(359,510);tap(371,221);tap(565,964);capture("removal-confirmation");tap(167,959);
  check(fs::exists(books/"a.epub")&&fs::exists(books/"b.epub"),"cancel removal preserves both files");
  tap(55,92);tap(94,974);
  tap(w/2,313);
  settled();
  check(appController.current() == AppController::Ctrl::BOOK && bookController.getCurrentPageId() == next, "Continue reading at saved passage");
  tap(w/2, h/2);
  tap(100,888);
  fs::remove(books/"b.epub");
  refresh();
  check(booksDir.findByFilename("b.epub") < 0 && booksDir.getBookCount() == 1, "removed book and compacted database");
  {
    const auto replacement=books/"substitution.epub";
    const auto size=std::max(fs::file_size("src/embed/rr-a.epub"),fs::file_size("src/embed/rr-b.epub"))+32;
    equalLengthBook("src/embed/rr-a.epub",replacement,size);refresh();
    const auto mtime=fs::last_write_time(replacement);
    booksDirController.focusShelfBook("substitution.epub");booksDirController.enter();
    tap(151,616);check(booksDirController.showingDetails(),"substitution fixture details in the second list row");
    equalLengthBook("src/embed/rr-b.epub",replacement,size);fs::last_write_time(replacement,mtime);
    tap(112,660);
    check(booksDirController.showingMissing(),"same-name changed bytes refuse stale details before reading");
    capture("edition-changed");
    tap(379,930);
    refresh();
    auto row=booksDir.getBookData(booksDir.findByFilename("substitution.epub"));
    check(row&&std::string(row->author)=="Basil Marsh","same-size same-mtime rescan replaced stale edition metadata");
    fs::remove(replacement);refresh();booksDirController.focusShelfBook("a.epub");booksDirController.enter();
  }
  {
    KeyboardViewer key;key.begin("Wi-Fi password","",2,true);
    check(ink(605,718,34,19)>150,"full keyboard paints its backspace artwork");
    auto press=[&](int x,int y){return key.inputEvent({EventMgr::EventKind::TAP,uint16_t(x),uint16_t(y),0});};
    auto qLabelInk = [] { return ink(43, 468, 56, 60); };
    const int lowerInk = qLabelInk();
    capture("keyboard-shift-off");
    press(72,500);
    press(60,727);
    const int upperInk = qLabelInk();
    check(lowerInk > 0 && upperInk > 0 && upperInk != lowerInk, "Shift redraws the Q key label");
    capture("keyboard-shift-on");
    press(72,500);
    press(60,727);
    check(qLabelInk() == lowerInk && key.text() == "qQ", "Shift off restores the lowercase key after typing qQ");
    press(695,727);
    press(620,412);press(72,500);press(141,500);
    check(key.text()=="á","accented key respects UTF-8 byte cap without truncation");
    capture("masked-keyboard");press(625,723);
    check(key.text().empty(),"backspace removes one complete accented character");
    press(72,500);press(180,960);
    check(key.text().empty(),"cancel clears the masked draft");
    booksDirController.enter();
  }
  for (int i=1; i<=200; ++i) {
    fs::copy_file("src/embed/rr-a.epub", books/("extra-" + std::to_string(i) + ".epub"));
    if (i < 198) continue;
    const auto start = TickClock::now();
    refresh();
    check(booksDir.getBookCount() == i+1, "all books retained at shelf boundary");
    const auto indexed = TickClock::now();
    check(booksDir.find("pond", hits, total) && total == size_t(i+1) &&
          hits.size() == std::min(total, BooksDir::SEARCH_LIMIT), "bounded search at shelf boundary");
    std::cout << "METRIC books=" << total << " refresh_us="
              << std::chrono::duration_cast<std::chrono::microseconds>(indexed-start).count()
              << " search_us=" << std::chrono::duration_cast<std::chrono::microseconds>(TickClock::now()-indexed).count() << std::endl;
  }
  tap(714,420);tap(555,580);
  booksDirController.focusShelfBook("extra-99.epub");booksDirController.enter();
  tap(379,528);
  check(booksDirController.showingDetails(),"focusing the last edition opens its complete final tile page");
  tap(82,68);
  findText("pond");
  tap(5*w/6, h-36);
  check(booksDirController.showingResults() && booksDirController.currentResultPage() == 1, "next results page");
  tap(w/2,342);
  tap(82,68);
  check(booksDirController.currentResultPage() == 1, "details Back restores page two");
  tap(w/2,342);
  tap(112,660);
  settled();
  check(appController.current() == AppController::Ctrl::BOOK, "open from page two");
  tap(w/2, h/2);
  tap(100,888);
  check(booksDirController.showingResults() && booksDirController.currentResultPage() == 1,
        "Back from reading restores page two");
  tap(648,183);
  findText("zz");
  check(booksDirController.showingResults() && booksDirController.resultCount() == 0, "zero matches UI");
  tap(648,183);
  findText("");
  check(!booksDirController.showingResults(), "empty query returns to shelf");

  pageLocs.stopControlTask();
  {
    // Exercise the production stdio error path without filling a real volume.
    // A per-process soft limit makes the append partial, failing at flush.
    const auto path = (card / "full-test.db").string();
    auto db = SimpleDB::Make();
    check(db->create(path.c_str()), "create disposable full-card DB");
    char bytes[1024]{};
    check(db->addRecord(bytes, 32), "seed full-card DB");
    const auto originalSize = fs::file_size(path);
    struct rlimit normal{}, limit{};
    check(getrlimit(RLIMIT_FSIZE, &normal) == 0, "read fixture size limit");
    limit = normal;
    limit.rlim_cur = originalSize + 10;
    std::signal(SIGXFSZ, SIG_IGN);
    if (setrlimit(RLIMIT_FSIZE, &limit) != 0) return 1;
    const bool accepted = db->addRecord(bytes, sizeof(bytes));
    check(setrlimit(RLIMIT_FSIZE, &normal) == 0, "restore fixture size limit");
    check(!accepted && db->getRecordCount() == 1 && fs::file_size(path) == originalSize,
          "partial record discarded and old index retained");
    check(db->open(path.c_str()) && db->getRecordCount() == 1 &&
          db->addRecord(bytes, sizeof(bytes)), "short-write database reopens and retries");
  }

  {
    const auto root=card/"navigation-recovery";
    fs::create_directory(root);
    ShelfContext::State a,b,loaded;
    a.results=true;a.query="pond";a.page=1;a.first=4;
    b=a;b.query="brook";b.page=0;
    check(ShelfContext::save(root,a) && ShelfContext::save(root,b) && ShelfContext::load(root,loaded) && loaded==b,
          "newest checked navigation checkpoint selected");
    std::ofstream(root/"reader_state/shelf.context.a",std::ios::binary|std::ios::trunc)<<"partial write";
    check(ShelfContext::load(root,loaded) && loaded==a,"torn navigation checkpoint falls back to its previous slot");
  }
  fs::rename(books, card/"absent");
  int16_t idx = -1;
  check(!booksDir.refresh(nullptr, idx) && !booksDir.isAvailable(), "missing books folder");
  fs::rename(card/"absent", books);
  refresh();
  check(booksDir.getBookCount() == 201, "index recovers after card returns");
  for (const char *suffix : {".epub", ".locs", ".pars", ".toc"}) {
    const std::string basename = std::string("minimal") + suffix;
    fs::copy_file(fs::path("test/fixtures") / basename, books / basename);
  }
  refresh();
  check(booksDir.findByFilename("minimal.epub") >= 0 && fs::file_size(books/"minimal.locs") ==
        fs::file_size("test/fixtures/minimal.locs"), "existing V3 EPUB and location sidecar");
  check(booksDirController.openBookFromPath((books/"a.epub").c_str(), {1,0}), "open resume fixture");
  appController.finishTransitions();
  settled();
  const auto saveDeadline = TickClock::now() + std::chrono::seconds(20);
  while (!pageLocs.isComputationCompleted() && TickClock::now() < saveDeadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  check(pageLocs.isComputationCompleted(), "resume fixture pagination complete");
  const int8_t originalSize = bookController.currentFontSize();
  auto reopen = [&](const PageId &id) {
    tap(w/2,h/2);
    tap(100,888);
    check(booksDirController.openBookFromPath((books/"a.epub").c_str(), id), "reopen same fixture through Library");
    appController.finishTransitions();
    auto deadline=TickClock::now()+std::chrono::seconds(20);
    while (!pageLocs.isComputationCompleted() && TickClock::now()<deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    check(pageLocs.isComputationCompleted(), "reopened layout ready");
    settled();
    check(bookController.goTo(id),"explicit checked jump after durable warm reopen");
  };
  reopen({0,0});
  check(bookController.getCurrentPageId()==PageId{0,0}, "warm-open honors a different requested passage");
  const int8_t newSize = originalSize == 15 ? 12 : 15;
  config.put(Config::Ident::FONT_SIZE,newSize);
  reopen({1,0});
  check(bookController.currentFontSize()==newSize && bookController.getCurrentPageId()==PageId{1,0},
        "reopening after a changed global type size rebuilds the layout at the requested chapter");
  config.put(Config::Ident::FONT_SIZE,originalSize);
  reopen({1,0});
  check(bookController.currentFontSize()==originalSize && bookController.getCurrentPageId()==PageId{1,0},
        "restored type size and chapter survive reopen");
  pageLocs.stopControlTask();
  check(fs::exists(books/"a.locs"), "page-location cache persisted before reboot");
  tap(w/2,h/2);tap(100,888);
  if(booksDirController.showingResults()) tap(648,183);
  findText("ada");
  std::ofstream(card/"expected-results")<<firstPageFilenames("ada");
  tap(379,342);tap(112,660);settled();
  check(fs::path(bookController.currentFilename())==books/"a.epub","exact edition opened from search before sleep");
  check(bookController.goTo({1,0}),"saved sleep passage prepared");
  const auto saved = bookController.getCurrentPageId();
  std::ofstream(card/"expected") << saved.itemrefIndex << " " << saved.offset << "\n";
  booksDirController.saveLastBook(saved, true);
  pageLocs.stopControlTask();
}
