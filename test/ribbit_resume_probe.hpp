#pragma once
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
#include "controllers/app_controller.hpp"
#include "controllers/book_controller.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/reader_overlay.hpp"
#include "helpers/reader_busy.hpp"
#include "models/edition_digest.hpp"
#include "models/nvs_mgr.hpp"
#include "models/shelf_context.hpp"
#include "reader_paths.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "miniz.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <unistd.h>

namespace ResumeProbe {
namespace {
extern const uint8_t packed[] asm("_binary_rr_resume_probe_bin_start");
extern const uint8_t packedEnd[] asm("_binary_rr_resume_probe_bin_end");
constexpr char name[]="rr-resume-probe.epub";
const PageId source{6,3819};
std::string edition;
ShelfContext::State priorShelf;
EventMgr::FixtureStats before{};
uint32_t initialPaint{},stableFrame{},bookId{};
int64_t started{},stableAt{};
std::atomic<bool> barrageDone{},requestFresh{},freshSent{},freshVerified{};
std::atomic<const char *> failure{};
constexpr unsigned burstTaps=6;
std::string filename() { return std::string(ReaderPaths::books())+"/"+name; }
void fail(const char *reason) { failure=reason;eventMgr.wakeFixtureDispatcher(); }

void producer(void *) {
  auto run=[] {
    if (!eventMgr.injectFixtureTap(379,315)) return fail("resumeui-tap");
    while (!(ReaderBusy::active() && ReaderBusy::action()==ReaderBusy::Action::Opening &&
             ReaderBusy::presentations()>initialPaint)) {
      if (esp_timer_get_time()-started>30000000) return fail("resumeui-waiting-notice");
      vTaskDelay(1);
    }
    for (unsigned n=0; n<burstTaps; ++n) {
      if (!ReaderBusy::active() || !eventMgr.injectFixtureTap(n%2 ? 379 : 726,512))
        return fail("resumeui-barrage");
    }
    if (!eventMgr.injectFixtureContact(1,379,512)) return fail("resumeui-held");
    while (ReaderBusy::active()) {
      if (esp_timer_get_time()-started>120000000) return fail("resumeui-preparation");
      vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (!eventMgr.injectFixtureContact(0,0,0)) return fail("resumeui-release");
    vTaskDelay(pdMS_TO_TICKS(350));
    barrageDone=true;
    while (!requestFresh) {
      if (esp_timer_get_time()-started>130000000) return fail("resumeui-stable");
      eventMgr.wakeFixtureDispatcher();
      vTaskDelay(pdMS_TO_TICKS(400));
    }
    if (!eventMgr.injectFixtureTap(379,512)) return fail("resumeui-fresh");
    freshSent=true;
    const auto deadline=esp_timer_get_time()+8000000;
    while (!freshVerified) {
      if (esp_timer_get_time()>deadline) return fail("resumeui-fresh-action");
      vTaskDelay(pdMS_TO_TICKS(400));
      eventMgr.wakeFixtureDispatcher();
    }
  };
  run();
  vTaskDelete(nullptr);
}
}

inline const char *install() {
  if (!ReaderPaths::fixtureProfile || packedEnd-packed<37) return "resumeui-profile";
  mz_ulong length=0;
  for (unsigned i=0;i<4;++i) length|=mz_ulong(packed[i])<<(i*8);
  if (length<400000 || length>1000000) return "resumeui-size";
  std::unique_ptr<uint8_t,decltype(&std::free)> bytes(
      static_cast<uint8_t *>(heap_caps_malloc(length,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)),&std::free);
  auto expanded=length;
  if (!bytes || mz_uncompress(bytes.get(),&expanded,packed+36,packedEnd-packed-36)!=MZ_OK || expanded!=length)
    return "resumeui-decompress";
  char expected[65]{};
  for (unsigned i=0;i<32;++i) snprintf(expected+2*i,3,"%02x",unsigned(packed[4+i]));
  const int fd=open(filename().c_str(),O_CREAT|O_EXCL|O_WRONLY,0600);
  if (fd<0) return "resumeui-create";
  // Keep each SD transaction bounded and feed the original ESP32 from internal RAM.
  std::array<uint8_t,1024> block;
  mz_ulong offset=0;
  while (offset<length) {
    const auto count=std::min<mz_ulong>(block.size(),length-offset);
    std::memcpy(block.data(),bytes.get()+offset,count);
    if (write(fd,block.data(),count)!=static_cast<ssize_t>(count)) break;
    offset+=count;
  }
  const bool written=offset==length && fsync(fd)==0;
  bytes.reset();
  if (close(fd)!=0 || !written) return "resumeui-write";
  edition=Opds::fileDigest(filename());
  if (edition!=expected) return "resumeui-digest";
  EditionState::Record record;
  record.basename=name;record.anchor={source.itemrefIndex,source.offset};
  record.bookmarks.push_back(record.anchor);
  if (!EditionState::nextRecent(ReaderPaths::root(),record.recent) || !EditionState::save(ReaderPaths::root(),edition,record))
    return "resumeui-journal";
  ShelfContext::load(ReaderPaths::root(),priorShelf);
  return ShelfContext::save(ReaderPaths::root(),{}) ? nullptr : "resumeui-shelf-context";
}

inline const char *start() {
  if (!ReaderPaths::fixtureProfile || appController.current()!=AppController::Ctrl::DIR ||
      !booksDirController.showingShelf() || !booksDir.getBookId(booksDir.findByFilename(name),bookId))
    return "resumeui-start-shelf";
  before=eventMgr.fixtureStats();
  initialPaint=ReaderBusy::presentations();started=esp_timer_get_time();
  return xTaskCreate(producer,"resume-input",4096,nullptr,4,nullptr)==pdPASS ? nullptr : "resumeui-producer";
}

struct Evidence { uint32_t rawReports{}, acceptedTaps{}, waitingScreens{}, frame{}; };
inline Evidence evidence;
inline const char *tick(bool &done) {
  done=false;
  if (auto err=failure.load()) return err;
  if (!barrageDone) return nullptr;
  if (appController.current()!=AppController::Ctrl::BOOK || !bookController.isBookOpen(name) ||
      bookController.pendingPreparation() || !bookController.hasRenderedPassage() ||
      !(bookController.logicalAnchor()==source) ||
      bookController.activeBook()->getEditionDigest()!=edition) return "resumeui-passage";
  if (!requestFresh) {
    if (readerOverlay.visible() || eventMgr.fixtureStats().taps!=before.taps+1) return "resumeui-stale-touch";
    const auto frame=screen.pageFingerprint();
    if (!frame || (stableFrame && frame!=stableFrame)) return "resumeui-frame";
    if (!stableFrame) {stableFrame=frame;stableAt=esp_timer_get_time();return nullptr;}
    if (esp_timer_get_time()-stableAt<300000) return nullptr;
    requestFresh=true;
    return nullptr;
  }
  if (!freshSent || !readerOverlay.toolbarVisible()) {
    return esp_timer_get_time()-started>130000000 ? "resumeui-fresh-action" : nullptr;
  }
  freshVerified=true;
  const auto stats=eventMgr.fixtureStats();
  evidence={stats.rawPackets-before.rawPackets,stats.taps-before.taps,ReaderBusy::presentations()-initialPaint,stableFrame};
  if (evidence.rawReports<2*(burstTaps+3) || evidence.acceptedTaps!=2 || !evidence.waitingScreens) return "resumeui-contacts";
  const auto saved=EditionState::lookup(ReaderPaths::root(),edition);
  if (!saved || !(saved->anchor==EditionState::Anchor{source.itemrefIndex,source.offset}) ||
      saved->bookmarks!=std::vector<EditionState::Anchor>{saved->anchor}) return "resumeui-saved";
  std::printf("RRTRACE resume-cleanup 1\n");
  appController.setController(AppController::Ctrl::DIR);appController.finishTransitions();
  std::printf("RRTRACE resume-cleanup 2\n");
  bookController.leave(true);
  std::printf("RRTRACE resume-cleanup 3\n");
  if (Opds::fileDigest(filename())!=edition || unlink(filename().c_str())!=0) return "resumeui-remove";
  std::printf("RRTRACE resume-cleanup 4\n");
  int16_t index=-1;
  if (!booksDir.refresh(nullptr,index) || booksDir.findByFilename(name)>=0) return "resumeui-restore";
  std::printf("RRTRACE resume-cleanup 5\n");
  if ((nvsMgr.idExists(bookId) && !nvsMgr.erase(bookId)) || !ShelfContext::save(ReaderPaths::root(),priorShelf))
    return "resumeui-restore";
  std::printf("RRTRACE resume-cleanup 6\n");
  done=true;return nullptr;
}
}
#endif
