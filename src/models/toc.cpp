// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

// #undef DEBUGGING
// #define DEBUGGING 1

#include "models/toc.hpp"
#include "models/derived_cache.hpp"
#include "models/epub_path.hpp"
#include "models/page_locs.hpp"
#include <algorithm>
#include <cctype>
#include <vector>

// Defined in epub.cpp

extern auto packagePred(xml_node node) -> bool;
extern auto metadataPred(xml_node node) -> bool;
extern auto manifestPred(xml_node node) -> bool;
auto itemPred(xml_node node) -> bool;
auto spinePred(xml_node node) -> bool;
auto itemrefPred(xml_node node) -> bool;
auto xmlnsPred(xml_attribute attr) -> bool;

extern auto oneByAttr(xml_node n, const char *name1, const char *name2, const char *attr,
                      const char *value) -> xml_node;

auto TOC::buildFilename(EPubPtr &epub) -> HimemString {
  HimemString epubFilename = epub->getCurrentFilename();
  return epubFilename.substr(0, epubFilename.find_last_of('.')) + ".toc";
}

namespace {
bool openCache(SimpleDB &db,HimemString name) {
  struct stat st{};
  if (stat(name.c_str(),&st)) {
    if (errno!=ENOENT) return false;
    name += ".bak";
    if (stat(name.c_str(),&st)) return false;
  }
  return S_ISREG(st.st_mode) && db.open(name);
}
}

auto TOC::load(EPubPtr &epub) -> bool {
  LOG_D("load()");
  HimemString filename = buildFilename(epub);
  clean();

  LOG_D("Reading toc: {}.", filename);

  if (!openCache(*db,filename)) {
    LOG_E("Can't open toc: {}", filename);
    return false;
  }

  // We first verify if the database content is of the current version

  bool          versionOk = false;
  VersionRecord versionRecord;

  if (db->getRecordCount() > 0) {
    db->gotoFirst();
    if (db->getRecordSize() == sizeof(versionRecord)) {
      db->getRecord(&versionRecord, sizeof(versionRecord));
      if ((versionRecord.version == TOC_DB_VERSION) &&
          (std::strncmp(versionRecord.appName, TOC_NAME,sizeof(versionRecord.appName)) == 0) &&
          std::string_view(versionRecord.edition,strnlen(versionRecord.edition,sizeof(versionRecord.edition))) == epub->getEditionDigest()) {
        versionOk = true;
      }
    }
  }

  if (!versionOk) {
    LOG_E("Toc is of a wrong version or is empty");
    db->close();
    return false;
  }

  if (db->gotoNext()) {
    charBufferSize = db->getRecordSize();
    if (charBufferSize > 0) {
      charBuffer = makeUniqueHimem<char[]>(charBufferSize);
      if (db->getRecord(charBuffer.get(), charBufferSize)) {
        uint16_t count = db->getRecordCount() - 2;
        if (count > 0) {
          entries.resize(count);
          uint16_t idx = 0;
          while ((idx < count) && db->gotoNext()) {
            if (db->getRecordSize() == sizeof(EntryRecord)) {
              if (!db->getRecord(&entries[idx], sizeof(EntryRecord))) { break; }
              const size_t offset = reinterpret_cast<size_t>(entries[idx].label);
              if (offset >= charBufferSize || !std::memchr(charBuffer.get()+offset,0,charBufferSize-offset)) break;
              entries[idx].label = charBuffer.get() + offset;
              ++idx;
            } else {
              LOG_E("DB corrupted.");
              break;
            }
          }
          if (idx != count) {
            LOG_E("The toc has been partially read: {} records.", idx);
          } else {
            ready = compacted = saved = true;
          }
        } else {
          LOG_E("DB empty.");
        }
      } else {
        LOG_E("Unable to get char buffer content.");
      }
    } else {
      LOG_D("Toc db seems to be empty.");
      ready = compacted = saved = true;
    }
  } else {
    LOG_D("Toc db is empty.");
    ready = compacted = saved = true;
  }

  db->close();

  #if DEBUGGING
    show();
  #endif

  if (ready) { LOG_D("Reading toc completed. Entry count: {}.", entries.size()); }
  #if EPUB_INKPLATE_BUILD && (LOG_LOCAL_LEVEL == ESP_LOG_VERBOSE)
    ESP::show_heaps_info();
  #endif
  return ready;
}

