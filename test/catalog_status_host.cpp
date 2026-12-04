// Exercise the actual Online layout with the Inkplate 6PLUS system face and 212 dpi.
#include "viewers/catalog_status_layout.hpp"
#include "viewers/reader_icons.hpp"
#include <ft2build.h>
#include FT_FREETYPE_H
#include <array>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {
struct Face {
  FT_Library library{};
  FT_Face face{};
  int size = 0;
  Face() {
    assert(!FT_Init_FreeType(&library));
    assert(!FT_New_Face(library,"SDCard/fonts/FiraSans-Regular.otf",0,&face));
  }
  ~Face() { FT_Done_Face(face); FT_Done_FreeType(library); }
  void select(int pt) {
    if (pt == size) return;
    assert(!FT_Set_Char_Size(face,0,pt*64,212,212));
    size = pt;
  }
  FT_GlyphSlot glyph(char c,int pt) {
    select(pt);
    assert(!FT_Load_Char(face,static_cast<unsigned char>(c),FT_LOAD_DEFAULT));
    return face->glyph;
  }
  int advance(char c,int pt) { return glyph(c,pt)->advance.x >> 6; }
  int lineHeight(int pt) { select(pt); return face->size->metrics.height >> 6; }
  int descent(int pt) { select(pt); return -(face->size->metrics.descender >> 6); }
};
struct Frame {
  Face &font;
  int width,height;
  std::vector<unsigned char> pixels;
  std::string recovered;
  int bottom = 0,lines = 0;
  bool wordSpacing = true;
  Frame(Face &face,int w,int h): font(face),width(w),height(h),pixels(w*h,255) {}
  void clearText(bool words=true) { recovered.clear(); wordSpacing=words;lines=0; }
  void pixel(int x,int y) {
    assert(x>=0 && x<width && y>=0 && y<height);
    pixels[y*width+x]=0;
  }
  void rectangle(int x,int y,int w,int h,bool border=false) {
    for (int i=0;i<w;++i) for (int j=0;j<h;++j)
      if (!border || !i || !j || i==w-1 || j==h-1) pixel(x+i,y+j);
  }
  auto draw(int left,int right,int limit) {
    return [=,this](std::string_view line,int x,int baseline,int pt) {
      if (wordSpacing && !recovered.empty()) recovered+=' ';
      recovered+=line;
      ++lines;
      int top=height,last=0;
      for (char c:line) {
        auto slot=font.glyph(c,pt);
        assert(!FT_Render_Glyph(slot,FT_RENDER_MODE_MONO));
        const auto &bmp=slot->bitmap;
        for (unsigned row=0;row<bmp.rows;++row) for (unsigned col=0;col<bmp.width;++col) {
          if (!(bmp.buffer[row*bmp.pitch+col/8] & (0x80>>(col%8)))) continue;
          const int px=x+slot->bitmap_left+int(col),py=baseline-slot->bitmap_top+int(row);
          assert(px>=left && px<right && py>=0 && py<limit);
          pixel(px,py);
          top=std::min(top,py);
          last=std::max(last,py+1);
        }
        x+=slot->advance.x >> 6;
      }
      assert(top>=bottom);
      bottom=last;
    };
  }
  void write(const std::filesystem::path &path) const {
    std::ofstream stream(path,std::ios::binary);
    stream<<"P5\n"<<width<<' '<<height<<"\n255\n";
    stream.write(reinterpret_cast<const char *>(pixels.data()),pixels.size());
    assert(stream.good());
  }
};
void status(Frame &f,bool connected) {
  auto x=[&](int n){return n*f.width/758;};
  auto y=[&](int n){return n*f.height/1024;};
  // ReaderShell::status with the optional clock and battery indicators hidden.
  f.rectangle(x(24),y(44),x(710),1);
  if (connected) {
    const auto &icon=ReaderIcons::wifi;
    for (int j=0;j<icon.height;++j) for(int i=0;i<icon.width;++i)
      if (icon.rows[j*((icon.width+7)/8)+i/8] & (0x80>>(i%8)))
        f.pixel(x(708)-icon.width/2+i,y(21)-icon.height/2+j);
  }
  f.bottom=y(44)+1;
}
void cancelControl(Frame &f) {
  auto x=[&](int n){return n*f.width/758;};
  auto y=[&](int n){return n*f.height/1024;};
  const int left=x(24),top=y(931),w=x(734)-left,h=y(995)-top;
  assert(f.bottom<top);
  f.rectangle(left,top,w,h,true);
  f.clearText();
  int advance=0;
  for (char c:std::string_view("Cancel")) advance+=f.font.advance(c,11);
  assert(advance<w-8);
  f.bottom=top+1;
  f.draw(left+1,left+w-1,top+h-1)("Cancel",left+(w-advance)/2,top+h/2+11,11);
  assert(f.recovered=="Cancel");
}
void busy(Face &face,int width,int height,Catalog::Phase phase,bool priv,bool cancelled,
          const char *title,const char *byteRow,const std::filesystem::path &output={}) {
  Frame f(face,width,height);
  status(f,phase!=Catalog::Phase::Joining);
  const CatalogStatus::Bounds bounds(width,height);
  auto draw=f.draw(bounds.left-2,bounds.left+bounds.width+2,bounds.footer-bounds.gap);
  const int titleEnd=CatalogStatus::heading(bounds,title,face,draw);
  assert(f.recovered==title && f.bottom<=titleEnd);
  const int divider=titleEnd+bounds.gap/2;
  f.rectangle(bounds.left,divider,bounds.width,2);
  f.bottom=divider+2;
  f.clearText();
  const char *description=CatalogStatus::reason(phase,priv,cancelled);
  const int bodyEnd=CatalogStatus::body(bounds,titleEnd,description,face,draw);
  assert(f.recovered==description && f.bottom<=bodyEnd);
  if (byteRow) {
    f.clearText();
    CatalogStatus::paragraph(byteRow,bounds.left,bodyEnd+bounds.gap,bounds.width,12,true,face,draw);
    assert(f.recovered==byteRow);
  }
  if (!cancelled) cancelControl(f);
  if (!output.empty()) f.write(output);
}
void approval(Face &face,int width,int height,const std::string &url) {
  Frame f(face,width,height);
  status(f,true);
  const CatalogStatus::Bounds b(width,height);
  auto draw=f.draw(b.left-2,b.left+b.width+2,b.footer-b.gap);
  const int titleEnd=CatalogStatus::heading(b,CatalogStatus::approvalTitle,face,draw);
  assert(f.recovered==CatalogStatus::approvalTitle);
  f.clearText();
  const int bodyEnd=CatalogStatus::body(b,titleEnd,CatalogStatus::approvalReason,face,draw);
  assert(f.recovered==CatalogStatus::approvalReason);
  f.clearText(false);
  const int urlEnd=CatalogStatus::loginLink(b,bodyEnd,url,face,draw);
  assert(f.recovered==url && urlEnd<=b.footer-b.gap);
  cancelControl(f);
}
}
int main(int argc,char **argv) {
  using enum Catalog::Phase;
  Face face;
  constexpr auto phases=std::array{Preparing,Joining,Tunnel,Resolving,TLS,OpeningShelf,
                                   RequestingBook,Reading,Receiving,Checking,Indexing};
  const std::string prefix="https://login.tailscale.com/a/";
  for (auto [w,h]:std::array{std::pair{758,1024},std::pair{1024,758}}) {
    for (auto phase:phases) {
      for (bool priv:{false,true}) {
        busy(face,w,h,phase,priv,false,"Scanning for compatible Wi-Fi",
             phase==Receiving ? "32768 KiB / 32768 KiB" : nullptr);
        busy(face,w,h,phase,priv,true,"Battery critically low. Stopping transfer",nullptr);
      }
    }
    approval(face,w,h,prefix+"test_123-A");
    approval(face,w,h,prefix+std::string(320-prefix.size(),'W'));
    std::cout<<"PASS "<<w<<"x"<<h<<" real 212-dpi glyph bounds, complete descriptions, byte rows, cancel and 320-character approval\n";
  }
  if (argc==2) {
    const std::filesystem::path dir=argv[1];
    busy(face,758,1024,Joining,true,false,"Opening bookshelf",nullptr,dir/"online-private-connect.pgm");
    busy(face,758,1024,Receiving,true,false,"Saving EPUB","384 KiB / 1856 KiB",dir/"online-download.pgm");
  }
}
