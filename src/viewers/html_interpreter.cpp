// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#include "viewers/html_interpreter.hpp"

#include "config.hpp"
#include "fonts.hpp"
#include "screen.hpp"

#include "helpers/show_load_icon.hpp"
#include "controllers/event_mgr.hpp"

void HTMLInterpreter::LegacyProbe::image(int32_t canonicalOffset,int64_t oldWidth,int newWidth) {
  if (translated >= 0) return;
  const int64_t start = canonicalOffset + difference;
  if (target < start) translated = int32_t(target - difference);
  else if (target < start + oldWidth) translated = canonicalOffset;
  else difference += oldWidth - newWidth;
}

bool HTMLInterpreter::translateLegacy(EPubPtr &book, EditionState::Anchor &anchor,bool previousPictures) {
  if (!anchor.offset) return true;
  if (!book || !book->getItemAtIndex(anchor.spine)) return false;
  auto body = book->getCurrentItem().child("html").child("body");
  if (!body) return false;
  auto page = Page::Make(book->getFonts(),book->getLanguage());
  auto dom = DOM::Make(book->getDomPools());
  if (!page || !dom) return false;
  struct SourceWalk final : HTMLInterpreter {
    using HTMLInterpreter::HTMLInterpreter;
    bool pageEndProcessing(const Page::Format &) override { return false; }
  } walk(book,page,dom,Page::ComputeMode::MOVE,book->getCurrentItemInfo());
  LegacyProbe probe{anchor.offset};
  walk.legacyProbe = &probe;
  // MOVE traverses the same supported tags, CSS visibility and original UTF-8 bytes without painting.
  walk.setLimits(INT32_MAX,INT32_MAX,previousPictures);
  Page::Format format{.fontSize=book->getBookFormatParams()->fontSize};
  if (!walk.buildPagesRecurse(body,format,dom->body,1) ||
      (probe.translated < 0 && int64_t(probe.target) > walk.currentOffset + probe.difference)) return false;
  int64_t translated = probe.translated >= 0 ? probe.translated : int64_t(probe.target) - probe.difference;
  if (translated < 0 || translated > INT32_MAX) return false;
  anchor.offset = int32_t(translated);
  return true;
}

// MemoryPool<Page::Format> HTMLInterpreter::fmtPool;

// This method process a single xml node and recurse for the associated children.
// The method calls the pageEndProcessing() method when it reachs the end of the page as
// defined by the endOffset variable, or when the page class indicated that the page
// is full (through the page_full() method or false value returned by some of its methods).
//
// This method is used both to compute the pages location, size, and offsets, but also
// to display a single page on screen.
//
// Before this method can be called, the setLimits() method must be called to set
// proper control variables that will impact the method results.
//
// For pages location computation the limits must be 0 (beginning of the html file) and
// 999999 (infinite end of the html file).
//
// For single page output on screen, the limits must be set to the offset of the first
// location in file to show on screen, and to the last offset for that page.
//
// The offsets are not character indexes in the html file, but internal computation of the location,
// depending on the kind of tag encountered and the strings of characters present in each
// block to be displayed (paragraphs, headers, etc.)