auto TOC::save(HimemString epubFilename,std::string_view digest) -> bool {
  LOG_D("save()");
  if (saved) { return true; }

  HimemString filename = epubFilename.substr(0, epubFilename.find_last_of('.')) + ".toc";

  if (!compact()) { return false; }

  const HimemString pending = filename + ".new";
  if (db->create(pending)) {
    VersionRecord versionRecord;
    if (digest.size() <= 64) std::memcpy(versionRecord.edition,digest.data(),digest.size());
    strcpy(versionRecord.appName, TOC_NAME);
    versionRecord.version = TOC_DB_VERSION;

    if (db->addRecord(&versionRecord, sizeof(VersionRecord))) {
      if (db->addRecord(charBuffer.get(), charBufferSize)) {
        uint16_t idx;
        for (idx = 0; idx < entries.size(); ++idx) {
          EntryRecord e = entries[idx];
          e.label       = e.label - (size_t)charBuffer.get();
          if (!db->addRecord(&e, sizeof(EntryRecord))) {
            LOG_E("Unable to add entry record.");
            break;
          }
        }
        ready = saved = (idx == entries.size());
      } else {
        LOG_E("Unable to save charBuffer.");
      }
    } else {
      LOG_E("Unable to save version record.");
    }
  } else {
    LOG_E("Unable to create toc db.");
  }

  saved = saved && db->sync();
  db->close();
  if (saved) saved = DerivedCache::publishCache(pending.c_str(),filename.c_str());


  #if DEBUGGING
    show();
  #endif

  return saved;
}

namespace {
std::string_view local(const char *n) {
  std::string_view name(n);
  return name.substr(name.find_last_of(':') + 1);
}
bool token(std::string_view list, std::string_view sought) {
  while (!list.empty()) {
    size_t start = list.find_first_not_of(" \t\r\n");
    if (start == list.npos) return false;
    list.remove_prefix(start);
    size_t end = list.find_first_of(" \t\r\n");
    if (list.substr(0,end) == sought) return true;
    if (end == list.npos) break;
    list.remove_prefix(end);
  }
  return false;
}
std::string labelText(pugi::xml_node n, unsigned depth = 0) {
  if (depth > 20) return {};
  std::string s;
  for (auto child : n.children()) {
    if (child.type() == pugi::node_pcdata || child.type() == pugi::node_cdata) s += child.value();
    else s += labelText(child,depth + 1);
    if (s.size() >= 512) break;
  }
  return s;
}
pugi::xml_node childNamed(pugi::xml_node parent, std::string_view name) {
  for (auto n : parent.children()) if (local(n.name()) == name) return n;
  return {};
}
}

void TOC::addTarget(const std::string &label, std::string_view href, uint8_t level) {
  if (entries.size() >= 2048 || label.empty() || href.empty()) return;
  auto hash = href.find('#');
  auto path = href.substr(0,hash);
  std::string fragment;
  if (hash != href.npos && !EpubPath::decode(href.substr(hash+1),fragment,false)) return;
  const auto base = navFilename.substr(0,navFilename.find_last_of('/')+1);
  auto target = path.empty() ? navFilename : EpubPath::resolve(base,path);
  if (target.empty()) return;
  auto package = document->getOpf().find_child(packagePred);
  std::string_view id;
  for (auto n : package.find_child(manifestPred).children()) {
    if (document->filenameLocate(n.attribute("href").value()).c_str() == target) { id = n.attribute("id").value(); break; }
  }
  if (id.empty()) return;
  int16_t index = 0;
  for (auto n : package.find_child(spinePred).children()) {
    if (id == n.attribute("idref").value()) {
      EntryRecord entry;
      size_t len = std::min<size_t>(label.size(),512);
      if (len < label.size()) while (len && (uint8_t(label[len]) & 0xc0) == 0x80) --len;
      entry.label = charPool->allocate(len+1);
      if (!entry.label) return;
      std::memcpy(entry.label,label.data(),len); entry.label[len] = 0;
      entry.level = level;
      entry.pageId = PageId(index,fragment.empty() ? 0 : -1);
      if (!fragment.empty()) {
        infos.emplace(std::make_pair(index,fragment),uint16_t(entries.size()));
        someIds = true;
      }
      entries.push_back(entry);
      return;
    }
    ++index;
  }
}

void TOC::navList(pugi::xml_node list, uint8_t level) {
  if (level >= 15 || entries.size() >= 2048) return;
  for (auto li : list.children()) {
    if (local(li.name()) != "li") continue;
    if (auto a = childNamed(li,"a")) addTarget(labelText(a),a.attribute("href").value(),level);
    if (auto nested = childNamed(li,"ol")) navList(nested,level+1);
  }
}

bool TOC::doNavPoints(pugi::xml_node &node, uint8_t level) {
  if (level >= 15 || entries.size() >= 2048) return true;
  for (auto point = node; point; point = point.next_sibling()) {
    if (local(point.name()) != "navPoint") continue;
    auto label = childNamed(childNamed(point,"navLabel"),"text");
    addTarget(labelText(label),childNamed(point,"content").attribute("src").value(),level);
    auto nested = childNamed(point,"navPoint");
    if (nested) doNavPoints(nested,level+1);
  }
  return true;
}

