// Copyright (c) 2020 Guy Turcotte
// MIT License. Look at file licenses.txt for details.
#include "viewers/keyboard_viewer.hpp"

#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || TOUCH_TRIAL
#include "viewers/touch_controls.hpp"
#include <cstring>
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "viewers/reader_shell.hpp"
#endif

const char *KeyboardViewer::row(unsigned i) const {
  static constexpr const char *rows[][3] = {
    {"qwertyuiop", "asdfghjkl", "zxcvbnm"},
    {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"},
    {"1234567890", "-/:;()$&@\"", ".,?!'"},
    {"[]{}#%^*+=", "_\\|~<>`@&", ",.;!?"},
    {"áàâäãåæçéè", "êëíìîïñóò", "ôöõøúùûüýÿ"},
    {"ÁÀÂÄÃÅÆÇÉÈ", "ÊËÍÌÎÏÑÓÒ", "ÔÖÕØÚÙÛÜÝŸ"},
  };
  return rows[static_cast<unsigned>(layout)][i];
}

unsigned KeyboardViewer::keyCount(unsigned i) const {
  unsigned n=0;
  for (auto p=row(i); *p;) {
    p=UTF8::toUnicode(p,TextTransform::NONE,false).second;
    ++n;
  }
  return n;
}
std::string KeyboardViewer::key(unsigned i,unsigned column) const {
  auto p=row(i);
  while(column--) p=UTF8::toUnicode(p,TextTransform::NONE,false).second;
  return std::string(p,UTF8::toUnicode(p,TextTransform::NONE,false).second);
}
void KeyboardViewer::begin(const char *title, const std::string &initial, size_t limit, bool hide,Preview renderPreview) {
  prompt = title;
  maxBytes = limit;
  std::string next=initial.substr(0,limit);
  if(next.size()<initial.size()) {
    size_t boundary=next.size();
    while(boundary && (static_cast<unsigned char>(initial[boundary])&0xc0)==0x80) --boundary;
    next.resize(boundary);
  }
  clear();value=std::move(next);revealed=false;
  masked = hide;
  layout = Layout::LOWER;
#if INKPLATE_6PLUS || TOUCH_TRIAL
  preview=renderPreview;expanded=false;cleared=false;compactDraft.clear();
  if(prompt=="Jump to page or percent") layout=Layout::NUMBERS;
#endif
  lastKeyRow = lastKeyCol = -1;
  show();
}

void KeyboardViewer::paintValue(Page &page) const {
  using namespace TouchControls;
  const int w=Screen::getWidth();
  const bool search=prompt=="Find by title or author";
  const int baseline=search?194*Screen::getHeight()/1024:164;
  page.clearRegion(Dim(w - 2 * GUTTER, 80), Pos(GUTTER, baseline - 61));
  std::string display;
  if(masked && !revealed) {
    for(auto at=value.c_str();*at;at=UTF8::toUnicode(at,TextTransform::NONE,false).second) display+='*';
  } else display=value;
  auto &font = appFonts.getFont(SYSTEM_REGULAR_FONT_INDEX);
  int width = 0;
  const char *p = display.data(), *visible = p;
  while (*p) {
    auto [ch, next] = UTF8::toUnicode(p, TextTransform::NONE, p == display.data());
    if (auto glyph = font->getGlyph(ch, 15))
      width += glyph->advance;
    p = next;
  }
  while (width > w - 2 * GUTTER - 16 && *visible) {
    auto [ch, next] = UTF8::toUnicode(visible, TextTransform::NONE, visible == display.data());
    if (auto glyph = font->getGlyph(ch, 15))
      width -= glyph->advance;
    visible = next;
  }
  page.putStrAt(visible, Pos(GUTTER + 4, baseline), Page::Format{.fontSize = 15});
  page.setRegion(Dim(2, 32), Pos(GUTTER + 7 + width, baseline - 29));
#if INKPLATE_6PLUS || TOUCH_TRIAL
  if(search) ReaderShell::box(page,28,146,702,78);
  else
#endif
  rule(page, baseline + 16, 2);
}

void KeyboardViewer::show() const {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  nativeView(); return;
#endif
  using namespace TouchControls;
  auto page = Page::Make(appFonts);
  page->start(Page::Format{});
#if INKPLATE_6PLUS || TOUCH_TRIAL
  if(prompt=="Find by title or author") {
    ReaderShell::button(*page,"‹ Back",28,30,112,75);
    ReaderShell::center(*page,"Search",412,78,12); ReaderShell::rule(*page,28,122,702);
  } else
#endif
  heading(*page,prompt.c_str());
  paintValue(*page);
  const int w = Screen::getWidth();
  uint16_t y = Screen::getHeight() - 5 * ROW;
  if(y>=ROW) {
    action(*page,0,2,y-ROW,layout==Layout::ACCENTS||layout==Layout::ACCENTS_UPPER?"ABC":"Accents");
    if(masked) action(*page,1,2,y-ROW,revealed?"Hide password":"Reveal password");
  }
  for (unsigned i = 0; i < 3; ++i, y += ROW) {
    const int count=keyCount(i);
    for (int j = 0; j < count; ++j) {
      const int x = j * w / count, end = (j + 1) * w / count;
      const std::string valueKey=key(i,j);
      page->putRounded(Dim(end - x - 6, ROW - 10), Pos(x + 3, y + 4));
      page->putStrAt(valueKey, Pos((x + end) / 2, y + ROW / 2 + 12),
                     Page::Format{.fontSize = 14, .align = HAlign::CENTER});
    }
  }
  const bool letters=layout==Layout::LOWER || layout==Layout::UPPER || layout==Layout::ACCENTS || layout==Layout::ACCENTS_UPPER;
  action(*page, 0, 4, y, letters ? "Shift" : "Symbols",
         layout == Layout::UPPER || layout == Layout::SYMBOLS);
  action(*page, 1, 4, y, letters ? "123" : "ABC");
  action(*page, 2, 4, y, "Space");
  action(*page, 3, 4, y, "Delete");
  action(*page, 0, 3, y + ROW, "Back");
  action(*page, 1, 3, y + ROW, "Clear");
  action(*page, 2, 3, y + ROW, prompt == "Find by title or author" ? "Find" : "Done", true);
  page->paint();
}

KeyboardViewer::Result KeyboardViewer::inputEvent(const EventMgr::Event &event) {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  return nativeInput(event);
#endif
  using namespace TouchControls;
  const int top = Screen::getHeight() - 5 * ROW;
  if(event.kind==EventMgr::EventKind::TAP && event.y>=top-ROW && event.y<top) {
    if(event.x<Screen::getWidth()/2) {
      layout=layout==Layout::ACCENTS||layout==Layout::ACCENTS_UPPER?Layout::LOWER:Layout::ACCENTS;
      lastKeyRow=lastKeyCol=-1;
    } else if(masked) revealed=!revealed;
    else return Result::EDITING;
    show();return Result::EDITING;
  }
  if (event.kind != EventMgr::EventKind::TAP || event.y < top || event.y >= Screen::getHeight() ||
      event.x >= Screen::getWidth())
    return Result::EDITING;
  const int r = (event.y - top) / ROW;
  const auto col = [&](unsigned count) { return event.x * count / Screen::getWidth(); };
  const auto previousLayout = layout;
  if (r < 3) {
    auto added=key(r,col(keyCount(r)));
    if(value.size()+added.size()<=maxBytes) value+=added;
  } else if (r == 3) {
    switch (col(4)) {
    case 0:
      switch (layout) {
      case Layout::LOWER:
        layout = Layout::UPPER;
        break;
      case Layout::UPPER:
        layout = Layout::LOWER;
        break;
      case Layout::ACCENTS: layout=Layout::ACCENTS_UPPER;break;
      case Layout::ACCENTS_UPPER: layout=Layout::ACCENTS;break;
      case Layout::NUMBERS:
        layout = Layout::SYMBOLS;
        break;
      case Layout::SYMBOLS:
        layout = Layout::NUMBERS;
        break;
      }
      break;
    case 1:
      layout = layout == Layout::LOWER || layout == Layout::UPPER ? Layout::NUMBERS : Layout::LOWER;
      break;
    case 2:
      if (value.size() < maxBytes)
        value += ' ';
      break;
    case 3:
      if (!value.empty()) {
        size_t last = value.size() - 1;
        while (last && (static_cast<unsigned char>(value[last]) & 0xc0) == 0x80)
          --last;
        value.erase(last);
      }
      break;
    }
  } else {
    switch (col(3)) {
    case 0:
      clear();revealed=false;return Result::CANCELLED;
    case 1:
      clear();
      break;
    case 2:
      revealed=false;return Result::ACCEPTED;
    }
  }
  if (layout != previousLayout) {
    lastKeyRow = lastKeyCol = -1;
    show();
  } else {
    // A character edit only repaints the value and the last touched key. This
    // preserves the keyboard framebuffer and avoids rebuilding every key glyph.
    auto page = Page::Make(appFonts);
    page->start(Page::Format{});
    paintValue(*page);
    auto mark = [&](int rowIndex, int column, bool erase) {
      if (rowIndex < 0 || masked)
        return;
      const int count = keyCount(rowIndex), w = Screen::getWidth();
      const int x = column * w / count + 10, end = (column + 1) * w / count - 10;
      Pos pos(x, top + rowIndex * ROW + ROW - 11);
      if (erase)
        page->clearRegion(Dim(end - x, 3), pos);
      else
        page->setRegion(Dim(end - x, 3), pos);
    };
    mark(lastKeyRow, lastKeyCol, true);
    lastKeyRow = r < 3 ? r : -1;
    if (lastKeyRow >= 0) {
      lastKeyCol = col(keyCount(r));
      mark(lastKeyRow, lastKeyCol, false);
    }
    page->paint(false);
  }
  return Result::EDITING;
}
#if INKPLATE_6PLUS || TOUCH_TRIAL
namespace {
using namespace ReaderShell;
constexpr int pitch=68;
int keyLeft(int count) {return (758-count*pitch)/2;}
}
void KeyboardViewer::nativeValue(Page &page) const {
  using namespace ReaderShell;
  int top=compactSearch()?146:186;
  page.clearRegion(Dim(x(700),y(74)),Pos(x(29),y(top+2)));
  box(page,28,top,702,78);
  std::string display;
  for(auto at=value.c_str();*at;) {
    auto [cp,next]=UTF8::toUnicode(at,TextTransform::NONE,false);
    if(masked && !revealed) display+='*';
    else display.append(at,next);
    at=next;
  }
  int width=0;
  auto &font=appFonts.getFont(SYSTEM_REGULAR_FONT_INDEX);
  for(auto at=display.c_str();*at;) {
    auto [cp,next]=UTF8::toUnicode(at,TextTransform::NONE,false);at=next;
    if(auto glyph=font->getGlyph(cp,11)) width+=glyph->advance;
  }
  const char *visible=display.c_str();
  while(width>x(663) && *visible) {
    auto [cp,next]=UTF8::toUnicode(visible,TextTransform::NONE,false);visible=next;
    if(auto glyph=font->getGlyph(cp,11)) width-=glyph->advance;
  }
  page.putStrAt(visible,Pos(x(48),y(top+50)),Page::Format{.fontSize=11});
  page.setRegion(Dim(2,y(29)),Pos(x(49)+width,y(top+24)));
  if(masked) std::fill(display.begin(),display.end(),'\0');
}
void KeyboardViewer::nativeView() const {
  using namespace ReaderShell;
  bool compact=compactSearch();
  auto p=Page::Make(appFonts);p->start(Page::Format{});
  if(compact) {
    button(*p,"‹ Back",28,30,112,75);center(*p,"Search",412,78,12);rule(*p,28,122,702);
  } else {
    status(*p);icon(*p,ReaderIcons::previous,54,92);ReaderShell::text(*p,"Keyboard",87,108,644,16);
    ReaderShell::text(*p,prompt,28,170,702,11);
    if(masked) button(*p,revealed?"Hide":"Show / hide",28,282,702,76);
    const bool number=layout==Layout::NUMBERS||layout==Layout::SYMBOLS;
    const bool accented=layout==Layout::ACCENTS||layout==Layout::ACCENTS_UPPER;
    button(*p,"ABC",28,372,228,75,!number&&!accented);
    button(*p,"123 / #",264,372,229,75,number);
    button(*p,"Àé",501,372,229,75,accented);
  }
  nativeValue(*p);
  if(compact && preview) preview(*p,value);
  for(int r=0;r<3;++r) {
    int n=keyCount(r),left=keyLeft(n),top=(compact?583:464)+r*(compact?84:76);
    for(int i=0;i<n;++i) {
      auto label=key(r,i);
      if(layout==Layout::LOWER && label.size()==1) label[0]=char(std::toupper((unsigned char)label[0]));
      button(*p,label,left+i*pitch,top,pitch-4,compact?76:68);
    }
  }
  if(compact) {
    button(*p,"Space",28,835,308,75);box(*p,342,835,309,75);icon(*p,ReaderIcons::backspace,496,873);
    button(*p,"Done",656,835,74,75);
    button(*p,"Symbols / accents",28,919,623,76);button(*p,"Clear",656,919,74,76);
  } else {
    button(*p,"Shift",28,692,64,70,layout==Layout::UPPER||layout==Layout::ACCENTS_UPPER||layout==Layout::SYMBOLS);
    button(*p,"Space",98,692,486,70);box(*p,591,692,62,70);icon(*p,ReaderIcons::backspace,622,727);
    button(*p,"Clear",659,692,71,70);
    button(*p,"Cancel",28,924,345,75);button(*p,"Done",384,924,346,75,true);
  }
  p->paint();
}
KeyboardViewer::Result KeyboardViewer::nativeInput(const EventMgr::Event &event) {
  using namespace ReaderShell;
  cleared=false;
  if(event.kind!=EventMgr::EventKind::TAP) return Result::EDITING;
  const bool compact=compactSearch();
  int px=designX(event.x),py=designY(event.y);
  auto back=[&]() {
    if(expanded) {value=compactDraft;expanded=false;layout=Layout::LOWER;nativeView();return Result::EDITING;}
    clear();revealed=false;return Result::CANCELLED;
  };
  if(py<123 && px<142) return back();
  if(!compact && masked && py>=277 && py<363) {
    revealed=!revealed;nativeView();return Result::EDITING;
  }
  if(!compact && py>=368 && py<453) {
    if(px<260) layout=Layout::LOWER;
    else if(px<498) layout=layout==Layout::NUMBERS?Layout::SYMBOLS:Layout::NUMBERS;
    else layout=Layout::ACCENTS;
    nativeView();return Result::EDITING;
  }
  const int top=compact?583:464,step=compact?84:76;
  if(py>=top && py<top+step*3) {
    int r=(py-top)/step,n=keyCount(r),left=keyLeft(n);
    if(px<left || px>=left+n*pitch || (px-left)%pitch>=pitch-4 || (py-top)%step>=step-6) return Result::EDITING;
    auto added=key(r,(px-left)/pitch);
    if(value.size()+added.size()<=maxBytes) value+=added;
  } else if(compact && px>=28 && px<730 && py>=919 && py<997) {
    if(px<653) {expanded=true;compactDraft=value;layout=Layout::NUMBERS;nativeView();return Result::EDITING;}
    clear();cleared=true;
  } else if(!compact && py>=922 && py<1001) {
    if(px<379) return back();
    if(expanded) {expanded=false;layout=Layout::LOWER;compactDraft.clear();nativeView();return Result::EDITING;}
    revealed=false;return Result::ACCEPTED;
  } else if(py>=(compact?835:689) && py<(compact?911:765) && px>=28 && px<731) {
    if(!compact && px<95) {
      switch(layout) {
      case Layout::LOWER:layout=Layout::UPPER;break;
      case Layout::UPPER:layout=Layout::LOWER;break;
      case Layout::ACCENTS:layout=Layout::ACCENTS_UPPER;break;
      case Layout::ACCENTS_UPPER:layout=Layout::ACCENTS;break;
      case Layout::NUMBERS:layout=Layout::SYMBOLS;break;
      case Layout::SYMBOLS:layout=Layout::NUMBERS;break;
      }
      nativeView();return Result::EDITING;
    }
    if(px<(compact?339:588)) {if(value.size()<maxBytes) value+=' ';}
    else if(px<655) {
      if(!value.empty()) {
        size_t last=value.size()-1;
        while(last && (static_cast<unsigned char>(value[last])&0xc0)==0x80) --last;
        std::fill(value.begin()+last,value.end(),'\0');value.resize(last);
      }
    } else if(compact) return Result::ACCEPTED;
    else clear();
  } else return Result::EDITING;
  if(cleared) return Result::EDITING;
  auto p=Page::Make(appFonts);p->start(Page::Format{});nativeValue(*p);
  if(compact && preview) preview(*p,value);
  p->paint(false,true);
  return Result::EDITING;
}
#endif
#endif
