#pragma once

#include "viewers/page.hpp"
#include "screen.hpp"
#include "utf8.hpp"

namespace TouchControls {
constexpr uint16_t ROW = 72;

inline void button(Page &page, unsigned column, unsigned columns, uint16_t y, const char *label) {
  const unsigned x = column * Screen::getWidth() / columns;
  const unsigned end = (column + 1) * Screen::getWidth() / columns;
  Page::Format fmt{.fontSize = 9, .align = HAlign::CENTER};
  while (fmt.fontSize > 6 && appFonts.getFont(fmt.fontIndex)->getASCIISize(label, fmt.fontSize).width > end - x - 12)
    --fmt.fontSize;
  page.putRounded(Dim(end - x - 8, ROW - 8), Pos(x + 4, y + 4));
  page.putStrAt(label, Pos((x + end) / 2, y + ROW / 2 + 9), fmt);
}

// Measure the glyphs used by Page::putStrAt rather than assuming ASCII ink widths.
inline void label(Page &page, const std::string &text, int x, int y, int available,
                  int16_t size, int16_t face = SYSTEM_REGULAR_FONT_INDEX) {
  Page::Format fmt{.fontIndex = face, .fontSize = size};
  auto &font = appFonts.getFont(face);
  int width = 0;
  const char *p = text.c_str(), *cut = p;
  auto dots = font->getGlyph('.', size);
  int ellipsis = dots ? 3 * dots->advance : 24;
  while (*p) {
    auto [ch, next] = UTF8::toUnicode(p, fmt.textTransform, p == text.c_str());
    if (auto *glyph = font->getGlyph(ch, size))
      width += glyph->advance;
    if (width <= available - ellipsis)
      cut = next;
    if (width > available) {
      page.putStrAt(std::string(text.c_str(), cut) + "...", Pos(x, y), fmt);
      return;
    }
    p = next;
  }
  page.putStrAt(text, Pos(x, y), fmt);
}
inline void line(Page &page, const std::string &text, uint16_t y, int16_t size = 11) {
  label(page, text, 18, y, Screen::getWidth() - 36, size);
}

constexpr int GUTTER = 26;
constexpr int NAV_Y = 84;
constexpr int RESUME_Y = 168;
constexpr int RESULTS_Y = 190;
constexpr int RESULT_HEIGHT = 96;
inline void rule(Page &page, int y, int thickness = 1) {
  page.setRegion(Dim(Screen::getWidth() - 2 * GUTTER, thickness), Pos(GUTTER, y));
}
inline void heading(Page &page, const char *title, const std::string &detail = {}) {
  int available = Screen::getWidth() - 2 * GUTTER;
  if (!detail.empty()) {
    Page::Format fmt{.fontSize = 10, .align = HAlign::RIGHT};
    page.putStrAt(detail, Pos(Screen::getWidth() - GUTTER, 60), fmt);
    available -= appFonts.getFont(fmt.fontIndex)->getASCIISize(detail.c_str(), fmt.fontSize).width + 18;
  }
  label(page, title, GUTTER, 64, available, 21);
  rule(page, 78, 2);
}
// Equal-width targets share one baseline. A thick inset rule marks the primary action.
inline void action(Page &page, int column, int columns, int y, const char *text, bool primary = false) {
  const int w = Screen::getWidth();
  const int x = column * w / columns, right = (column + 1) * w / columns;
  const int leftInset = column ? 5 : GUTTER, rightInset = column + 1 == columns ? GUTTER : 5;
  const int width = right - x - leftInset - rightInset;
  Page::Format fmt{.fontSize = 11, .align = HAlign::CENTER};
  while (fmt.fontSize > 8 &&
         appFonts.getFont(fmt.fontIndex)->getASCIISize(text, fmt.fontSize).width > width - 12)
    --fmt.fontSize;
  page.putRounded(Dim(width, ROW - 14), Pos(x + leftInset, y + 6));
  page.putStrAt(text, Pos(x + leftInset + width / 2, y + ROW / 2 + 9), fmt);
  if (primary)
    page.setRegion(Dim(width - 22, 3), Pos(x + leftInset + 11, y + ROW - 12));
}
} // namespace TouchControls