bool TOC::loadFromEpub(EPub &epub) {
  clean();
  document = &epub;
  auto manifest = epub.getOpf().find_child(packagePred).find_child(manifestPred);
  pugi::xml_node nav, ncx;
  for (auto n : manifest.children()) {
    if (token(n.attribute("properties").value(),"nav")) nav = n;
    if (std::string_view(n.attribute("media-type").value()) == "application/x-dtbncx+xml") ncx = n;
  }
  if (!nav && !ncx) return true;
  charPool = CharPool::Make();
  if (!charPool) return false;
  for (auto item : {nav,ncx}) {
    if (!item) continue;
    navFilename = item.attribute("href").value();
    uint32_t size{};
    auto data = epub.retrieveFile(navFilename.c_str(),size);
    if (!data) continue;
    navFilename = epub.filenameLocate(navFilename.c_str()).c_str();
    pugi::xml_document doc;
    if (!doc.load_buffer_inplace(data.get(),size)) continue;
    if (item == nav) {
      auto tocNav = doc.find_node([](pugi::xml_node n) {
        if (local(n.name()) != "nav") return false;
        for (auto a : n.attributes()) if (local(a.name()) == "type" && token(a.value(),"toc")) return true;
        return false;
      });
      if (auto list = childNamed(tocNav,"ol")) navList(list,0);
    } else {
      auto points = childNamed(childNamed(doc.document_element(),"navMap"),"navPoint");
      if (points) doNavPoints(points,0);
    }
    if (!entries.empty()) return true;
  }
  return true;
}

auto TOC::compact() -> bool {
  LOG_D("compact()");

  if (compacted) { return true; }

  charBuffer.reset();
  charBufferSize = 0;

  if (!entries.empty()) {
    for (auto &e : entries) {
      const size_t labelLen = strlen(e.label) + 1;
      if (labelLen > (std::numeric_limits<size_t>::max() - charBufferSize)) {
        LOG_E("TOC compact size overflow.");
        return false;
      }
      charBufferSize += labelLen;
    }

    if (charBufferSize > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
      LOG_E("TOC compact size too large: {}", static_cast<unsigned>(charBufferSize));
      return false;
    }

    charBuffer = makeUniqueHimem<char[]>(charBufferSize);
    if (!charBuffer) { return false; }

    char *buff = charBuffer.get();
    for (auto &e : entries) {
      strcpy(buff, e.label);
      e.label = buff;
      buff += strlen(buff) + 1;
    }
  }

  charPool.reset();
  infos.clear();

  compacted = true;
  return true;
}

auto TOC::clean() -> void {
  LOG_D("clean()");

  charPool.reset();
  charBuffer.reset();

  infos.clear();
  entries.clear();

  ready     = false;
  compacted = false;
  saved     = false;
  someIds   = false;
}

auto TOC::set(std::string &id, int32_t currentOffset) -> void {
  auto itemrefIndex = pageLocs.getCurrentItemrefIndex();
  if (itemrefIndex < 0) { return; }

  auto [first,end] = infos.equal_range({itemrefIndex,id});
  for (; first != end; ++first) entries[first->second].pageId.offset = currentOffset;
}

auto TOC::set(int32_t currentOffset) -> void {
  auto itemrefIndex = pageLocs.getCurrentItemrefIndex();
  if (itemrefIndex < 0) { return; }
  for (auto &e : entries) {
    if (e.pageId.itemrefIndex == itemrefIndex) { e.pageId.offset=currentOffset; break; }
  }
}

auto TOC::exists(const HimemString &epubFilename,std::string_view digest) -> bool {
  HimemString filename = epubFilename.substr(0, epubFilename.find_last_of('.')) + ".toc";
  auto        db              = SimpleDB::Make();
  if (!db || !openCache(*db,filename)) return false;

  VersionRecord versionRecord;
  bool          ok = false;

  if ((db->getRecordCount() > 0) && db->gotoFirst() &&
      (db->getRecordSize() == sizeof(versionRecord)) &&
      db->getRecord(&versionRecord, sizeof(versionRecord)) &&
      (versionRecord.version == TOC_DB_VERSION) && !std::strncmp(versionRecord.appName,TOC_NAME,sizeof(versionRecord.appName)) &&
      std::string_view(versionRecord.edition,strnlen(versionRecord.edition,sizeof(versionRecord.edition))) == digest) {
    ok = true;
  }

  db->close();
  return ok;
}

#if DEBUGGING

  auto TOC::show() -> void {
    std::cout << "----- Table of Content: -----" << std::endl;

    for (auto &e : entries) {
      std::cout << e.label << " : [" << e.pageId.itemrefIndex << ", " << e.pageId.offset << "]"
                << std::endl;
    }

    std::cout << "----- End TOC -----" << std::endl;
  }

  auto TOC::showInfo() -> void {
    std::cout << "----- TOC Infos -----" << std::endl;

    for (auto &e : infos) {
      std::cout << "Id: " << e.first.second << ", "
                << "Item index: " << e.first.first << ", "
                << "TOC Entry index: " << e.second << std::endl;
    }

    std::cout << "----- End TOC Infos -----" << std::endl;
  }

#endif