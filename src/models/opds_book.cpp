#include "models/opds.hpp"
#include "models/local_edition_details.hpp"
#include <climits>
#include "epub_zip_reader.h"
#include "pugixml.hpp"
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
#include "esp_heap_caps.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {
constexpr unsigned maxAllocation = 256 * 1024;
void *allocate(void *, size_t n, size_t bytes) {
  if (!bytes || n > maxAllocation / bytes) return nullptr;
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
  return heap_caps_calloc(n, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  return calloc(n, bytes);
#endif
}
void *resize(void *, void *p, size_t n, size_t bytes) {
  if (!bytes || n > maxAllocation / bytes) return nullptr;
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
  return heap_caps_realloc(p, n * bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  return realloc(p, n * bytes);
#endif
}
size_t readAt(void *arg, mz_uint64 at, void *buf, size_t len) {
  FILE *f = static_cast<FILE *>(arg);
  return at <= LONG_MAX && !fseek(f, static_cast<long>(at), SEEK_SET) ? fread(buf, 1, len, f) : 0;
}
size_t discard(void *, mz_uint64, const void *, size_t n) { return n; }
struct Archive {
  mz_zip_archive zip{};
  std::unique_ptr<tinfl_decompressor, decltype(&free)> inflater{nullptr, free};
  bool extractTo(unsigned index, mz_file_write_func write, void *context) {
    if (!inflater)
      inflater.reset(static_cast<tinfl_decompressor *>(allocate(nullptr, 1, sizeof(tinfl_decompressor))));
    return inflater && mz_zip_reader_extract_to_callback_with_inflater(&zip, index, write, context, 0, inflater.get());
  }
  ~Archive() { if (zip.m_pState) mz_zip_reader_end(&zip); }
  bool open(FILE *file,long size) {
    zip.m_pRead=readAt;zip.m_pIO_opaque=file;
    zip.m_pAlloc=allocate;zip.m_pRealloc=resize;
    zip.m_pFree=[](void *,void *p){free(p);};
    return size>0 && mz_zip_reader_init(&zip,size,0);
  }
  bool extract(const std::string &path, size_t limit, std::string &out) {
    int idx = mz_zip_reader_locate_file(&zip, path.c_str(), nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
    mz_zip_archive_file_stat stat{};
    if (idx < 0 || !mz_zip_reader_file_stat(&zip, idx, &stat) || !stat.m_uncomp_size || stat.m_uncomp_size > limit) return false;
    out.resize(static_cast<size_t>(stat.m_uncomp_size));
    return extractTo(idx, [](void *arg, mz_uint64 offset, const void *bytes, size_t count) -> size_t {
      auto &destination = *static_cast<std::string *>(arg);
      if (offset > destination.size() || count > destination.size() - offset) return 0;
      memcpy(destination.data() + static_cast<size_t>(offset), bytes, count);
      return count;
    }, &out);
  }
};
pugi::xml_node child(pugi::xml_node p, const std::string &local) {
  for (auto n : p.children()) {
    std::string_view name = n.name();
    if (name.substr(name.find(':') + 1) == local) return n;
  }
  return {};
}
bool load(pugi::xml_document &doc, std::string &s) {
  return s.find("<!DOCTYPE") == s.npos && s.find('\0') == s.npos &&
         doc.load_buffer_inplace(s.data(), s.size(), pugi::parse_default, pugi::encoding_utf8);
}
bool readPackage(Archive &archive,std::string &path,std::string &buffer,pugi::xml_document &opf) {
  if(!archive.extract("META-INF/container.xml",16384,buffer)) return false;
  pugi::xml_document container;
  if(!load(container,buffer)) return false;
  auto files=child(child(container,"container"),"rootfiles");
  for(auto item:files.children()) {
    if(std::string_view(item.attribute("media-type").value())=="application/oebps-package+xml") {
      path=item.attribute("full-path").value();break;
    }
  }
  if(path.empty()) path=child(files,"rootfile").attribute("full-path").value();
  container.reset();
  return !path.empty() && archive.extract(path,128*1024,buffer) && load(opf,buffer);
}
}

LocalEdition::Details LocalEdition::describe(const char *path) {
  Details data;
  auto closeFile=[](FILE *f){std::fclose(f);};
  std::unique_ptr<FILE,decltype(closeFile)> file(std::fopen(path,"rb"),closeFile);
  if(!file || fseek(file.get(),0,SEEK_END)) return data;
  Archive archive;
  if(!archive.open(file.get(),ftell(file.get()))) return data;
  std::string package,buffer;
  pugi::xml_document opf;
  if(!readPackage(archive,package,buffer,opf)) return data;
  auto metadata=child(child(opf,"package"),"metadata");
  data.title=child(metadata,"title").text().get();
  data.publisher=child(metadata,"publisher").text().get();
  data.date=child(metadata,"date").text().get();
  for(auto item:metadata.children()) {
    std::string_view name=item.name();name=name.substr(name.find(':')+1);
    if(name=="creator") {
      if(!data.authors.empty()) data.authors+=", ";
      data.authors+=item.text().get();
    }
    if(name=="meta") {
      std::string_view key=item.attribute("name").value(),prop=item.attribute("property").value();
      if(key=="calibre:series") data.series=item.attribute("content").value();
      if(prop=="belongs-to-collection" && data.series.empty()) data.series=item.text().get();
      if(prop=="schema:bookEdition") data.edition=item.text().get();
    }
  }
  return data;
}

bool Opds::validateBook(const char *path) {
  auto closeFile = [](FILE *f) { fclose(f); };
  std::unique_ptr<FILE, decltype(closeFile)> file(fopen(path, "rb"), closeFile);
  if (!file || fseek(file.get(), 0, SEEK_END)) return false;
  long size = ftell(file.get());
  if (size <= 0 || static_cast<size_t>(size) > MAX_BOOK) return false;
  Archive archive;
  auto &zip = archive.zip;
  if (!archive.open(file.get(),size) || zip.m_total_files > 1500 ||
      mz_zip_reader_locate_file(&zip, "META-INF/encryption.xml", nullptr, 0) >= 0) return false;
  mz_uint64 total = 0;
  for (unsigned i = 0; i < zip.m_total_files; ++i) {
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&zip, i, &stat) || (stat.m_bit_flag & 1) ||
        (stat.m_method != 0 && stat.m_method != 8) || stat.m_uncomp_size > 4 * 1024 * 1024 ||
        mz_zip_reader_get_filename(&zip, i, nullptr, 0) > 240) return false;
    total += stat.m_uncomp_size;
    if (total > 48 * 1024 * 1024 || !archive.extractTo(i, discard, nullptr)) return false;
  }
  std::string buf;
  if (!archive.extract("mimetype",20,buf) || buf!="application/epub+zip") return false;
  std::string package;
  pugi::xml_document opf;
  if(!readPackage(archive,package,buf,opf)) return false;
  auto root = child(opf, "package");
  auto manifest = child(root, "manifest");
  auto spine = child(root, "spine");
  auto ref = child(spine, "itemref").attribute("idref").value();
  if (!*ref) return false;
  auto item = manifest.find_child_by_attribute("id", ref);
  std::string href = item.attribute("href").value();
  if (href.empty() || (std::string_view(item.attribute("media-type").value()) != "application/xhtml+xml")) return false;
  auto pathToSpine = resolve("https://epub.local/" + package, href);
  if (!pathToSpine.starts_with("https://epub.local/")) return false;
  std::string chapter;
  if (!archive.extract(pathToSpine.substr(19), 256 * 1024, chapter)) return false;
  pugi::xml_document content;
  // XHTML books can include a harmless standard HTML doctype. The parser does
  // not load external entities; reject an internal subset.
  return chapter.find("<!ENTITY") == chapter.npos && chapter.find('\0') == chapter.npos &&
         content.load_buffer_inplace(chapter.data(), chapter.size()) && child(child(content, "html"), "body");
}
