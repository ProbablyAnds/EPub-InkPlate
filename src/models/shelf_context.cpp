#include "models/shelf_context.hpp"
#include "models/edition_digest.hpp"
#include "models/edition_state.hpp"
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace ShelfContext {
namespace {
constexpr size_t limit=1024;
struct Slot {uint32_t sequence{};State state;bool error{};};
std::string path(const std::string &root,int index) {
  return root+"/reader_state/shelf.context."+char('a'+index);
}
void append(std::string &out,const std::string &text) {
  out+=std::to_string(text.size())+'\n'+text;
}
bool take(std::string_view &source,std::string &out) {
  auto stop=source.find('\n');
  if(stop==source.npos || stop>4) return false;
  size_t n=0;
  auto [end,ec]=std::from_chars(source.data(),source.data()+stop,n);
  if(ec!=std::errc{} || end!=source.data()+stop || n>source.size()-stop-1) return false;
  source.remove_prefix(stop+1);out.assign(source.substr(0,n));source.remove_prefix(n);return true;
}
bool valid(const State &s) {
  return s.first<32768 && s.page<32768 && s.query.size()<=80 && s.anchor.size()<=127 &&
         s.selected.size()<=127 && s.wakeName.size()<=127 &&
         (s.wakeDigest.empty() || EditionState::validDigest(s.wakeDigest)) && (s.anchorDigest.empty() || EditionState::validDigest(s.anchorDigest)) &&
         (s.selectedDigest.empty() || EditionState::validDigest(s.selectedDigest));
}
Slot read(const std::string &root,int index) {
  Slot result;
  FILE *f=std::fopen(path(root,index).c_str(),"rb");
  if(!f) {result.error=errno!=ENOENT;return result;}
  char raw[limit+1];
  auto n=std::fread(raw,1,sizeof raw,f);bool error=std::ferror(f);
  if(std::fclose(f) || error) {result.error=true;return result;}
  if(n>limit || n<81) return result;
  std::string_view bytes(raw,n);
  const bool withWake=bytes.substr(0,4)=="RRS2";
  if((!withWake && bytes.substr(0,4)!="RRS1") || bytes.substr(4,64)!=Opds::digestText(bytes.substr(68))) return result;
  bytes.remove_prefix(68);
  uint32_t header[4]{};
  for(auto &v:header) {
    auto end=bytes.find('\n');if(end==bytes.npos) return result;
    auto [next,ec]=std::from_chars(bytes.data(),bytes.data()+end,v);
    if(ec!=std::errc{} || next!=bytes.data()+end) return result;
    bytes.remove_prefix(end+1);
  }
  State s;s.results=header[1]==1;s.first=header[2];s.page=header[3];
  if(header[0] && header[1]<2 && take(bytes,s.anchor) && take(bytes,s.anchorDigest) &&
     take(bytes,s.selected) && take(bytes,s.selectedDigest) && take(bytes,s.query) &&
     (!withWake || (take(bytes,s.wakeName) && take(bytes,s.wakeDigest))) && bytes.empty() && valid(s)) {
    result.sequence=header[0];result.state=std::move(s);
  }
  return result;
}
}
bool load(const std::string &root,State &state) {
  auto a=read(root,0),b=read(root,1);
  auto &last=a.sequence>=b.sequence?a:b;
  if(!last.sequence) return false;
  state=std::move(last.state);return true;
}
bool save(const std::string &root,const State &state) {
  if(!valid(state) || !EditionState::ensureDirectory(root)) return false;
  Slot slots[]={read(root,0),read(root,1)};
  int prior=slots[1].sequence>slots[0].sequence?1:0;
  if(slots[0].error || slots[1].error || slots[prior].sequence==std::numeric_limits<uint32_t>::max()) return false;
  if(slots[prior].sequence && slots[prior].state==state) return true;
  auto sequence=slots[prior].sequence+1;
  std::string body=std::to_string(sequence)+'\n'+std::to_string(state.results)+'\n'+
                   std::to_string(state.first)+'\n'+std::to_string(state.page)+'\n';
  for(auto field:{&state.anchor,&state.anchorDigest,&state.selected,&state.selectedDigest,&state.query,&state.wakeName,&state.wakeDigest}) append(body,*field);
  std::string bytes="RRS2"+Opds::digestText(body)+body;
  int target=1-prior;
  FILE *f=std::fopen(path(root,target).c_str(),"wb");
  if(!f) return false;
  bool ok=std::fwrite(bytes.data(),1,bytes.size(),f)==bytes.size() && !std::fflush(f) && !fsync(fileno(f));
  if(std::fclose(f) || !ok) return false;
  return read(root,target).sequence==sequence;
}
}
