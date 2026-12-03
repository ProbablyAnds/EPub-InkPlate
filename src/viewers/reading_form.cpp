#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "viewers/reading_form.hpp"
#include "controllers/book_controller.hpp"
#include "viewers/reader_shell.hpp"
#include "config.hpp"
#include <algorithm>
#include <fstream>
#include <sys/stat.h>

namespace {
using namespace ReaderShell;
FontsDB *installed() {
  FontsDB *db=nullptr;
  config.get(Config::Ident::FONTS_DB,&db);
  return db;
}
const int sizes[]={8,10,12,15};
void choices(Page &p,int top,const char *label,std::initializer_list<const char*> options,int selected) {
  text(p,label,28,top+24,704,10);
  int index=0, n=options.size();
  for(auto option:options) {
    button(p,option,28+index*702/n,top+38,702/n-5,64,index==selected);
    ++index;
  }
}
}
void ReadingForm::start(bool forBook) {
  close(); book=forBook;
  draft=forBook?bookController.readingStyle():BookController::defaultReadingStyle();
  scope=forBook?ReadingScope::Book:ReadingScope::All;
  view=View::Main;
  draw();
}
void ReadingForm::close() {
  preview.reset(); loadedFamily=sampleFace=-1; familyPage=0; feedback.clear();
}
void ReadingForm::loadPreview() {
  if(loadedFamily==draft.font && preview) return;
  preview.reset(); sampleFace=-1; loadedFamily=draft.font;
  auto db=installed();
  if(!db || draft.font<0 || draft.font>=db->getStandardFontCount()) return;
  auto file=db->regularFile(draft.font);
  struct stat st{};
  if(stat(file.c_str(),&st) || st.st_size<=0 || st.st_size>8*1024*1024) return;
  std::ifstream input(file.c_str(),std::ios::binary);
  auto buffer=makeUniqueHimem<uint8_t[]>(st.st_size);
  if(!input || !buffer || !input.read(reinterpret_cast<char*>(buffer.get()),st.st_size)) return;
  auto fonts=std::make_unique<Fonts>(true);
  auto name=db->getStandardFontName(draft.font);
  if(fonts->setup() && fonts->add(name,FaceStyle::NORMAL,std::move(buffer),st.st_size,file)) {
    sampleFace=fonts->getFontIndex(name,FaceStyle::NORMAL);
    preview=std::move(fonts);
  }
}
void ReadingForm::draw() {
  using namespace ReaderShell;
  loadPreview();
  auto p=Page::Make(preview?*preview:appFonts);
  p->start(Page::Format{}); status(*p);
  text(*p,view==View::Advanced?"Advanced typography":view==View::Families?"Font family":book?"Font & layout":"Reading defaults",28,105,694,16);
  auto db=installed();
  if(view==View::Advanced) {
    choices(*p,160,"Show illustrations",{"Off","On"},draft.showPictures);
    choices(*p,296,"Use publisher fonts",{"Off","On"},draft.useFontsInBook);
    text(*p,"Illustrations and fonts can use more memory.",28,493,705,9);
    button(*p,"Done",28,920,702,72);
  } else if(view==View::Families) {
    int count=db?db->getStandardFontCount():0, first=familyPage*7;
    for(int i=first;i<count && i<first+7;++i)
      button(*p,db->getStandardFontName(i).c_str(),28,155+(i-first)*92,702,76,i==draft.font);
    if(!count) text(*p,"No reading fonts available on this card.",28,220,704);
    button(*p,"Back",28,920,224,72);
    if(first) button(*p,"Previous",260,920,230,72);
    if(first+7<count) button(*p,"Next",500,920,230,72);
  } else if(view==View::Reset) {
    text(*p,"Reset the reading defaults?",28,190,700,14);
    text(*p,"Individual book settings and saved positions are kept.",28,278,702,10);
    button(*p,"Cancel",28,920,339,72); button(*p,"Reset draft",382,920,348,72,true);
  } else {
    if(book) choices(*p,140,"Apply to",{"This book","Use defaults","All books"},int(scope));
    else text(*p,"For books without individual overrides.",28,204,704,10);
    if(view==View::Main) {
      text(*p,"Font family",28,292,704,10);
      std::string family=(db&&draft.font>=0&&draft.font<db->getStandardFontCount())?db->getStandardFontName(draft.font).c_str():"Unavailable";
      button(*p,family,28,307,702,68);
      choices(*p,403,"Text size",{"8 pt","10 pt","12 pt","15 pt"},std::find(sizes,sizes+4,draft.fontSize)-sizes);
      choices(*p,535,"Line spacing",{"Compact","Normal","Wide"},draft.lineHeight);
      choices(*p,666,"Margins",{"Narrow","Normal","Wide"},draft.margin);
      button(*p,"Preview and advanced",28,806,702,72);
    } else {
      box(*p,28,261,702,278);
      if(sampleFace<0) text(*p,"The selected font could not be previewed.",43,354,664,10);
      else {
        const int inset=24+draft.margin*22, lead=49+draft.lineHeight*12;
        Page::Format fmt{.fontIndex=int16_t(sampleFace),.fontSize=draft.fontSize};
        p->putStrAt("The quiet forest",Pos(x(28+inset),y(335)),fmt);
        p->putStrAt("stretched beyond the hills.",Pos(x(28+inset),y(335+lead)),fmt);
      }
      button(*p,"Advanced",28,575,702,76);
      if(!book) button(*p,"Reset reading defaults",28,673,702,76);
      button(*p,"Font and page layout",28,806,702,72);
    }
    if(!feedback.empty()) text(*p,feedback,28,910,700,8);
    button(*p,book?"Cancel":"Back",28,931,339,66);
    button(*p,"Apply",382,931,348,66,true);
  }
  p->paint();
}
bool ReadingForm::input(const EventMgr::Event &e) {
  using namespace ReaderShell;
  if(e.kind!=EventMgr::EventKind::TAP) return false;
  const int px=designX(e.x),py=designY(e.y);
  auto col=[&](int n){return std::clamp((px-28)*n/702,0,n-1);};
  if(view==View::Advanced) {
    if(py>=198 && py<262) draft.showPictures=col(2);
    else if(py>=334 && py<398) draft.useFontsInBook=col(2);
    else if(py>=910) view=advancedReturn;
    else return false;
  } else if(view==View::Families) {
    auto db=installed(); int count=db?db->getStandardFontCount():0;
    if(py>=155 && py<799) {
      int i=familyPage*7+(py-155)/92;
      if(i>=count) return false;
      draft.font=i; view=familyReturn;
    } else if(py>=910) {
      if(col(3)==0) view=familyReturn;
      else if(col(3)==1 && familyPage>0) --familyPage;
      else if(col(3)==2 && (familyPage+1)*7<count) ++familyPage;
    } else return false;
  } else if(view==View::Reset) {
    if(py<910) return false;
    if(col(2)==1) {
      int family=draft.font;
      if(auto db=installed()) family=db->resolveFamily(-1,"Crimson Pro");
      draft={int8_t(family),12,1,1,1,1};
    }
    view=View::More;
  } else if(py>=922) {
    if(col(2)==0) {close(); return true;}
    if(bookController.applyReadingStyle(draft,scope)) {close(); return true;}
    feedback="Could not apply. Check the card and the selected font.";
  } else if(book && py>=178 && py<242) {
    scope=ReadingScope(col(3));
    if(scope==ReadingScope::Book) draft=bookController.readingStyle();
    else draft=BookController::defaultReadingStyle();
  } else if(py>=795 && py<886) view=view==View::More?View::Main:View::More;
  else if(view==View::Main) {
    if(py>=303 && py<382) {familyReturn=view; view=View::Families; familyPage=std::max(0,int(draft.font))/7;}
    else if(py>=441 && py<505) draft.fontSize=sizes[col(4)];
    else if(py>=573 && py<637) draft.lineHeight=col(3);
    else if(py>=704 && py<768) draft.margin=col(3);
    else return false;
  } else if(py>=566 && py<660) {advancedReturn=view;view=View::Advanced;}
  else if(!book && py>=668 && py<755) view=View::Reset;
  else return false;
  draw();return false;
}
#endif
