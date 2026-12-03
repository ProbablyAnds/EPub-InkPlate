// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#define __BOOK_VIEWER__ 1
#include "viewers/book_viewer.hpp"
#include "controllers/book_controller.hpp"

#include "config.hpp"
#include "fonts.hpp"
#include "utf8.hpp"
#include "helpers/show_load_icon.hpp"
#include "picture_factory.hpp"
#include "viewers/html_interpreter.hpp"
#include "viewers/msg_viewer.hpp"
#include "viewers/screen_bottom.hpp"

#if EPUB_INKPLATE_BUILD
  #include "viewers/battery_viewer.hpp"
#endif

#include "alloc.hpp"
#include "screen.hpp"

#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>

#include "logging.hpp"

using namespace pugi;

#if INKPLATE_6PLUS || TOUCH_TRIAL
namespace {
std::string fitLabel(const char *label, FontPtr &face,int size,int maxWidth) {
  std::string input = label ? label : "";
  int width = 0;
  const char *start = input.c_str(), *at = start;
  for (; *at;) {
    auto [code,next] = UTF8::toUnicode(at,TextTransform::NONE,at == start);
    auto glyph = face->getGlyph(code,size);
    int advance = glyph ? glyph->advance : 0;
    if (width + advance > maxWidth) break;
    width += advance;
    at = next;
  }
  if (!*at) return input;
  // Leave a glyph-width allowance without splitting UTF-8.
  size_t end = at-start;
  auto ellipsis = face->getGlyph(0x2026,size);
  while (end && width + (ellipsis ? ellipsis->advance : 0) > maxWidth) {
    --end;
    while (end && (uint8_t(input[end]) & 0xc0) == 0x80) --end;
    auto [code,unused] = UTF8::toUnicode(start+end,TextTransform::NONE,end == 0);
    if (auto g = face->getGlyph(code,size)) width -= g->advance;
  }
  return input.substr(0,end) + (ellipsis ? "…" : "");
}
std::string chapterName(EPubPtr &epub,const PageId &page) {
  if (!epub->toc && pageLocs.isComputationCompleted()) {
    epub->toc = TOC::Make();
    if (epub->toc && !epub->toc->load(epub)) epub->toc.reset();
  }
  const char *best = nullptr;
  PageId nearest{-1,-1};
  if (epub->toc && epub->toc->isReady()) {
    PageLocs::PageCompare before;
    for (const auto &entry : epub->toc->getEntries()) {
      PageId id = entry.pageId;
      if (id.offset >= 0 && !before(page,id) && !before(id,nearest)) { best=entry.label; nearest=id; }
    }
  }
  if (best) return best;
  auto heading = epub->getCurrentItem().find_node([](pugi::xml_node n) {
    std::string_view name(n.name());
    return name == "h1" || name == "h2" || name == "h3";
  });
  return heading ? heading.text().get() : "";
}
} // namespace
#endif

class BookViewerInterp : public HTMLInterpreter {
  public:
    BookViewerInterp(EPubPtr &the_epub, PagePtr &the_page, DOMPtr &the_dom,
                     Page::ComputeMode the_comp_mode, const EPub::ItemInfo &the_item)
      : HTMLInterpreter(the_epub, the_page, the_dom, the_comp_mode, the_item) {}
    ~BookViewerInterp() {}

  protected:
    auto pageEndProcessing(const Page::Format &fmt) -> bool {
      LOG_D("---- PAGE END ----");
      return true;
    }
};

auto BookViewer::recreatePage(EPubPtr &epub) -> bool {
  page.reset();
  page = Page::Make(epub->getFonts(), epub->getLanguage());
  if (page == nullptr) {
    LOG_E("Unable to allocate a new Page instance");
    return false;
  }
  return true;
}

