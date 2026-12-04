// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#define __APP_CONTROLLER__ 1
#include "controllers/app_controller.hpp"

#include "controllers/book_controller.hpp"
#include "controllers/catalog_controller.hpp"
#include "controllers/book_param_controller.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/common_actions.hpp"
#include "controllers/event_mgr.hpp"
#include "controllers/option_controller.hpp"
#include "controllers/toc_controller.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "controllers/device_pages.hpp"
#include "controllers/reader_settings.hpp"
#include "controllers/reader_overlay.hpp"
#include "helpers/reader_busy.hpp"
#endif

#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
  #include "controllers/back_lit.hpp"
#endif

#include "screen.hpp"
#include "helpers/reader_selftest.hpp"
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
#include "reader_trace.hpp"
#endif

AppController::AppController() : currentCtrl(Ctrl::DIR), nextCtrl(Ctrl::NONE) {
  for (int i = 0; i < LAST_COUNT; ++i) {
    lastCtrl[i] = Ctrl::DIR;
  }
}

auto AppController::start() -> void {
  currentCtrl = Ctrl::NONE;
  nextCtrl    = Ctrl::DIR;

  #if EPUB_LINUX_BUILD
    launch();
    eventMgr.loop(); // Will start gtk. Will not return.
  #else
    #if INKPLATE_6PLUS
      catalogController.restoreDemo();
      finishTransitions();
      ReaderSelfTest::ready();
    #endif
    while (true) {
      while (nextCtrl != Ctrl::NONE) launch();
      #if INKPLATE_6PLUS
        static bool firstLoop = true;
        if (firstLoop) {
          ReaderTrace::mark(ReaderTrace::Point::Loop, int(currentCtrl));
          firstLoop = false;
        }
        ReaderSelfTest::loopIteration();
      #endif
      eventMgr.loop();
    }
  #endif
}

auto AppController::startRegression(Ctrl initialCtrl) -> void {
  currentCtrl = Ctrl::NONE;
  nextCtrl    = initialCtrl;

  for (int i = 0; i < LAST_COUNT; ++i) {
    lastCtrl[i] = Ctrl::DIR;
  }

  launch();
}

auto AppController::setController(Ctrl newCtrl) -> void {
  LOG_D("===> setController()...");

  nextCtrl = newCtrl;
}

auto AppController::launch() -> void {
  #if EPUB_LINUX_BUILD
    if (nextCtrl == Ctrl::NONE) { return; }
  #endif

  Ctrl theCtrl = nextCtrl;
  nextCtrl     = Ctrl::NONE;

  if (((theCtrl == Ctrl::LAST) && (lastCtrl[0] != currentCtrl)) || (theCtrl != currentCtrl)) {

    switch (currentCtrl) {
    case Ctrl::DIR:
      booksDirController.leave();
      break;
    case Ctrl::BOOK:
      bookController.leave();
      break;
    case Ctrl::PARAM:
      bookParamController.leave();
      break;
    case Ctrl::OPTION:
      optionController.leave();
      break;
    case Ctrl::TOC:
      tocController.leave();
      break;
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
    case Ctrl::CATALOG:
      if (!catalogController.leave(false, theCtrl))
        return;
      break;
#endif
#if INKPLATE_6PLUS || TOUCH_TRIAL
    case Ctrl::SYSTEM:
      devicePages.leave(false);
      break;
    case Ctrl::SETTINGS:
      readerSettings.leave();
#endif
      break;
    case Ctrl::NONE:
    case Ctrl::LAST:
      break;
    }

    Ctrl tmp    = currentCtrl;
    currentCtrl = (theCtrl == Ctrl::LAST) ? lastCtrl[0] : theCtrl;
    #if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
      ReaderTrace::mark(ReaderTrace::Point::Controller, int(tmp), int(currentCtrl));
    #endif

    if (theCtrl == Ctrl::LAST) {
      for (int i = 1; i < LAST_COUNT; ++i) lastCtrl[i - 1] = lastCtrl[i];
      lastCtrl[LAST_COUNT - 1] = Ctrl::DIR;
    } else {
      for (int i = LAST_COUNT - 1; i > 0; --i) lastCtrl[i] = lastCtrl[i - 1];
      lastCtrl[0] = tmp;
    }

    switch (currentCtrl) {
    case Ctrl::DIR:
      booksDirController.enter();
      break;
    case Ctrl::BOOK:
      bookController.enter();
      break;
    case Ctrl::PARAM:
      bookParamController.enter();
      break;
    case Ctrl::OPTION:
      optionController.enter();
      break;
    case Ctrl::TOC:
      tocController.enter();
      break;
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
    case Ctrl::CATALOG:
      catalogController.enter();
      break;
#endif
#if INKPLATE_6PLUS || TOUCH_TRIAL
    case Ctrl::SYSTEM:
      devicePages.enter();
      break;
    case Ctrl::SETTINGS:
      readerSettings.enter();
#endif
      break;
    case Ctrl::NONE:
    case Ctrl::LAST:
      break;
    }
#if INKPLATE_6PLUS || TOUCH_TRIAL
    readerSettings.afterTransition();
#endif
  }
}