auto HTMLInterpreter::buildPagesRecurse(xml_node node, Page::Format &fmt, DOM::Node *domNode,
                                        int16_t level) -> bool {
  if (level > maxLevel) { maxLevel = level; }

  if (level > 50) {
    LOG_E("Too many nested tag levels (max: 50).");
    return true;
  }

  if (node == nullptr) { return false; }
  if (atEndOfPageOffset()) { return true; }

  (void)checkIfStarted();

  std::string         pictureFilename;
  bool                imageNode = false;
  const char *        alternate = "";
  const char *        name;
  const char *        str           = nullptr;
  DOM::Node *         domCurrentNode = domNode;
  DOM::Tags::iterator tagIt = DOM::tags.end();

  // xml node without a tag name are internal data to be processed as string of chars
  bool namedElement = *(name = node.name()) != 0;

  if (namedElement) {

    xml_attribute attr;

    if ((page->getComputeMode() == Page::ComputeMode::LOCATION) && epub->toc->thereIsSomeIds() &&
        (attr = node.attribute("id"))) {
      std::string id = attr.value();
      epub->toc->set(id, currentOffset);
    }

    if (node.attribute("hidden")) { return true; }

    // Do it only if we are now in the current page content

    fmt.display      = Display::INLINE;
    fmt.marginBottom = 0;
    fmt.marginLeft   = 0;
    fmt.marginRight  = 0;
    fmt.marginTop    = 0;

    if ((tagIt = DOM::tags.find(name)) != DOM::tags.end()) {

      if (tagIt->second != DOM::Tag::BODY) {
        domCurrentNode = dom->addChild(domNode, tagIt->second);
        if (domCurrentNode == nullptr) {
          // OOM while creating a DOM node: keep parent context to continue parsing.
          domCurrentNode = domNode;
        }
      } else {
        domCurrentNode = dom->body;
      }
      if (domCurrentNode != nullptr) {
        if ((attr = node.attribute("id"))) { domCurrentNode->addId(attr.value()); }
        if ((attr = node.attribute("class"))) { domCurrentNode->addClasses(attr.value()); }
      }

      switch (tagIt->second) {
      case DOM::Tag::A:
      case DOM::Tag::BODY:
      case DOM::Tag::SPAN:
        break;

          case DOM::Tag::IMG:
          case DOM::Tag::IMAGE:
            imageNode = true;
            alternate = node.attribute("alt").value();
            if (showPictures) {
              if (tagIt->second == DOM::Tag::IMG) pictureFilename = node.attribute("src").value();
              else {
                pictureFilename = node.attribute("href").value();
                if (pictureFilename.empty()) pictureFilename = node.attribute("xlink:href").value();
              }
            }
            break;

          case DOM::Tag::PRE:
            fmt.pre     = true;
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::BLOCKQUOTE:
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::LI:
          case DOM::Tag::DIV:
          case DOM::Tag::P:
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::BREAK:
            if (started) {
              showState("Line Break", fmt);
              if (!page->lineBreak(fmt)) {
                // At the end of the page
                if (!pageEndProcessing(fmt)) { return false; }
                if (atEndOfPageOffset()) { return true; }
                page->lineBreak(fmt);
              }
            }
            ++currentOffset;
            break;

          case DOM::Tag::B:
          case DOM::Tag::STRONG: {
            FaceStyle style = fmt.fontStyle;
            if (style == FaceStyle::NORMAL) {
              style = FaceStyle::BOLD;
            }
            else if (style == FaceStyle::ITALIC) {
              style = FaceStyle::BOLD_ITALIC;
            }
            page->resetFontIndex(fmt, style);
          } break;

          case DOM::Tag::I:
          case DOM::Tag::EM: {
            FaceStyle style = fmt.fontStyle;
            if (style == FaceStyle::NORMAL) {
              style = FaceStyle::ITALIC;
            }
            else if (style == FaceStyle::BOLD) {
              style = FaceStyle::BOLD_ITALIC;
            }
            page->resetFontIndex(fmt, style);
          } break;

          case DOM::Tag::H1:
            fmt.fontSize = 1.25 * fmt.fontSize;
            // fmt.lineHeightFactor = 1.25 * fmt.lineHeightFactor;
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::H2:
            fmt.fontSize = 1.1 * fmt.fontSize;
            // fmt.lineHeightFactor = 1.1 * fmt.lineHeightFactor;
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::H3:
            fmt.fontSize = 1.05 * fmt.fontSize;
            // fmt.lineHeightFactor = 1.05 * fmt.lineHeightFactor;
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::H4:
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::H5:
            fmt.fontSize = 0.8 * fmt.fontSize;
            // fmt.lineHeightFactor = 0.8 * fmt.lineHeightFactor;
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::H6:
            fmt.fontSize = 0.7 * fmt.fontSize;
            // fmt.lineHeightFactor = 0.7 * fmt.lineHeightFactor;
            fmt.display = Display::BLOCK;
            break;

          case DOM::Tag::SUB:
            fmt.fontSize      = 0.75 * fmt.fontSize;
            fmt.verticalAlign = 5;
            break;

          case DOM::Tag::SUP:
            fmt.fontSize      = 0.75 * fmt.fontSize;
            fmt.verticalAlign = -5;
            break;

          case DOM::Tag::TABLE:
          case DOM::Tag::COLGROUP:
          case DOM::Tag::TR:
          case DOM::Tag::TD:
          case DOM::Tag::TH:
          case DOM::Tag::TFOOT:
          case DOM::Tag::THEAD:
          case DOM::Tag::COL:
          case DOM::Tag::CAPTION:
          case DOM::Tag::TBODY:
            // For now, we do not support tables, so we just ignore the content of the
            // table tags and do not display them. We set the display to NONE, but we still process the
            // content of the table tags to compute the page offsets properly.
            fmt.display = Display::NONE;
            break;

          case DOM::Tag::NONE:
          case DOM::Tag::ANY:
          case DOM::Tag::FONT_FACE:
          case DOM::Tag::PAGE:
            return true;
      }

      // if a 'style' attribute is present, parse it's content as it will be used
      // in the processing of the tag's format styling

      CSSPtr elementCss = nullptr;
      if ((attr = node.attribute("style"))) {
        const char *buffer = attr.value();
        elementCss =
          CSS::Make("ELEMENT", tagIt->second, buffer, strlen(buffer), 99, epub->getCssPools());
      }

      // Adjust the tag's format styling (the fmt struct) using both the current
      // DOM, the overall item css, and the element css data.
      page->adjustFormat(domCurrentNode, fmt, elementCss,
                         itemInfo.css); // Adjust format from element attributes

      if (started) { showState(name, fmt, domCurrentNode /*, elementCss*/); } // For debugging
    }

    if (fmt.display == Display::NONE) {
      if (legacyProbe && imageNode) {
        const bool svg = tagIt->second == DOM::Tag::IMAGE;
        bool oldToken = showPictures ? !node.attribute(svg ? "xlink:href" : "src") : (!svg && !node.attribute("alt"));
        legacyProbe->image(currentOffset,oldToken ? 1 : 0,0);
      }
      return true;
    }
    if (tagIt != DOM::tags.end() && tagIt->second == DOM::Tag::BODY) {
      if (epub->getBookFormatParams()->useFontsInBook == 0) {
        fmt.fontSize = epub->getBookFormatParams()->fontSize;
        // fmt.fontIndex = ;
      }
    }

    if (started && (fmt.display == Display::BLOCK)) {

      int8_t iter = 5; // Allow for a paragraph taking at most 5 pages
      while ((iter-- > 0) && page->someDataWaiting()) {
        showState("==> End Paragraph 1 <==", fmt);
        if (!page->endParagraph(fmt)) {
          if (!pageEndProcessing(fmt)) { return false; }
          if (atEndOfPageOffset()) { return true; }
          page->endParagraph(fmt);
        }
      }

      showState("==> New Paragraph 1 <==", fmt);
      if (!page->newParagraph(fmt)) {
        if (!pageEndProcessing(fmt)) { return false; }
        if (atEndOfPageOffset()) { return true; }
        page->newParagraph(fmt);
      }
    }
  } else {
    // We look now at the node content and prepare the glyphs to be put on a page.
    str = fmt.pre ? node.text().get() : node.value();
  }

  if (atEndOfPageOffset()) { return true; }

  if (imageNode) {
    if (legacyProbe) {
      int64_t oldWidth = 1;
      if (!showPictures) {
        if (tagIt->second == DOM::Tag::IMAGE) oldWidth = 0;
        else if (node.attribute("alt")) oldWidth = std::strlen(alternate);
      }
      legacyProbe->image(currentOffset,oldWidth,1);
    }
    // Images occupy one source token even when hidden, missing, or represented by alternate text.
    // A caption is presentation, so changing the illustration preference cannot move later text.
    if (checkIfStarted() && !atEndOfPageOffset()) {
      bool drawn = false;
      if (!pictureFilename.empty()) {
        HimemString fname = itemInfo.filePath;
        fname.append(pictureFilename);
        const bool display = page->getComputeMode() == Page::ComputeMode::DISPLAY;
        auto pict = epub->getPicture(fname, display);
        if (pict) {
          bool added;
          std::tie(added,pict) = page->addPicture(std::move(pict), fmt);
          if (!added && page->isFull()) {
            if (!pageEndProcessing(fmt)) return false;
            if (atEndOfPageOffset()) return true;
            std::tie(added,pict) = page->addPicture(std::move(pict), fmt);
          }
          drawn = added;
        }
      }
      if (!drawn && (*alternate || showPictures)) {
        std::string caption = *alternate ? alternate : "Image unavailable";
        if (caption.size() > 96) {
          size_t end = 96;
          while (end && (uint8_t(caption[end]) & 0xc0) == 0x80) --end;
          caption.resize(end);
        }
        page->addText(caption, fmt);
      }
    }
    ++currentOffset;
  }

  if (namedElement) { // The element possesses a tag
    // Here we recurse on each child of the currernt tag.
    ++currentOffset;
    xml_node sub = node.first_child();
    while (sub != nullptr) {
      if (page->isFull() && !pageEndProcessing(fmt)) { return false; }
      if (atEndOfPageOffset()) { break; }
      Page::Format *newFmt = duplicateFmt(fmt);
      if (!buildPagesRecurse(sub, *newFmt, domCurrentNode, level + 1)) {
        releaseFmt(newFmt);
        if (page->isFull() && !pageEndProcessing(fmt)) { return false; }
        if (atEndOfPageOffset()) { break; }
        return false;
      }
      releaseFmt(newFmt);
      sub = sub.next_sibling();
    }

    // The sub-nodes have been processed. Complete the block if not Inline and check
    // for remaining data if it's the head of the hierarchy ('body' tag)
    if (checkIfStarted()) {
      if (fmt.display == Display::BLOCK) {
        if ((currentOffset != startOffset) || page->someDataWaiting()) {
          showState("==> End Paragraph 2 <==", fmt);
          page->endParagraph(fmt);
          showState("==> After End Paragraph 2 <==", fmt);
        }
      }

      // In case that we are at the end of an html file and there remains
      // characters in the page pipeline, to get them out on the page...
      if ((tagIt != DOM::tags.end()) && (tagIt->second == DOM::Tag::BODY)) {
        int8_t iter = 5; // limit of 5 pages for a single paragraph...
        // Loop until the complete paragraph has been processed
        while ((iter-- > 0) && page->someDataWaiting()) {
          showState("==> End Paragraph 3 <==", fmt);
          if (!page->endParagraph(fmt)) {
            // The paragraph may not have been completly rendered. This means
            // that we found the end of a page
            if (!pageEndProcessing(fmt)) { return false; }
            page->endParagraph(fmt);
          }
        }
      }
    }
  }

  if (str != nullptr) {
    int32_t size;

    if (currentOffset + (size = strlen(str)) <= startOffset) {
      // As we move from the beginning of a file, we bypass everything that is there before
      // the start of the page offset
      currentOffset += size;
    } else {
      showState("==> STR <==", fmt);


      bool toBeStarted = !checkIfStarted();

      while (*str) {

        if (uint8_t(*str) <= ' ') {
          if (checkIfStarted()) {
            if (toBeStarted) {
              toBeStarted = false;
              page->newParagraph(fmt, true);
            }
            if ((*str == ' ') || (!fmt.pre && (*str == '\n'))) {
              if ((fmt.trim = !fmt.pre)) { // white spaces will be trimmed at the beginning and
                                           // the end of a line
                // get rid of multiple spaces in a row (if not pre)
                do {
                  ++str;
                  ++currentOffset;
                } while ((*str == ' ') || (*str == '\n'));
                --str;
                --currentOffset;
              }
              if (!page->addChar(" ", fmt)) {
                // Unable to add the character... the page must be full
                if (!pageEndProcessing(fmt)) { return false; }
                if (atEndOfPageOffset()) {
                  page->breakParagraph(fmt);
                  return true;
                }
                // We are at the beginning of a new page. We skip white spaces
                showState("==> New Paragraph 2 <==", fmt);
                page->newParagraph(fmt, true);
              }
            } else if (fmt.pre && (*str == '\n')) {
              if (!page->lineBreak(fmt, 30)) {
                if (!pageEndProcessing(fmt)) { return false; }
                if (atEndOfPageOffset()) { return true; }
              }
            }
          }
          ++str;
          ++currentOffset; // Not an UTF-8, so it's ok...
        } else {
          const char *w = str;
          int32_t     count = 0;
          while (uint8_t(*str) > ' ') {
            ++str;
            ++count;
          }

          if (!started && ((currentOffset + count) > startOffset)) {
            w += (startOffset - currentOffset);
            count -= (startOffset - currentOffset);
            currentOffset = startOffset;
          }

          if (checkIfStarted()) {
            if (toBeStarted) {
              toBeStarted = false;
              page->newParagraph(fmt, true);
            }

            std::string word(w, count);

            #if EPUB_INKPLATE_BUILD && (LOG_LOCAL_LEVEL == ESP_LOG_VERBOSE)
              static bool first = true;
              if (first) {
                LOG_D("before page->addWord()");
                ESP::show_heaps_info();
              }
            #endif

            // addWord() returns nullptr if the whole word was
            // added to the page, or a pointer inside the word if
            // a part of it or none of it was entered.
            if ((w = page->addWord(word.c_str(), fmt)) != nullptr) {
              currentOffset += (w - word.c_str());
              if (!pageEndProcessing(fmt)) { return false; }
              if (atEndOfPageOffset()) {
                page->breakParagraph(fmt);
                return true;
              }
              showState("==> New Paragraph 3 <==", fmt);
              page->newParagraph(fmt, true);
              showState("==> After New Paragraph 3 <==", fmt);
              if (w != word.c_str()) { word = word.erase(0, w - word.c_str()); }
              w = page->addWord(word.c_str(), fmt);
              currentOffset += (w == nullptr) ? word.size() : w - word.c_str();
            } else {
              currentOffset += count;
            }
          } else {
            currentOffset += count;
          }
        }

        if (atEndOfPageOffset()) {
          if (*str) {
            showState("==> Before Break Paragraph 1 <==", fmt);
            page->breakParagraph(fmt);
            showState("==> After Break Paragraph 1 <==", fmt);
          }
          break;
        }
      }
    }
  }

  return true;
}