auto BookViewer::buildPageAt(const PageId &pageId, EPubPtr &epub) -> bool {
  bool built = false;

  #if LINE_POS_TRACING
    if ((pageId.itemrefIndex == LINE_POS_TRACING)) {
      page->setTracing(true);
      LOG_I("buildPageAt(): {} {}", pageId.itemrefIndex, pageId.offset);
    }
  #endif

  FontPtr &font = epub->getFonts().getFont(ScreenBottom::FONT);
  pageBottom    = font->getCharsHeight(ScreenBottom::FONT_SIZE) + 15;
#if INKPLATE_6PLUS || TOUCH_TRIAL
  pageBottom = frameY(86);
#endif

  if (epub->getItemAtIndex(pageId.itemrefIndex)) {

    int16_t idx;

    int8_t  showTitle = 0;
    config.get(Config::Ident::SHOW_TITLE, &showTitle);

    uint16_t page_top             = 0;
    int16_t  title_baseline_offset = 0;

    if (showTitle != 0) {
      FontPtr &title_font   = epub->getFonts().getFont(TITLE_FONT);
      page_top              = title_font->getCharsHeight(TITLE_FONT_SIZE) + 10;
      title_baseline_offset = page_top + title_font->getDescenderHeight(TITLE_FONT_SIZE);
    }

#if INKPLATE_6PLUS || TOUCH_TRIAL
    page_top = frameY(showTitle ? 126 : 30);
    title_baseline_offset = frameY(57);
#endif
    if ((idx = epub->getFonts().getFontIndex("Fontbase", FaceStyle::NORMAL)) == -1) {
      idx = 3;
    }

    Page::Format fmt = {
      .lineHeightFactor = epub->getLineHeightFactor(),
      .fontIndex        = idx,
      .fontSize         = epub->getBookFormatParams()->fontSize,
      .screenLeft       = epub->horizontalInset(),
      .screenRight      = epub->horizontalInset(),
      .screenTop        = page_top,
      .screenBottom     = pageBottom,
    };

    #if EPUB_LINUX_BUILD
      std::this_thread::yield();
    #else
      vTaskDelay(pdMS_TO_TICKS(1));
    #endif

    const PageLocs::PageInfo *page_info = pageLocs.getPageInfo(pageId);

    if (page_info == nullptr) { return false; }

    auto dom    = DOM::Make(epub->getDomPools());
    auto interp = std::make_unique<BookViewerInterp>(epub, page, dom, Page::ComputeMode::DISPLAY,
                                                     epub->getCurrentItemInfo());
    interp->setLimits(pageId.offset, pageId.offset + page_info->size,
                      epub->getBookFormatParams()->showPictures != 0);

    #if DEBUGGING_AID
      interp->setPagesToShowState(PAGE_FROM, PAGE_TO);
      interp->checkPageToShow(pageLocs.getPageNbr(pageId));
    #endif

    xml_node node;

    if ((node = epub->getCurrentItem().child("html").child("body"))) {

      #if LINE_POS_TRACING
        if ((pageId.itemrefIndex == LINE_POS_TRACING)) {
          page->showFmt(fmt, "");
        }
      #endif

      page->start(fmt, epub->getBookFormatParams()->columnCount);

      Page::Format *new_fmt = interp->duplicateFmt(fmt);

      if (interp->buildPagesRecurse(node, *new_fmt, dom->body, 1)) {

        if (page->someDataWaiting()) { page->endParagraph(fmt); }
        built = true;

        fmt.lineHeightFactor = 1.0;
        fmt.fontIndex        = TITLE_FONT;
        fmt.fontSize         = TITLE_FONT_SIZE;
        fmt.fontStyle        = FaceStyle::ITALIC;
        fmt.align            = HAlign::CENTER;

        std::ostringstream ostr;
        if (showTitle != 0) {
#if INKPLATE_6PLUS || TOUCH_TRIAL
          auto &face = epub->getFonts().getFont(SYSTEM_REGULAR_FONT_INDEX);
          auto section = chapterName(epub,pageId);
          auto title = fitLabel(epub->getTitle(),face,8,frameX(section.empty() ? 698 : 425));
          fmt.fontIndex = SYSTEM_REGULAR_FONT_INDEX;
          fmt.fontSize = 8;
          fmt.align = HAlign::LEFT;
          page->putStrAt(title,{frameX(30),uint16_t(title_baseline_offset)},fmt);
          page->putStrAt(title,{uint16_t(frameX(30)+1),uint16_t(title_baseline_offset)},fmt);
          fmt.align = HAlign::RIGHT;
          page->putStrAt(fitLabel(section.c_str(),face,8,frameX(251)),{frameX(728),uint16_t(title_baseline_offset)},fmt);
          page->setRegion({uint16_t(frameX(728)-frameX(30)),1},{frameX(30),frameY(80)});
#else
          auto title = epub->getTitle();
          if (title) page->putStrAt(title,Pos(Page::HORIZONTAL_CENTER,title_baseline_offset),fmt);
#endif
        }
      }
      interp->showStat();
      interp->releaseFmt(new_fmt);
    }

    interp->checkForCompletion();
  }

  #if LINE_POS_TRACING
    page->setTracing(false);
  #endif

  LOG_D("end of buildPageAt()");
  return built;
}

