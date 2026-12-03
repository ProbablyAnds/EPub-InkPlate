#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace EpubPath {
inline int hex(char c) {
  if (c>='0' && c<='9') return c-'0';
  if (c>='a' && c<='f') return c-'a'+10;
  if (c>='A' && c<='F') return c-'A'+10;
  return -1;
}
inline bool decode(std::string_view raw,std::string &text,bool pathComponent) {
  for (size_t i=0; i<raw.size(); ++i) {
    unsigned char c=raw[i];
    if (c=='%') {
      if (i+2>=raw.size()) return false;
      const int a=hex(raw[i+1]),b=hex(raw[i+2]);
      if (a<0 || b<0) return false;
      c=uint8_t(a*16+b);
      i+=2;
    }
    if (c<32 || (pathComponent && (c=='/' || c=='\\'))) return false;
    text.push_back(char(c));
  }
  return true;
}
// The base directory is already a decoded ZIP member prefix. Resolve local EPUB
// href components within the archive, retaining UTF-8 and percent-encoded names.
inline std::string resolve(std::string_view directory,std::string_view href) {
  if (href.empty() || href.front()=='/' || href.find_first_of(":?#\\")!=href.npos) return {};
  std::string path(directory);
  while (!path.empty() && path.back()=='/') path.pop_back();
  while (!href.empty()) {
    const size_t slash=href.find('/');
    std::string part;
    if (!decode(href.substr(0,slash),part,true)) return {};
    if (part=="..") {
      if (path.empty()) return {};
      const size_t previous=path.rfind('/');
      path.resize(previous==path.npos?0:previous);
    } else if (!part.empty() && part!=".") {
      if (!path.empty()) path+='/';
      path+=part;
    }
    if (slash==href.npos) break;
    href.remove_prefix(slash+1);
  }
  return path;
}
}