auto AppController::inputEvent(const EventMgr::Event &event) -> void {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  const bool contact = event.kind != EventMgr::EventKind::NONE && event.kind != EventMgr::EventKind::WAKEUP_BUTTON;
  if (contact && ReaderBusy::active()) return;
  const auto beforeLaunch = ReaderBusy::generation();
#endif
  if (nextCtrl != Ctrl::NONE) { launch(); }
  #if INKPLATE_6PLUS || TOUCH_TRIAL
    if (contact && (ReaderBusy::active() || ReaderBusy::generation() != beforeLaunch)) return;
    if(currentCtrl==Ctrl::BOOK) readerOverlay.expire();
  #endif
  #if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
    ReaderTrace::mark(ReaderTrace::Point::Dispatch, int(currentCtrl), int(event.kind));
  #endif

  #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
    if (event.kind == EventMgr::EventKind::WAKEUP_BUTTON) {
#if INKPLATE_6PLUS
      devicePages.open(DevicePages::View::Sleep);
#else
      CommonActions::powerItOff();
#endif
      return;
    }
#if INKPLATE_6PLUS
    // Only the displayed brightness controls own the lamp on the original 6PLUS.
    if(event.kind==EventMgr::EventKind::PINCH_ENLARGE || event.kind==EventMgr::EventKind::PINCH_REDUCE) return;
#else
    if (event.kind == EventMgr::EventKind::PINCH_ENLARGE) {
      backLit.adjust(event.dist);
      return;
    } else if (event.kind == EventMgr::EventKind::PINCH_REDUCE) {
      backLit.adjust(-event.dist);
      return;
    }
#endif
  #endif

  switch (currentCtrl) {
  case Ctrl::DIR:
    booksDirController.inputEvent(event);
    break;
  case Ctrl::BOOK:
    bookController.inputEvent(event);
    break;
  case Ctrl::PARAM:
    bookParamController.inputEvent(event);
    break;
  case Ctrl::OPTION:
    optionController.inputEvent(event);
    break;
  case Ctrl::TOC:
    tocController.inputEvent(event);
      break;
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
    case Ctrl::CATALOG:
      catalogController.inputEvent(event);
      break;
#endif
#if INKPLATE_6PLUS || TOUCH_TRIAL
    case Ctrl::SYSTEM:
      devicePages.inputEvent(event);
      break;
    case Ctrl::SETTINGS:
      readerSettings.inputEvent(event);
#endif
    break;
  case Ctrl::NONE:
  case Ctrl::LAST:
    break;
  }
}

auto AppController::goingToDeepSleep() -> void {
  if (nextCtrl != Ctrl::NONE) { launch(); }

  #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
    backLit.turnOff();
    #if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
      eventMgr.parkTouch();
    #endif
    touch_screen.shutdown();
  #endif

  bool bookControllerLeft = false;

  switch (currentCtrl) {
  case Ctrl::DIR:
    booksDirController.leave(true);
    break;
  case Ctrl::BOOK:
    bookController.leave(true);
    bookControllerLeft = true;
    break;
  case Ctrl::PARAM:
    bookParamController.leave(true);
    break;
  case Ctrl::OPTION:
    optionController.leave(true);
    break;
  case Ctrl::TOC:
    tocController.leave(true);
      break;
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
    case Ctrl::CATALOG:
      catalogController.leave(true);
      break;
#endif
#if INKPLATE_6PLUS || TOUCH_TRIAL
    case Ctrl::SYSTEM:
      devicePages.leave(true);
      break;
    case Ctrl::SETTINGS:
      readerSettings.leave(true);
#endif
    break;
  case Ctrl::NONE:
  case Ctrl::LAST:
    break;
  }

  if (!bookControllerLeft) {
    bookController.leave(true);
  }

  appFonts.clear();
}
