#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "controllers/reader_settings.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/books_dir_controller.hpp"
#include "controllers/device_pages.hpp"
#include "models/page_locs.hpp"
#include "helpers/reader_busy.hpp"
#include "config.hpp"
#if INKPLATE_6PLUS
#include "controllers/catalog_controller.hpp"
#include "controllers/wifi.hpp"
#endif
#include <algorithm>
#include <cerrno>
#include <cstdio>

ReaderSettings readerSettings;
namespace {
using namespace ReaderShell;
using Kind=EventMgr::EventKind;
int8_t setting(Config::Ident key) {int8_t value{};config.get(key,&value);return value;}
bool save(Config::Ident key,int8_t value,int *failure=nullptr) {
  auto previous=setting(key);config.put(key,value);
  if(failure) errno=0;
  if(config.save()) return true;
  if(failure) *failure=errno;
  config.put(key,previous);return false;
}
void section(Page &p,const char *name,int top) {text(p,name,28,top+30,702,11);}
void row(Page &p,int top,const char *name,const std::string &detail,const ReaderIcons::Icon *art=nullptr) {
  int left=art?80:28;
  if(art) icon(p,*art,45,top+43);
  text(p,name,left,top+34,668-left,12);
  text(p,detail,left,top+73,668-left,9);
  icon(p,ReaderIcons::next,717,top+46);
  rule(p,28,top+95,702);
}
void title(Page &p,const char *name) {
  status(p);icon(p,ReaderIcons::previous,53,92);text(p,name,89,108,638,16);
}
bool online() {
#if INKPLATE_6PLUS
  return wifi.running();
#else
  return false;
#endif
}
}
void ReaderSettings::go(View next) {
  retireSlider();view=next;notice.clear();
  if(appController.current()!=AppController::Ctrl::SETTINGS) appController.setController(AppController::Ctrl::SETTINGS);
  else enter();
}
void ReaderSettings::open(ReaderShell::Tab tab) {caller=tab;second=false;fromDrawer=true;go(View::Drawer);}
void ReaderSettings::all() {fromDrawer=false;go(View::All);}
void ReaderSettings::hostOnline() {caller=ReaderShell::Tab::Online;go(View::HostOnline);}
void ReaderSettings::enter() {
  if(view==View::Type) type.start(false);
  else draw();
}
void ReaderSettings::leave(bool) {
  retireSlider();type.close();
}
void ReaderSettings::retireSlider() {
  if(sliderZone.exchange(0)) ReaderShell::retireBrightnessInput();
  brightness.cancel();
}
void ReaderSettings::restoreDrawer() {
#if !INKPLATE_6PLUS
  if(caller==ReaderShell::Tab::Online) {hostOnline();open(caller);return;}
#endif
  restorePending=true;close();
}
void ReaderSettings::afterTransition() {
  if(restorePending && appController.current()!=AppController::Ctrl::SETTINGS) {
    restorePending=false;open(caller);
  }
}
void ReaderSettings::close() {
  retireSlider();
  switch(caller) {
  case ReaderShell::Tab::Library: appController.setController(AppController::Ctrl::DIR);break;
  case ReaderShell::Tab::Storage: devicePages.open(DevicePages::View::Storage);break;
  case ReaderShell::Tab::Online:
#if INKPLATE_6PLUS
    appController.setController(AppController::Ctrl::CATALOG);
#else
    hostOnline();
#endif
    break;
  }
}
void ReaderSettings::network(bool settings) {
#if INKPLATE_6PLUS
  if(settings) catalogController.showNetworkSettings();
  else if(online()) catalogController.disconnectSession();
  else catalogController.showWifi();
#else
  go(View::HostNetwork);
#endif
}
bool ReaderSettings::wantsSlider(uint16_t sx,uint16_t sy) const {
  int zone=sliderZone.load(std::memory_order_relaxed);
  if(!zone) return false;
  int px=ReaderShell::designX(sx),py=ReaderShell::designY(sy);
  return zone==1 ? px>=310 && px<=651 && py>=438 && py<537 : px>=28 && px<=730 && py>=177 && py<277;
}
void ReaderSettings::finishSlider(int px) {
  const bool drawer=view==View::Drawer;
  const auto result=brightness.finish(px,drawer?327:28,drawer?311:701);
  if(result==ReaderShell::BrightnessDrag::Result::Failed) {notice="Could not save brightness.";draw();}
  else if(result==ReaderShell::BrightnessDrag::Result::Saved) paintSlider();
}
void ReaderSettings::paintSlider() {
  using namespace ReaderShell;
  int left=view==View::Drawer?327:28, width=view==View::Drawer?311:701;
  const int level=light();
  // The lamp previews continuously. The e-paper rail and percentage settle once at lift.
  auto p=Page::Make(appFonts);p->start(Page::Format{});
  int top=view==View::Drawer?486:225;
  p->clearRegion(Dim(x(width+5),y(24)),Pos(x(left-2),y(top-12)));
  ReaderShell::slider(*p,left,top,width,level);
  int cx=view==View::Drawer?679:379, base=view==View::Drawer?568:307;
  p->clearRegion(Dim(x(112),y(38)),Pos(x(cx-56),y(base-29)));
  center(*p,std::to_string((level*100+31)/63)+"%",cx,base,9);
  p->paint(false,true);
}
void ReaderSettings::rotate(bool portrait) {
  const auto next=portrait?Screen::Orientation::RIGHT:Screen::Orientation::BOTTOM;
  if(screen.getOrientation()==next) return;
  if(!save(Config::Ident::ORIENTATION,int8_t(next))) {notice="Could not save orientation.";return;}
  pageLocs.stopControlTask();
  screen.setOrientation(next);eventMgr.setOrientation(next);booksDirController.newOrientation();screen.forceFullUpdate();
}
void ReaderSettings::draw() {
  using namespace ReaderShell;
  sliderZone=view==View::Drawer?1:(view==View::Display && !second?2:0);
  auto p=Page::Make(appFonts);
  if(!p) return;
  p->start(Page::Format{});
  if(view==View::Drawer) {
    // Keep the left edge and fixed navigation of the originating framebuffer exposed.
    box(*p,205,45,553,889,true);
    text(*p,"Settings",230,119,405,15);text(*p,"×",694,119,42,14);
    const char *tiles[]={online()?"Wi-Fi on":"Wi-Fi off",
      (screen.getOrientation()==Screen::Orientation::RIGHT || screen.getOrientation()==Screen::Orientation::LEFT)?"Portrait":"Landscape","Full refresh","Display"};
    const ReaderIcons::Icon *art[]={&ReaderIcons::wifi,&ReaderIcons::rotate,&ReaderIcons::refresh,&ReaderIcons::light};
    for(int i=0;i<4;++i) {
      int left=228+(i%2)*257,top=155+(i/2)*111;
      box(*p,left,top,246,100);icon(*p,*art[i],left+123,top+31);center(*p,tiles[i],left+123,top+79,9);
    }
    text(*p,"Frontlight",228,421,480,11);
    box(*p,228,438,503,95);center(*p,"−",270,499,14);
    ReaderShell::slider(*p,327,486,311,light());center(*p,"+",695,499,14);
    center(*p,std::to_string((light()*100+31)/63)+"%",679,568,9);
    text(*p,"Preferences",228,626,480,12);
    const char *rows[]={"Reading defaults","Sleep timeout","Network & catalog","All settings"};
    for(int i=0;i<4;++i) {
      int top=638+i*72;
      text(*p,rows[i],228,top+46,413,10);icon(*p,ReaderIcons::next,713,top+35);
      if(i==1) {
        int n=setting(Config::Ident::TIMEOUT);
        text(*p,n?std::to_string(n)+" min":"Never",568,top+43,100,8);
      }
      rule(*p,228,top+70,501);
    }
    if(!notice.empty()) text(*p,notice,232,608,492,8);
    p->paint(false,true);return;
  }
  if(view==View::All) {
    title(*p,"All settings");
    const char *names[]={"Display","Reading","Power","Network","Date & time","System"};
    const char *details[]={"Frontlight, rotation, refresh and status","Default type and page layout","Automatic sleep and sleep screen","Wi-Fi, catalog and private access","Clock and time zone","Version, restart, USB maintenance"};
    const ReaderIcons::Icon *art[]={&ReaderIcons::light,&ReaderIcons::font,&ReaderIcons::power,&ReaderIcons::wifi,&ReaderIcons::clock,&ReaderIcons::info};
    for(int i=0;i<6;++i) row(*p,137+i*95,names[i],details[i],art[i]);
  } else if(view==View::Display) {
    title(*p,"Display");
    if(!second) {
      section(*p,"Frontlight",128);ReaderShell::slider(*p,28,225,701,light());
      center(*p,std::to_string((light()*100+31)/63)+"%",379,307,9);
      section(*p,"Orientation",335);
      bool portrait=screen.getOrientation()==Screen::Orientation::RIGHT || screen.getOrientation()==Screen::Orientation::LEFT;
      button(*p,"Portrait",28,393,344,75,portrait);button(*p,"Landscape",384,393,346,75,!portrait);
      section(*p,"Rendering quality",547);
      bool mono=screen.getPixelResolution()==Screen::PixelResolution::ONE_BIT;
      button(*p,"Monochrome",28,604,344,75,mono);button(*p,"Grayscale",384,604,346,75,!mono);
      text(*p,"Grayscale uses a full refresh.",28,752,699,9);
    } else {
      section(*p,"Automatic cleaning",143);
      bool clean=setting(Config::Ident::CLEAN_EVERY_PAGE);
      button(*p,"Automatic",28,217,343,73,!clean);button(*p,"Every page",383,217,347,73,clean);
      button(*p,"Refresh now",28,340,702,75);
      row(*p,463,"Status indicators","Clock, battery and reading header");
    }
    rule(*p,28,919,702);icon(*p,ReaderIcons::previous,63,966);icon(*p,ReaderIcons::next,692,966);
    center(*p,second?"2 / 2":"1 / 2",379,978,9);
  } else if(view==View::Status) {
    title(*p,"Status indicators");section(*p,"Battery readout",141);
    const char *modes[]={"Icon","Estimate %","Voltage","Hidden"};const int mode[]={3,1,2,0};
    for(int i=0;i<4;++i) button(*p,modes[i],28+i*175,214,169,72,setting(Config::Ident::BATTERY)==mode[i]);
#if DATE_TIME_RTC
    button(*p,"Show clock",28,337,702,79,setting(Config::Ident::SHOW_RTC));
#endif
    button(*p,"Show book title in reader",28,445,702,79,setting(Config::Ident::SHOW_TITLE));
    text(*p,"Battery estimates require a calibrated battery.",28,620,700,9);
  } else if(view==View::HostOnline || view==View::HostNetwork) {
    if(view==View::HostNetwork) title(*p,"Network & catalog");
    else {status(*p);text(*p,"Online",28,107,695,16);}
    box(*p,28,155,702,148);text(*p,"Wi-Fi off",47,209,660,13);
    text(*p,"Network hardware is unavailable in this simulator.",47,270,665,9);
    row(*p,342,"Home catalog","Not configured");row(*p,445,"Private access","Home LAN");
    row(*p,549,"Receive from computer","A network session is required");row(*p,651,"Transfer queue","No active transfers");
    if(view==View::HostOnline) mainNav(*p,Tab::Online);
  }
  if(!notice.empty()) text(*p,notice,28,885,704,9);
  p->paint();
}
void ReaderSettings::inputEvent(const EventMgr::Event &e) {
  using namespace ReaderShell;
  int px=designX(e.x),py=designY(e.y);
  if(view==View::Type) {if(type.input(e)) {if(fromDrawer) restoreDrawer();else go(View::All);}return;}
  const int left=view==View::Drawer?327:28,width=view==View::Drawer?311:701;
  if(e.kind==Kind::SLIDER_DOWN) {if(wantsSlider(e.x,e.y)) brightness.begin(px,left,width);return;}
  if(e.kind==Kind::SLIDER_MOVE) {brightness.move(px,left,width);return;}
  if(e.kind==Kind::SLIDER_UP) {finishSlider(px);return;}
  if(e.kind==Kind::SLIDER_CANCEL) {brightness.cancel();return;}
  if(e.kind==Kind::SWIPE_LEFT || e.kind==Kind::SWIPE_RIGHT) {
    if(view==View::Display && second!=(e.kind==Kind::SWIPE_LEFT)) {retireSlider();second=!second;draw();}return;
  }
  if(e.kind!=Kind::TAP) return;
  if(wantsSlider(e.x,e.y)) {brightness.begin(px,left,width);finishSlider(px);return;}
  if(brightness.held()) {brightness.cancel();retireBrightnessInput();}
  if(view==View::HostOnline) {if(tapMainNav(e,Tab::Online)) return;notice="Network hardware is unavailable in this simulator.";draw();return;}
  if(view==View::HostNetwork) {if(py<128) all();return;}
  if(view==View::Drawer) {
    if(px<205 || py<45 || py>=934 || (px>=658 && py<148)) {close();return;}
    if(py>=151 && py<369) {
      int tile=(py<260?0:2)+(px>=481?1:0);
      if(tile==0) network(false);
      if(tile==1) {second=false;fromDrawer=true;go(View::Display);}
      if(tile==2) {ReaderBusy::Scope wait(ReaderBusy::Action::Refresh);screen.forceFullUpdate();close();appController.finishTransitions();}
      if(tile==3) {second=false;fromDrawer=true;go(View::Display);}
    } else if(py>=438 && py<534) {
      const int old=light(),target=std::clamp(old+(px<328?-6:6),0,63);
      if(old==target) return;
      light(target);
      if(commitLight()) paintSlider();else {light(old);notice="Could not save brightness.";draw();}
    } else if(py>=638 && py<926) {
      switch((py-638)/72) {
      case 0: fromDrawer=true;go(View::Type);break;
      case 1: devicePages.open(DevicePages::View::Power,true);break;
      case 2: network(true);break;
      case 3: all();break;
      }
    }
    return;
  }
  if(py>=42 && py<132 && px<82) {
    if(view==View::Status) go(View::Display);
    else if(view==View::All) close();
    else if(fromDrawer) restoreDrawer();else go(View::All);
    return;
  }
  if(view==View::All && py>=137 && py<707) {
    fromDrawer=false;
    switch((py-137)/95) {
    case 0: second=false;go(View::Display);break;
    case 1: go(View::Type);break;
    case 2: devicePages.open(DevicePages::View::Power,true);break;
    case 3: network(true);break;
    case 4: devicePages.open(DevicePages::View::Time,true);break;
    case 5: devicePages.open(DevicePages::View::System,true);break;
    }
  } else if(view==View::Display) {
    if(py>=910) {if(second!=(px>=379)) {retireSlider();second=!second;draw();}return;}
    if(second) {
      if(py>=208 && py<303) {
        if(save(Config::Ident::CLEAN_EVERY_PAGE,px>=379)) screen.setCleanEveryPage(px>=379);
        else notice="Could not save the cleaning interval.";
      } else if(py>=333 && py<425) {
        ReaderBusy::Scope wait(ReaderBusy::Action::Refresh);screen.forceFullUpdate();draw();return;
      }
      else if(py>=457 && py<565) {go(View::Status);return;}
      else return;
    } else if(py>=385 && py<478) {
      bool portrait=screen.getOrientation()==Screen::Orientation::LEFT || screen.getOrientation()==Screen::Orientation::RIGHT;
      if(portrait==(px<379)) return;
      ReaderBusy::Scope wait(ReaderBusy::Action::Orientation);retireSlider();rotate(px<379);draw();return;
    }
    else if(py>=590 && py<692) {
      const auto quality=px<379?Screen::PixelResolution::ONE_BIT:Screen::PixelResolution::THREE_BITS;
      const auto previous=screen.getPixelResolution();
      if(previous==quality) return;
      ReaderBusy::Scope wait(ReaderBusy::Action::Display);
      notice.clear();
#if INKPLATE_6PLUS
      auto report=[&](int phase,int detail) {
        std::printf("RRTRACE display-quality %d,%d,%d,%d\n",int(quality),int(screen.getPixelResolution()),phase,detail);
      };
      appFonts.clearGlyphCaches();
      if(!screen.setPixelResolution(quality)) {
        const int failure=errno;
        notice="Not enough memory for this rendering quality.";
        report(1,failure);
        draw();return;
      }

      const auto before=screen.completedFullUpdates();
      draw();
      int phase=0, detail=0;
      if(!screen.lastUpdateSucceeded() || screen.completedFullUpdates()==before) {
        phase=2;
        detail=int(screen.lastUpdateFailure());
        if(!detail) detail=5;
        notice="Display refresh failed. Tap the quality to retry.";
      } else if(!save(Config::Ident::PIXEL_RESOLUTION,int8_t(quality),&detail)) {
        phase=3;
        notice="Could not save rendering quality.";
      }
      if(phase) {
        // Both layouts now fit in the retained allocation. Restore the saved mode and its glyphs.
        screen.setPixelResolution(previous);
        appFonts.clearGlyphCaches();
        draw();
      }
      report(phase,detail);return;
#else
      if(save(Config::Ident::PIXEL_RESOLUTION,int8_t(quality))) {
        appFonts.clearGlyphCaches();screen.setPixelResolution(quality);screen.forceFullUpdate();
      } else notice="Could not save rendering quality.";
      draw();return;
#endif
    } else return;
    draw();
  } else if(view==View::Status) {
    bool ok=true;
    if(py>=206 && py<302) {
      const int modes[]={3,1,2,0};ok=save(Config::Ident::BATTERY,modes[std::clamp((px-28)/175,0,3)]);
    }
#if DATE_TIME_RTC
    else if(py>=331 && py<423) ok=save(Config::Ident::SHOW_RTC,!setting(Config::Ident::SHOW_RTC));
#endif
    else if(py>=436 && py<534) ok=save(Config::Ident::SHOW_TITLE,!setting(Config::Ident::SHOW_TITLE));
    if(!ok) notice="Could not save status indicators.";
    draw();
  }
}
#endif
