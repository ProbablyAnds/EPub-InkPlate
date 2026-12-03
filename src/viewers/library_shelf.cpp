#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "viewers/library_shelf.hpp"
#include "viewers/touch_controls.hpp"
#include "controllers/book_controller.hpp"
#include "reader_paths.hpp"
#include <algorithm>

namespace LibraryShelf {
using namespace ReaderShell;
void cover(Page &p, const BooksDir::EBookRecord &book, int left, int top, int w, int h) {
  int sw=book.coverDim.width, sh=book.coverDim.height;
  if(!sw || !sh || !book.coverSize()) {
    box(p,left,top,w,h);
    icon(p,ReaderIcons::library,left+w/2,top+h/2);
    return;
  }
  const int targetW=x(w), targetH=y(h);
  const int dw=std::max(1,std::min(targetW,sw*targetH/sh));
  const int dh=std::max(1,std::min(targetH,sh*targetW/sw));
  auto pixels=makeUniqueHimem<uint8_t[]>(dw*dh);
  if (!pixels) return;
  for(int j=0;j<dh;++j) {
    const auto *source=book.coverBitmap+(j*sh/dh)*((sw+1)/2);
    for(int i=0;i<dw;++i) {
      int sx=i*sw/dw;
      uint8_t b=source[sx/2];
      pixels[j*dw+i]=((sx%2 ? b&15 : b>>4)*17);
    }
  }
  p.putPicture(Picture::Make(Dim(dw,dh),std::move(pixels)),Pos(x(left)+(targetW-dw)/2,y(top)+(targetH-dh)/2));
}
int bookAt(int px,int py,bool tile) {
  if (px<24 || px>=734 || py<466 || py>=856) return -1;
  if(!tile) return (py-466)/99;
  const int column=(px-24)/238, row=(py-466)/195;
  return (px-24)%238<234 && (py-466)%195<190 && column<3 ? row*3+column : -1;
}
void draw(const std::vector<int16_t> &order,int first,bool tile,int resume,bool filter) {
  auto p=Page::Make(appFonts);
  p->start(Page::Format{});
  status(*p);
  text(*p,"Library",24,98,710,16);
  box(*p,24,126,710,74);
  icon(*p,ReaderIcons::search,59,164);
  text(*p,"Search title or author",94,172,610,10);
  if(resume>=0) {
    auto b=booksDir.getBookData(resume);
    if(b) {
      text(*p,"Continue reading",24,233,710,12);
      box(*p,24,244,710,132); cover(*p,*b,39,255,82,110);
      text(*p,b->title[0]?b->title:b->filename,142,286,382,12);
      int number=-1,count=-1;
      if(bookController.isBookOpen(b->filename) && bookController.activeBook()->getEditionDigest()==b->edition) {
        number=bookController.pageNumber();count=bookController.pageCount();
      }
      std::string author=b->author[0]?b->author:"Author unknown";
      if(number>0 && count>0) author+=" · Page "+std::to_string(number);
      text(*p,author,142,324,389,9);
      if(number>0 && count>0) {
        int percentage=count==1?0:int((int64_t(number-1)*100+(count-1)/2)/(count-1));
        rule(*p,142,346,326);rule(*p,142,344,326*percentage/100,5);
        text(*p,std::to_string(percentage)+"%",480,354,62,8);
      }
      button(*p,"Resume",548,273,160,78,true);
    }
  } else if(!order.empty()) text(*p,"Choose a book",24,234,710,12);
  text(*p,"All books · "+std::to_string(order.size()),24,424,585,12);
  icon(*p,ReaderIcons::filter,714,420);
  const int count=tile?6:4, n=int(order.size());
  for(int j=0;j<count && first+j<n;++j) {
    auto b=booksDir.getBookData(order[first+j]);
    if(!b) continue;
    std::string title=b->title[0]?b->title:b->filename, author=b->author[0]?b->author:"Author unknown";
    if(tile) {
      int left=24+j%3*238, top=466+j/3*195;
      cover(*p,*b,left+57,top+2,120,133);
      // Use the device font advance to center short strings, ellipsize long labels by glyph.
      auto tileLabel=[&](const std::string &s,int base,int pt) {
        int width=0;
        for(auto at=s.c_str();*at;) {
          auto [cp,next]=UTF8::toUnicode(at,TextTransform::NONE,false);at=next;
          if(auto glyph=appFonts.getFont(SYSTEM_REGULAR_FONT_INDEX)->getGlyph(cp,pt)) width+=glyph->advance;
        }
        if(width<=x(228)) center(*p,s,left+117,base,pt);
        else text(*p,s,left+2,base,230,pt);
      };
      tileLabel(title,top+159,9);tileLabel(author,top+182,8);
    } else {
      int top=467+j*99;
      cover(*p,*b,29,top+6,65,82);
      text(*p,title,112,top+34,560,12); text(*p,author,112,top+69,560,9);
      icon(*p,ReaderIcons::next,706,top+46);rule(*p,24,top+98,710);
    }
  }
  if(n==0) {
    text(*p,booksDir.isAvailable()?"Your Library is empty":"Cannot access the SD card",24,300,704,15);
    text(*p,booksDir.isAvailable()?"Receive books or rescan your Library.":"Check the prepared card before continuing.",24,352,704,10);
    button(*p,booksDir.isAvailable()?"Get books":"Card help",24,490,342,82);
    button(*p,"Rescan",390,490,344,82);
  } else {
    icon(*p,ReaderIcons::previous,60,896,first>0);
    icon(*p,ReaderIcons::next,696,896,first+count<n);
    center(*p,std::to_string(first/count+1)+" / "+std::to_string((n+count-1)/count),379,905,9);
    if(booksDir.skippedBooks()) text(*p,std::to_string(booksDir.skippedBooks())+" skipped",104,905,190,8);
  }
  mainNav(*p,Tab::Library);
  if(filter) {
    box(*p,409,460,325,247,true);
    const char *labels[]={"Recent","Tile","List"};
    for(int i=0;i<3;++i) {
      text(*p,labels[i],454,510+i*82,190,11);
      if(i==0 || (tile?i==1:i==2)) text(*p,"✓",684,510+i*82,45,12);
      if(i<2) rule(*p,410,541+i*82,323);
    }
  }
  p->paint();
}
}
#endif
