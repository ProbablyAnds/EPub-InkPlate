#pragma once
#include "controllers/catalog_progress.hpp"
#include <algorithm>
#include <string_view>

namespace CatalogStatus {
inline const char *reason(Catalog::Phase phase, bool privateRoute, bool cancelled) {
  using enum Catalog::Phase;
  if (cancelled) return "Stopping the request and closing the connection.";
  switch (phase) {
  case Preparing: return "Starting Wi-Fi on the reader.";
  case Joining: return privateRoute ? "Joining Wi-Fi to reach your private library through Tailscale."
                                    : "Joining Wi-Fi to reach your catalog.";
  case Tunnel: return "Connecting through Tailscale to your private library.";
  case Resolving: return "Finding the catalog on the selected network.";
  case TLS: return "Checking the catalog's security certificate.";
  case OpeningShelf: return "Requesting the bookshelf from your catalog.";
  case RequestingBook: return "Requesting the EPUB from your catalog.";
  case Reading: return "Reading the bookshelf from your catalog.";
  case Receiving: return "Saving the EPUB to the SD card.";
  case Checking: return "Checking the EPUB's structure and contents.";
  case Indexing: return "Adding the book to your Library for offline reading.";
  }
  return "";
}
inline constexpr char approvalTitle[] = "Approve this reader";
inline constexpr char approvalReason[] = "Open this Tailscale link on your computer to approve the reader.";

// These status strings and the allowlisted authentication URL are ASCII.
// Preserve every URL character, including at a line boundary.
template <typename Font, typename Draw>
int paragraph(std::string_view text, int left, int top, int width, int pt, bool words, Font &font, Draw draw) {
  const int height = font.lineHeight(pt);
  while (!text.empty()) {
    size_t end = 0, lastSpace = 0;
    int used = 0;
    for (; end < text.size(); ++end) {
      const int advance = font.advance(text[end],pt);
      if (end && used + advance > width) break;
      used += advance;
      if (text[end]==' ') lastSpace=end;
    }
    if (words && end<text.size() && text[end]!=' ' && lastSpace) end=lastSpace;
    draw(text.substr(0,end),left,top+height-font.descent(pt),pt);
    top += height;
    text.remove_prefix(end);
    if (words) while (!text.empty() && text.front()==' ') text.remove_prefix(1);
  }
  return top;
}
struct Bounds {
  int left, top, width, gap, footer;
  Bounds(int w,int h) : left(34*w/758), top(57*h/1024), width(w-2*left-2),
                         gap(std::max(8,20*h/1024)), footer(931*h/1024) {}
};
template <typename Font, typename Draw>
int heading(const Bounds &b,std::string_view title, Font &font,Draw draw) {
  return paragraph(title,b.left,b.top,b.width,16,true,font,draw);
}
template <typename Font, typename Draw>
int body(const Bounds &b,int titleEnd,std::string_view description,Font &font,Draw draw) {
  return paragraph(description,b.left,titleEnd+2*b.gap,b.width,13,true,font,draw);
}
template <typename Font, typename Draw>
int loginLink(const Bounds &b,int after,std::string_view url,Font &font,Draw draw) {
  const int top=after+b.gap;
  const auto measure=[](std::string_view,int,int,int) {};
  int size=12;
  while (size>8 && paragraph(url,b.left,top,b.width,size,false,font,measure)>b.footer-b.gap) --size;
  return paragraph(url,b.left,top,b.width,size,false,font,draw);
}
} // namespace CatalogStatus
