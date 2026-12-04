#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "viewers/reader_shell.hpp"
#include "viewers/touch_controls.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/clock.hpp"
#include "controllers/device_pages.hpp"
#include "controllers/reader_settings.hpp"
#include "config.hpp"
#if INKPLATE_6PLUS
#include "helpers/reader_battery.hpp"
#include "helpers/reader_selftest.hpp"
#include "controllers/back_lit.hpp"
#include "controllers/wifi.hpp"
#include "controllers/original_touch.hpp"
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ReaderShell {
int x(int n) { return n * Screen::getWidth() / 758; }
int y(int n) { return n * Screen::getHeight() / 1024; }
int designX(int n) { return n * 758 / Screen::getWidth(); }
int designY(int n) { return n * 1024 / Screen::getHeight(); }

void text(Page &p, const std::string &s, int left, int baseline, int width, int pt) {
  TouchControls::label(p, s, x(left), y(baseline), x(width), pt);
}
void center(Page &p, const std::string &s, int cx, int baseline, int pt) {
  p.putStrAt(s, Pos(x(cx), y(baseline)), Page::Format{.fontSize = int16_t(pt), .align = HAlign::CENTER});
}
void box(Page &p, int left, int top, int w, int h, bool clear) {
  const Dim size(x(left+w)-x(left), y(top+h)-y(top));
  const Pos pos(x(left), y(top));
  if (clear) p.clearRegion(size,pos);
  p.putHighlight(size,pos);
}
void rule(Page &p, int left, int top, int w, int thickness) {
  p.setRegion(Dim(x(w),std::max(1,y(thickness))), Pos(x(left),y(top)));
}
void icon(Page &p, const ReaderIcons::Icon &art, int cx, int cy, bool enabled) {
  const int w = art.width, h = art.height, stride = (w + 7) / 8;
  auto pixels = makeUniqueHimem<uint8_t[]>(w*h);
  if (!pixels) return;
  for (int j=0; j<h; ++j) {
    for (int i=0; i<w; ++i) {
      pixels[j*w+i] = art.rows[j*stride+i/8] & (0x80 >> (i%8)) ? (enabled?0:166) : 255;
    }
  }
  p.putPicture(Picture::Make(Dim(w,h),std::move(pixels)),Pos(x(cx)-w/2,y(cy)-h/2));
}
void button(Page &p, const std::string &s, int left, int top, int w, int h, bool selected) {
  auto &font = appFonts.getFont(SYSTEM_REGULAR_FONT_INDEX);
  const int width = x(left+w)-x(left), height = y(top+h)-y(top);
  int pt = 11, advance = 0;
  do {
    advance = 0;
    for (auto at = s.c_str(); *at;) {
      auto [cp,next] = UTF8::toUnicode(at,TextTransform::NONE,false);
      if (auto g=font->getGlyph(cp,pt)) advance += g->advance;
      at = next;
    }
    if (advance <= width-8 || pt == 7) break;
    --pt;
  } while (true);
  if (!selected) {
    box(p,left,top,w,h);
    p.putStrAt(s,Pos(x(left)+width/2,y(top)+height/2+pt),
               Page::Format{.fontSize=int16_t(pt),.align=HAlign::CENTER});
    return;
  }
  // Compose the real registered face in reverse ink. Keep the temporary bitmap in PSRAM.
  auto pixels=makeUniqueHimem<uint8_t[]>(width*height);
  if (!pixels) return;
  std::fill_n(pixels.get(),width*height,0);
  int pen=(width-advance)/2;
  const bool mono=screen.getPixelResolution()==Screen::PixelResolution::ONE_BIT;
  for (auto at=s.c_str(); *at;) {
    auto [cp,next]=UTF8::toUnicode(at,TextTransform::NONE,false); at=next;
    auto g=font->getGlyph(cp,pt);
    if (!g) continue;
    for (int row=0;row<g->dim.height;++row) {
      int yy=height/2+pt+g->yoff+row;
      if (yy<0 || yy>=height) continue;
      for(int col=0;col<g->dim.width;++col) {
        int xx=pen+g->xoff+col;
        if(xx<0 || xx>=width) continue;
        const auto *bits=g->buffer+row*g->pitch;
        const uint8_t ink=mono ? ((bits[col/8] & (0x80 >> (col%8))) ? 255 : 0) : bits[col];
        if (ink) pixels[yy*width+xx]=ink;
      }
    }
    pen+=g->advance;
  }
  p.putPicture(Picture::Make(Dim(width,height),std::move(pixels)),Pos(x(left),y(top)));
}
void slider(Page &p, int left, int top, int width, int level) {
  const int w=x(width), h=std::max(4,y(16)), radius=h/2;
  if(w<=2*radius) return;
  const int first=radius, last=w-1-radius;
  const int thumb=first+((last-first)*std::clamp(level,0,63)+31)/63;
  auto pixels=makeUniqueHimem<uint8_t[]>(w*h);
  if(!pixels) {
    rule(p,left,top,width,2);
    p.setRegion(Dim(2*radius,h),Pos(x(left)+thumb-radius,y(top)-radius));
    return;
  }
  for(int j=0;j<h;++j) {
    int dy=j-radius;
    for(int i=0;i<w;++i) {
      const int railEnd=i-std::clamp(i,first,last);
      const int railDistance=railEnd*railEnd+dy*dy;
      const int knobDistance=(i-thumb)*(i-thumb)+dy*dy;
      uint8_t shade=255;
      if(railDistance<=radius*radius/4) {
        const bool edge=railDistance>=(radius-2)*(radius-2)/4;
        shade=edge?160:229;
        if(i<=thumb) shade=24;
      }
      if(knobDistance<radius*radius) shade=24;
      pixels[j*w+i]=shade;
    }
  }
  p.putPicture(Picture::Make(Dim(w,h),std::move(pixels)),Pos(x(left),y(top)-radius));
}
int light() {
#if INKPLATE_6PLUS
  return std::clamp<int>(backLit.requestedLevel(),0,63);
#else
  int8_t level=0; config.get(Config::Ident::FRONT_LIGHT,&level); return std::clamp<int>(level,0,63);
#endif
}
void light(int n) {
  auto level=int8_t(std::clamp(n,0,63));
#if INKPLATE_6PLUS
  backLit.setLevel(level);
#else
  config.put(Config::Ident::FRONT_LIGHT,level);
#endif
}
bool commitLight() {
#if INKPLATE_6PLUS
  return backLit.commitLevel();
#else
  return config.save();
#endif
}
void BrightnessDrag::begin(int touch,int left,int width) {
  if(held()) return;
  before=light();
  move(touch,left,width);
}
void BrightnessDrag::move(int touch,int left,int width) {
  if(!held()) return;
  const int position=std::clamp(touch,left,left+width);
  const int scaled=(position-left)*63,current=light();
  const int value=(scaled+width/2)/width;
  if(value==current) return;
  // A stationary contact can alternate on either side of a quantisation boundary.
  // Apply a small dead band around it, keeping the centres of all 64 levels reachable.
  if(position!=left && position!=left+width && std::abs(value-current)==1 &&
     std::abs(scaled-current*width)<width/2+std::min(126,width/3)) return;
  light(value);
}
BrightnessDrag::Result BrightnessDrag::finish(int touch,int left,int width) {
  if(!held()) return Result::Unchanged;
  move(touch,left,width);
  const int initial=before;
  before=-1;
  if(initial==light()) return Result::Unchanged;
  if(commitLight()) return Result::Saved;
  light(initial);
  return Result::Failed;
}
void BrightnessDrag::cancel() {
  if(held() && light()!=before) light(before);
  before=-1;
}
void retireBrightnessInput() {
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
  OriginalTouch::cancelSlider();
#endif
}
void status(Page &p) {
#if DATE_TIME_RTC
  int8_t visible=0; config.get(Config::Ident::SHOW_RTC,&visible);
  if (visible) { char clock[12]{}; Clock::localStatus(clock,sizeof clock); text(p,clock,24,29,160,8); }
#endif
  int8_t mode=0; config.get(Config::Ident::BATTERY,&mode);
  std::string label;
#if INKPLATE_6PLUS
  if(wifi.connected()) icon(p,ReaderIcons::wifi,mode?588:708,21);
  if(mode==2) {
    const double volts=ReaderBattery::voltage();
    if(std::isfinite(volts) && volts>2.0 && volts<5.0) {
      char measured[18];std::snprintf(measured,sizeof measured,"%.2f V",volts);label=measured;
    }
  }
#endif
  if(mode) {
    if(label.empty()) label=mode==1?"—%":mode==2?"— V":"?";
    p.putStrAt(label,Pos(x(691),y(29)),Page::Format{.fontSize=8,.align=HAlign::RIGHT});
    box(p,702,15,26,14);rule(p,729,19,4,6);
  }
  rule(p,24,44,710);
}
void mainNav(Page &p,Tab current) {
  const ReaderIcons::Icon *art[]={&ReaderIcons::library,&ReaderIcons::online,&ReaderIcons::storage,&ReaderIcons::settings};
  const char *labels[]={"Library","Online","Storage","Settings"};
  rule(p,0,932,758,2);
  for(int i=0;i<4;++i) {
    const int cx=(i*2+1)*758/8;
    if(int(current)==i) rule(p,cx-72,934,145,5);
    icon(p,*art[i],cx,965); center(p,labels[i],cx,1004,8);
  }
}
void allSettings() { readerSettings.all(); }
void openDrawer(Tab tab) { readerSettings.open(tab); }
bool tapMainNav(const EventMgr::Event &e,Tab caller) {
  if (e.kind!=EventMgr::EventKind::TAP || designY(e.y)<934) return false;
  const auto idx=e.x*4/Screen::getWidth();
  if(idx==int(caller)) return true;
  switch(idx) {
  case 0: booksDirController.revisitLibrary();appController.setController(AppController::Ctrl::DIR); break;
  case 1:
#if INKPLATE_6PLUS
    ReaderSelfTest::onlineUx("tap","online");
    appController.setController(AppController::Ctrl::CATALOG);
#else
    readerSettings.hostOnline();
#endif
    break;
  case 2: devicePages.open(DevicePages::View::Storage); break;
  case 3: openDrawer(caller); break;
  }
  return true;
}
}
#endif