bool BookViewer::displayPage(const PageId &pageId, bool partial) {
  if (!page || !(current_page_id==pageId)) return false;
  // page->putRounded(Dim(Screen::getWidth() - 2, Screen::getHeight() - 2), Pos(1, 1));
#if INKPLATE_6PLUS || TOUCH_TRIAL
  int number = pageLocs.getPageNbr(pageId);
  int total = pageLocs.isComputationCompleted() ? pageLocs.getPageCountOrPercent() : -1;
  Page::Format fmt{.fontIndex=SYSTEM_REGULAR_FONT_INDEX,.fontSize=8,.align=HAlign::LEFT};
  if (number >= 0 && total > 0) {
    page->putStrAt(std::to_string(number+1) + " / " + std::to_string(total),{frameX(30),frameY(985)},fmt);
    int percent = total == 1 ? 100 : (100*number+(total-1)/2)/(total-1);
    fmt.align = HAlign::RIGHT;
    page->putStrAt(std::to_string(percent) + "%",{frameX(728),frameY(985)},fmt);
  }
#else
  ScreenBottom::show(page, pageLocs.getPageNbr(pageId), pageLocs.getPageCountOrPercent());
#endif
  return paintPrepared(partial);
}

bool BookViewer::paintPrepared(bool partial) {
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
  const auto full=screen.completedFullUpdates(),fast=screen.completedPartialUpdates();
#endif
  page->paint(true,partial);
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
  // A no-op paint can leave the result of the preceding waveform in Screen.
  presented=screen.lastUpdateSucceeded() &&
            (screen.completedFullUpdates()!=full || screen.completedPartialUpdates()!=fast);
#else
  presented=true;
#endif
  return presented;
}

bool BookViewer::repaint(const PageId &id, bool partial) {
  if (!presented || !page || !(id == current_page_id)) return false;
  return paintPrepared(partial);
}

auto BookViewer::preparePage(const PageId &pageId, EPubPtr &epub) -> bool {
  presented = false;
  if ((pageId.itemrefIndex < 0) || (pageId.offset < 0)) {
    LOG_W("Ignoring invalid preparePage request: itemref={} offset={}", pageId.itemrefIndex,
          pageId.offset);
    return false;
  }

  if (!recreatePage(epub)) { return false; }

  current_page_id = pageId;

  return buildPageAt(pageId, epub);
}

bool BookViewer::paintCover(EPubPtr &epub) {
  const char *name = epub->getCoverFilename();
  if (!name || !*name || !recreatePage(epub)) return false;
  HimemString file(name);
  auto picture = epub->getPicture(file, true);
  if (!picture || !picture->getDim().width || !picture->getDim().height || !page->showCover(picture)) return false;
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
  return screen.lastUpdateSucceeded();
#else
  return true;
#endif
}
