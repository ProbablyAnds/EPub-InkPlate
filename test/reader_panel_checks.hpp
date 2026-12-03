#pragma once

#include "viewers/book_viewer.hpp"

// These symbols are wrapped only when linking the GTK Library test. Let the
// reader compose the normal page, then drop the requested screen update. GTK
// has no physical acknowledgement, so return its unchanged update count to
// the controller as a failed presentation. Other screen updates still work.
namespace PanelFixture {
static bool failNextPassage = false;
static bool paintingPassage = false;
static unsigned missedUpdates = 0;
}

extern "C" bool realDisplayPage(BookViewer *, const PageId &, bool)
  asm("__real__ZN10BookViewer11displayPageERK6PageIdb");
extern "C" bool fixtureDisplayPage(BookViewer *, const PageId &, bool)
  asm("__wrap__ZN10BookViewer11displayPageERK6PageIdb");
extern "C" void realScreenUpdate(Screen *, bool) asm("__real__ZN6Screen6updateEb");
extern "C" void fixtureScreenUpdate(Screen *, bool) asm("__wrap__ZN6Screen6updateEb");

extern "C" bool fixtureDisplayPage(BookViewer *viewer, const PageId &id, bool partial) {
  if (!PanelFixture::failNextPassage) return realDisplayPage(viewer, id, partial);
  const auto before = screen.updateCount();
  PanelFixture::paintingPassage = true;
  const bool rendered = realDisplayPage(viewer, id, partial);
  PanelFixture::paintingPassage = false;
  return rendered && screen.updateCount() != before;
}

extern "C" void fixtureScreenUpdate(Screen *display, bool partial) {
  if (PanelFixture::paintingPassage && PanelFixture::failNextPassage) {
    PanelFixture::failNextPassage = false;
    ++PanelFixture::missedUpdates;
    return;
  }
  realScreenUpdate(display, partial);
}

static void checkFailedPanelRefresh(bool automaticWake) {
  const auto file = books / "rr-resume-probe.epub";
  const auto digest = Opds::fileDigest(file);
  constexpr EditionState::Anchor anchor{6,3819};
  const PageId passage{anchor.spine,anchor.offset};
  auto record = EditionState::lookup(card,digest).value_or(EditionState::Record{});
  record.basename = file.filename();
  record.anchor = anchor;
  record.bookmarks = {anchor};
  check(EditionState::nextRecent(card,record.recent) && EditionState::save(card,digest,record),
        "seed a saved passage and bookmark for display failure");
  ShelfContext::State entry;
  if (automaticWake) {
    entry.wakeName = record.basename;
    entry.wakeDigest = digest;
  }
  check(ShelfContext::save(card,entry), "persist the requested reader entry");
  auto openingUnchanged = [&] {
    const auto stored = EditionState::lookup(card,digest);
    ShelfContext::State nav;
    return stored && stored->revision == record.revision && stored->recent == record.recent &&
           stored->anchor == anchor && stored->bookmarks == record.bookmarks &&
           ShelfContext::load(card,nav) && nav.wakeName.empty() && nav.wakeDigest.empty();
  };

  booksDirController.setup();
  PanelFixture::failNextPassage = true;
  appController.startRegression();
  appController.finishTransitions();
  if (!automaticWake) {
    check(booksDirController.showingShelf(), "dedicated Resume is available before the failed display");
    tap(637,315);
  }
  settled();
  check(PanelFixture::missedUpdates == 1 && appController.current() == AppController::Ctrl::BOOK &&
        !ReaderBusy::active() && !bookController.hasRenderedPassage() && openingUnchanged(),
        automaticWake ? "failed automatic-wake display preserves the journal and disarms the wake target" :
                        "failed Resume display preserves the journal and keeps wake disarmed");
  if (!automaticWake) capture("resume-display-failed");
  tap(100,930);
  check(booksDirController.showingShelf() && openingUnchanged(),
        "Back to Library preserves the record after a failed first display");

  PanelFixture::failNextPassage = true;
  tap(637,315);
  settled();
  check(PanelFixture::missedUpdates == 2 && !bookController.hasRenderedPassage() && openingUnchanged(),
        "repeated display failure preserves the saved position and recency");
  tap(555,930);
  settled();
  const auto saved = EditionState::lookup(card,digest);
  ShelfContext::State nav;
  check(bookController.hasRenderedPassage() && bookController.logicalAnchor() == passage && saved &&
        saved->revision == record.revision + 1 && saved->recent > record.recent && saved->anchor == anchor &&
        saved->bookmarks == record.bookmarks && ShelfContext::load(card,nav) &&
        nav.wakeName == record.basename && nav.wakeDigest == digest,
        "Retry displays the same source before committing exactly one opening and rearming wake");
  if (!automaticWake) capture("resume-display-retry");

  PanelFixture::failNextPassage = true;
  const bool failed = automaticWake ? !bookController.goTo({6,0}) :
                      bookController.moveTo({6,0}) == BookController::MoveResult::DisplayFailed;
  check(failed && PanelFixture::missedUpdates == 3 && !bookController.hasRenderedPassage(),
        "a failed page turn reports the missing display");
  const auto after = EditionState::lookup(card,digest);
  check(after && after->revision == saved->revision && after->anchor == anchor && after->recent == saved->recent &&
        after->bookmarks == saved->bookmarks && bookController.logicalAnchor() == passage,
        "a failed page turn keeps the previously displayed passage and journal");
  tap(379,512);
  check(bookController.hasRenderedPassage() && bookController.logicalAnchor() == passage,
        "tapping the page-turn error restores the last displayed passage");
  if (automaticWake) {
    // Publish a new revision on the disposable card while the reader holds
    // the old one. The panel works; only the journal's write must fail.
    auto newer = *saved;
    check(EditionState::save(card,digest,newer), "publish a competing fixture journal revision");
    const auto result = bookController.moveTo({6,0});
    const auto retained = EditionState::lookup(card,digest);
    check(result == BookController::MoveResult::SaveFailed && retained && retained->revision == newer.revision &&
          retained->anchor == anchor && bookController.logicalAnchor() == passage && !bookController.hasRenderedPassage(),
          "a rejected journal update is distinguished from a rejected frame and preserves the saved passage");
  }
  pageLocs.stopControlTask();
}
