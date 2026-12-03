// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#pragma once

#include "global.hpp"
#include "screen.hpp"
#include "himem.hpp"

#include <unordered_map>

#if EPUB_LINUX_BUILD
#else
  #include "freertos/FreeRTOS.h"
  #include "freertos/semphr.h"
  #include "freertos/task.h"
#endif

#include "fonts.hpp"
#include "models/css.hpp"
#include "models/dom.hpp"
#include "models/epub.hpp"
#include "models/page_locs.hpp"
#include "pugixml.hpp"
#include "viewers/page.hpp"

using namespace pugi;

using BookViewerPtr = HimemUniquePtr<class BookViewer>;

class BookViewer {
  public:
    static constexpr char const *TAG = "BookViewer";

  private:
    BookViewer(Fonts &fonts, const char *language) : page(Page::Make(fonts, language)) {};

    uint16_t pageBottom;
    PageId current_page_id{ -1, -1 };
    bool presented{};

    PagePtr page{ nullptr };

    auto recreatePage(EPubPtr &epub) -> bool;
    auto buildPageAt(const PageId &pageId, EPubPtr &epub) -> bool;
    bool paintPrepared(bool partial);

    struct PageEnd {
      bool operator()(Page::Format &fmt) const { return false; }
    };

  public:
    template <typename T, typename ... Args>
    requires(!std::is_array_v<T>)
    friend HimemUniquePtr<T> makeUniqueHimem(Args &&... args);

    static inline auto Make(Fonts &fonts, const char *language) { return makeUniqueHimem<BookViewer>(fonts, language); }

    ~BookViewer() = default;

    /**
     * @brief Prepare a page for display.
     *
     * @param pageId The ID of the page to prepare.
     * @param epub The EPUB instance.
     * @return true if the page was successfully prepared but not displayed, false otherwise.
     * This can happen if the page is a cover page or if there was an error preparing the page.
     */
    auto preparePage(const PageId &pageId, EPubPtr &epub) -> bool;
    bool paintCover(EPubPtr &epub);

    /**
     * @brief Display a prepared page.
     *
     * This function assumes that the page has already been prepared using preparePage().
     * It will handle the actual rendering of the page on the screen.
     * If the page was not prepared or if there was an error during preparation,
     * this function may not display anything or may display an error message.
     */
    bool displayPage(const PageId &pageId, bool partial = false);
    bool repaint(const PageId &pageId, bool partial);
    bool hasPresentedPage() const { return presented; }


    static uint16_t frameY(int y) { return (int32_t(Screen::getHeight())*y + 512)/1024; }
    static uint16_t frameX(int x) { return (int32_t(Screen::getWidth())*x + 379)/758; }
    static constexpr int16_t TITLE_FONT      = 2;
    static constexpr int16_t TITLE_FONT_SIZE = 8;
};
