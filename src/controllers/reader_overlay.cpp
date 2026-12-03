#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "controllers/reader_overlay.hpp"
#include "controllers/app_controller.hpp"
#include "controllers/book_controller.hpp"
#include "models/toc.hpp"
#include "viewers/reader_shell.hpp"
#include "config.hpp"
#include <algorithm>
#include <charconv>

ReaderOverlay readerOverlay;
namespace {
using namespace ReaderShell;
using Kind=EventMgr::EventKind;
constexpr int listTop=248,rowHeight=88,perPage=6;
bool beforeOrAt(PageId a,PageId b) {
  return a.itemrefIndex<b.itemrefIndex || (a.itemrefIndex==b.itemrefIndex && a.offset<=b.offset);
}
TOC *contents() {
  auto book=bookController.activeBook();
  return book && book->toc && book->toc->isReady() ? book->toc.get():nullptr;
}
int currentChapter(PageId location) {
  auto toc=contents();
  if(!toc) return -1;
  int best=-1;
  for(int i=0;i<toc->getEntryCount();++i) {
    auto item=toc->getEntry(i).pageId;
    if(item.itemrefIndex>=0 && item.offset>=0 && beforeOrAt(item,location)) best=i;
  }
  return best;
}
std::string place(PageId location) {
  if(int chapter=currentChapter(location);chapter>=0) {
    auto label=contents()->getEntry(chapter).label;
    if(label && *label) return label;
  }
  return "Section "+std::to_string(int(location.itemrefIndex)+1);
}
std::string position(int cur,int count) {
  if(cur<1 || count<1) return "Calculating page map";
  return "Page "+std::to_string(cur)+" of "+std::to_string(count);
}
int percent(int cur,int count) {
  return count<=1?0:int((int64_t(cur-1)*100+(count-1)/2)/(count-1));
}
}
bool ReaderOverlay::visible() const {return view!=View::Page;}
bool ReaderOverlay::wantsSlider(uint16_t px,uint16_t py) const {
  if(!sliderVisible.load(std::memory_order_relaxed)) return false;
  int dx=ReaderShell::designX(px),dy=ReaderShell::designY(py);
  return dx>=388 && dx<=727 && dy>=686 && dy<=780;
}
void ReaderOverlay::reset() {
  if(sliderVisible.exchange(false)) ReaderShell::retireBrightnessInput();
  brightness.cancel(); deadline={}; view=View::Page;
  listPage=0; pendingPage=0; selectedMark=-1;
  message.clear(); keyboard.clear(); type.close();
}
void ReaderOverlay::restartTimer() {deadline=std::chrono::steady_clock::now()+std::chrono::seconds(4);}
unsigned ReaderOverlay::waitMs() const {
  if(brightness.held() || (view!=View::Tools && view!=View::Light)) return 15000;
  auto remain=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-std::chrono::steady_clock::now()).count();
  return unsigned(std::clamp<int64_t>(remain+1,1,4000));
}
void ReaderOverlay::expire() {
  if(!brightness.held() && (view==View::Tools||view==View::Light) && std::chrono::steady_clock::now()>=deadline) dismiss();
}
void ReaderOverlay::dismiss() {
  bool overlay=view==View::Tools||view==View::Light;
  reset(); bookController.redrawCurrent(overlay);
}
void ReaderOverlay::show(View next) {
  bool same=view==next;
  if(view==View::Light && next!=view) {ReaderShell::retireBrightnessInput();brightness.cancel();}
  view=next; sliderVisible=view==View::Light;
  message.clear();
  if(next==View::Tools || next==View::Light) {drawTools();restartTimer();return;}
  deadline={};
  if(next==View::Type) {type.start(true);return;}
  if(next==View::Contents) {
    bookController.loadContents();
    if(!same) listPage=std::max(0,currentChapter(bookController.logicalAnchor()))/perPage;
  } else if(next==View::Marks && !same) listPage=0;
  drawMenu();
}
void ReaderOverlay::drawTools() {
  using namespace ReaderShell;
  auto p=Page::Make(appFonts);
  p->start(Page::Format{});
  p->clearRegion(Dim(x(698),y(164)),Pos(x(30),y(783)));
  rule(*p,30,783,698);
  int number=bookController.pageNumber(),count=bookController.pageCount();
  rule(*p,30,804,698,2);
  if(count>1 && number>0) rule(*p,30,802,698*percent(number,count)/100,6);
  rule(*p,30,823,698);rule(*p,30,945,698);
  const ReaderIcons::Icon *art[]={&ReaderIcons::back,&ReaderIcons::contents,&ReaderIcons::progress,&ReaderIcons::font,&ReaderIcons::light};
  const char *labels[]={"Back","Contents","Progress","Font","Light"};
  for(int i=0;i<5;++i) {
    int cx=30+(2*i+1)*698/10;
    icon(*p,*art[i],cx,864);center(*p,labels[i],cx,915,8);
  }
  if(view==View::Light) {
    box(*p,393,680,335,93,true);
    slider(*p,411,726,294,light());
  }
  p->paint(false,true);
}
void ReaderOverlay::finishLight(int px) {
  using namespace ReaderShell;
  const auto result=brightness.finish(px,411,294);
  if(result==BrightnessDrag::Result::Unchanged) return;
  auto p=Page::Make(appFonts);p->start(Page::Format{});
  if(result==BrightnessDrag::Result::Failed) {
    box(*p,393,622,335,56,true);text(*p,"Could not save brightness",407,659,307,8);
  } else {
    p->clearRegion(Dim(x(299),y(24)),Pos(x(408),y(718)));
    slider(*p,411,726,294,light());
  }
  p->paint(false,true);
}
void ReaderOverlay::drawMenu() {
  using namespace ReaderShell;
  auto p=Page::Make(appFonts);
  p->start(Page::Format{});status(*p);
  const bool chapters=view==View::Contents, marks=view==View::Marks;
  const auto current=bookController.logicalAnchor();
  int number=bookController.pageNumber(),count=bookController.pageCount();
  text(*p,(chapters||marks)?"Contents":view==View::Remove?"Remove bookmark":view==View::Finish?"Mark as finished":view==View::ConfirmJump?"Confirm position":"Progress",28,102,695,16);
  if(chapters||marks) {
    button(*p,"Chapters",28,146,344,76,chapters);button(*p,"Bookmarks",383,146,346,76,marks);
    auto toc=contents();
    auto items=marks?bookController.bookmarks():std::vector<PageId>{};
    int n=chapters?(toc?toc->getEntryCount():0):int(items.size());
    int active=chapters?currentChapter(current):-1;
    listPage=std::clamp(listPage,0,std::max(0,(n-1)/perPage));
    if(n==0) {
      text(*p,chapters?"No chapter list available":"No bookmarks",28,330,699,14);
      text(*p,chapters?"Use Progress or return to your passage.":"Save a passage to return to it later.",28,392,702,10);
      if(chapters) button(*p,"Progress",28,450,702,76);
    }
    for(int i=listPage*perPage;i<n && i<(listPage+1)*perPage;++i) {
      int top=listTop+(i%perPage)*rowHeight;
      if(chapters) {
        const auto &entry=toc->getEntry(i);
        int left=32+std::min(4,int(entry.level))*16;
        if(i==active) rule(*p,26,top+8,5,64);
        text(*p,entry.label?entry.label:"Chapter",left+8,top+40,666-left,11);
        if(i==active) text(*p,"Current chapter",left+8,top+72,600,8);
      } else {
        text(*p,place(items[i]),34,top+40,525,11);
        int ordinal=bookController.pageCount()>0?pageLocs.getPageNbr(items[i]):-1;
        text(*p,ordinal>=0?"Saved passage · page "+std::to_string(ordinal+1):"Saved passage",34,top+70,525,8);
        button(*p,"Remove",568,top+5,162,71);
      }
      rule(*p,28,top+87,702);
    }
    if(marks) button(*p,"Add current passage",28,794,702,69,true);
    if(listPage) button(*p,"Previous",264,924,214,69);
    if((listPage+1)*perPage<n) button(*p,"Next",491,924,239,69);
    button(*p,"Back",28,924,221,69);
  } else if(view==View::Progress) {
    text(*p,place(current),28,194,700,12);
    center(*p,count>0&&number>0?std::to_string(percent(number,count))+"%":"—",379,313,23);
    rule(*p,28,365,702,2);
    if(count>1 && number>0) rule(*p,28,360,702*percent(number,count)/100,10);
    center(*p,position(number,count),379,425,11);
    button(*p,count>0?"Jump to page or percent":"Check page map",28,479,702,78);
    button(*p,"Choose chapter",28,580,702,78);
    if(count>0 && number==count)
      button(*p,bookController.isFinished()?"Finished":"Mark as finished",28,686,702,75);
    button(*p,"Back",28,924,702,69);
  } else {
    std::string title=view==View::ConfirmJump?"Go to page "+std::to_string(pendingPage)+"?":
                      view==View::Remove?"Remove this saved passage?":"Mark this book as finished?";
    text(*p,title,28,246,700,14);
    text(*p,view==View::Remove?"The book and your current reading position are kept.":
            view==View::Finish?"Your book and saved passage stay available.":position(number,count),28,322,705,10);
    button(*p,"Cancel",28,920,338,74);
    button(*p,view==View::ConfirmJump?"Go to position":view==View::Remove?"Remove":"Mark finished",382,920,348,74,true);
  }
  if(!message.empty()) text(*p,message,28,904,706,8);
  p->paint();
}
bool ReaderOverlay::input(const EventMgr::Event &e) {
  using namespace ReaderShell;
  int px=designX(e.x),py=designY(e.y);
  bool tap=e.kind==Kind::TAP;
  if(view==View::Page) {
    if(!tap || e.x*4<Screen::getWidth() || e.x*4>=3*Screen::getWidth()) return false;
    show(View::Tools);return true;
  }
  if(view==View::Tools || view==View::Light) {
    if(e.kind>=Kind::SLIDER_DOWN && e.kind<=Kind::SLIDER_CANCEL) {
      if(view!=View::Light) return true;
      if(e.kind==Kind::SLIDER_DOWN) {if(wantsSlider(e.x,e.y)) brightness.begin(px,411,294);}
      else if(e.kind==Kind::SLIDER_MOVE) brightness.move(px,411,294);
      else if(brightness.held()) {
        if(e.kind==Kind::SLIDER_UP) finishLight(px);else brightness.cancel();
        restartTimer();
      }
      return true;
    }
    bool swipe=e.kind==Kind::SWIPE_LEFT || e.kind==Kind::SWIPE_RIGHT;
    if(!tap && !swipe) return true;
    if(swipe || (tap && !(px>=30 && px<728 && py>=783 && py<947) &&
       !wantsSlider(e.x,e.y) && (e.x*4<Screen::getWidth() || e.x*4>=3*Screen::getWidth()))) {
      const int step=swipe?(e.kind==Kind::SWIPE_LEFT?1:-1):(e.x*4<Screen::getWidth()?-1:1);
      reset();
      if(bookController.turnWithControls(step)) show(View::Tools);
      return true;
    }
    restartTimer();
    if(view==View::Light && wantsSlider(e.x,e.y)) {brightness.begin(px,411,294);finishLight(px);return true;}
    if(px>=30 && px<728 && py>=824 && py<947) {
      int tool=std::clamp((px-30)*5/698,0,4);
      switch(tool) {
      case 0: reset();appController.setController(AppController::Ctrl::DIR);break;
      case 1: show(View::Contents);break;
      case 2: show(View::Progress);break;
      case 3: show(View::Type);break;
      case 4:
        if(view==View::Light) {bookController.redrawCurrent(true);show(View::Tools);}
        else show(View::Light);
        break;
      }
    } else if(px>=30 && px<728 && py>=783 && py<946) {
      restartTimer();
    } else dismiss();
    return true;
  }
  if(view==View::Type) {
    if(type.input(e)) {
      if(bookController.pendingPreparation()) reset();else dismiss();
    }
    return true;
  }
  if(view==View::Jump) {
    auto r=keyboard.inputEvent(e);
    if(r==KeyboardViewer::Result::CANCELLED) show(View::Progress);
    if(r==KeyboardViewer::Result::ACCEPTED) {
      auto text=keyboard.text();keyboard.clear();
      int target=0,total=bookController.pageCount();
      bool ratio=!text.empty() && text.back()=='%';
      if(ratio) text.pop_back();
      auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),target);
      if(ec!=std::errc{} || end!=text.data()+text.size() || total<=0 ||
         (ratio?(target<0||target>100):(target<1||target>total))) {
        view=View::Progress;message="Enter a mapped page or a percentage from 0 to 100.";drawMenu();
      } else {pendingPage=ratio?1+int((int64_t(target)*(total-1)+50)/100):target;show(View::ConfirmJump);}
    }
    return true;
  }
  if(!tap && e.kind!=Kind::SWIPE_LEFT && e.kind!=Kind::SWIPE_RIGHT) return true;
  if(view==View::Contents || view==View::Marks) {
    bool chapters=view==View::Contents;
    if(tap && py>=146 && py<222) {show(px<378?View::Contents:View::Marks);return true;}
    if(tap && py>=920 && px<255) {dismiss();return true;}
    if((tap && py>=920) || !tap) {
      if(e.kind==Kind::SWIPE_RIGHT || (tap && px<484)) --listPage; else ++listPage;
      drawMenu();return true;
    }
    if(!chapters && py>=790 && py<870) {
      message=bookController.addBookmark()?"Passage saved":"Could not save this bookmark.";
      drawMenu();return true;
    }
    int idx=listPage*perPage+(py-listTop)/rowHeight;
    if(chapters && !contents() && py>=445 && py<533) {show(View::Progress);return true;}
    if(py<listTop || py>=listTop+perPage*rowHeight) return true;
    PageId target;
    if(chapters) {
      auto toc=contents();
      if(!toc || idx>=toc->getEntryCount()) return true;
      target=toc->getEntry(idx).pageId;
    } else {
      auto items=bookController.bookmarks();
      if(idx>=int(items.size())) return true;
      if(px>=564) {selectedMark=idx;show(View::Remove);return true;}
      target=items[idx];
    }
    if(target.itemrefIndex>=0 && target.offset>=0 && bookController.goTo(target)) reset();
    else {message="This passage could not be opened. Your position is kept.";drawMenu();}
    return true;
  }
  if(!tap) return true;
  if(view==View::Progress) {
    if(py>=919) dismiss();
    else if(py>=471 && py<563) {
      if(bookController.pageCount()>0) {view=View::Jump;keyboard.begin("Jump to page or percent","",9);}
      else drawMenu();
    } else if(py>=575 && py<662) show(View::Contents);
    else if(py>=680 && py<765 && bookController.pageNumber()>0 && bookController.pageNumber()==bookController.pageCount() && !bookController.isFinished()) show(View::Finish);
  } else if(py>=914) {
    bool ok=px>=378;
    if(view==View::ConfirmJump) {
      if(!ok) show(View::Progress);
      else if(bookController.goToPage(pendingPage)) reset();
      else {view=View::Progress;message="This page could not be opened.";drawMenu();}
    } else if(view==View::Remove) {
      auto marks=bookController.bookmarks();
      view=View::Marks;
      if(ok && selectedMark>=0 && selectedMark<int(marks.size()) && !bookController.removeBookmark(marks[selectedMark])) message="Could not remove this bookmark.";
      drawMenu();
    } else if(view==View::Finish) {
      view=View::Progress;
      if(ok && !bookController.markFinished()) message="Could not save finished status.";
      drawMenu();
    }
  }
  return true;
}
#endif
