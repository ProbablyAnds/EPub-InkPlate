#pragma once
// Host adapter for the actual HTTP dispatcher: Unix socketpair, a temporary card,
// and an index adapter whose failure boundary can be explicitly exercised.
#include <chrono>
#include <filesystem>
#include <set>
#include <sys/socket.h>
#include <unistd.h>
namespace PairedFixture {
inline std::string root;inline std::string card="fixture-card";
inline bool failIndex=false;
}
inline int64_t esp_timer_get_time(){
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline constexpr char companion[]="<!doctype html><title>Pair with reader</title>";
namespace CardStorage {inline std::string volumeId(bool){return PairedFixture::card;}}
namespace Catalog {
inline Opds::Storage storage(){
  return {PairedFixture::root,PairedFixture::root+"/books",[]{return uint64_t(64*1024*1024);},
    [](const std::string &){return false;},[]{return false;},[](bool){return PairedFixture::card;}};
}
}
inline struct PairedIndex {
  std::set<std::string> files;
  int findByFilename(const char *file) const{return files.contains(file)?0:-1;}
  bool refresh(char *file,int16_t &index,bool,bool showProgress) {
    if(PairedFixture::failIndex || showProgress || !std::filesystem::is_regular_file(Catalog::storage().books+"/"+file))return false;
    files.insert(file);index=0;return true;
  }
} booksDir;
