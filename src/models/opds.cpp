#include "models/opds.hpp"
#include "pugixml.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <string_view>

namespace Opds {
namespace {
using View = std::string_view;
constexpr View ATOM = "http://www.w3.org/2005/Atom";
bool safeUrl(View url) {
  if (url.size() > MAX_URL)
    return false;
  for (unsigned char c : url)
    if (c <= 32 || c >= 127 || c == '\\')
      return false;
  return true;
}
std::string lower(std::string text) {
  for (auto &c : text)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return text;
}
std::string origin(View url) {
  if (!url.starts_with("https://"))
    return {};
  auto end = url.find_first_of("/?#", 8);
  auto authority = url.substr(8, end == View::npos ? end : end - 8);
  if (authority.empty() ||
      authority.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-.:[]") !=
          View::npos)
    return {};
  auto host = authority;
  View port;
  if (authority.front() == '[') {
    auto close = authority.find(']');
    if (close == View::npos || close <= 1 ||
        authority.substr(1, close - 1).find_first_not_of("0123456789abcdefABCDEF:.") != View::npos)
      return {};
    host = authority.substr(0, close + 1);
    if (close + 1 < authority.size()) {
      if (authority[close + 1] != ':')
        return {};
      port = authority.substr(close + 2);
      if (port.empty())
        return {};
    }
  } else {
    auto colon = authority.find(':');
    if (colon != View::npos) {
      host = authority.substr(0, colon);
      port = authority.substr(colon + 1);
      if (port.empty())
        return {};
    }
    if (host.empty() || host.size() > 253 || host.front() == '.' || host.back() == '.' ||
        host.find("..") != View::npos || host.find_first_of("[]:") != View::npos)
      return {};
  }
  if (!port.empty()) {
    unsigned value = 0;
    auto [end, err] = std::from_chars(port.data(), port.data() + port.size(), value);
    if (err != std::errc{} || end != port.data() + port.size() || !value || value > 65535)
      return {};
    if (value != 443)
      return "https://" + lower(std::string(host)) + ":" + std::to_string(value);
  }
  return "https://" + lower(std::string(host));
}
bool named(pugi::xml_node node, View local, View ns = ATOM) {
  View name = node.name();
  auto split = name.find(':');
  if ((split == View::npos ? name : name.substr(split + 1)) != local)
    return false;
  std::string key = "xmlns";
  if (split != View::npos)
    key += ":" + std::string(name.substr(0, split));
  for (auto n = node; n; n = n.parent()) {
    if (auto attr = n.attribute(key.c_str()))
      return attr.value() == ns;
  }
  return false;
}
pugi::xml_node child(pugi::xml_node node, View local) {
  for (auto n : node.children())
    if (named(n, local))
      return n;
  return {};
}
bool bounded(pugi::xml_node n, unsigned depth, unsigned &count) {
  if (depth > 24 || ++count > 3500 || std::strlen(n.name()) > 100 || std::strlen(n.value()) > 8192 ||
      n.type() == pugi::node_doctype)
    return false;
  for (auto a : n.attributes())
    if (++count > 3500 || std::strlen(a.name()) > 100 || std::strlen(a.value()) > MAX_URL)
      return false;
  for (auto c : n.children())
    if (!bounded(c, depth + 1, count))
      return false;
  return true;
}
std::string baseAt(pugi::xml_node n, const std::string &base) {
  auto a = n.attribute("xml:base");
  return a ? resolve(base, a.value()) : base;
}
bool token(View list, View needle) {
  while (!list.empty()) {
    auto end = list.find_first_of(" \t\r\n");
    if (list.substr(0, end) == needle)
      return true;
    if (end == View::npos)
      break;
    list.remove_prefix(end + 1);
  }
  return false;
}
std::string textOf(pugi::xml_node n, size_t limit) {
  std::string s = n.child_value();
  if (s.size() > limit) {
    size_t cut = limit;
    while (cut && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80)
      --cut;
    s.resize(cut);
  }
  return s;
}
} // namespace
std::string essence(std::string type) {
  type = type.substr(0, type.find(';'));
  auto end = type.find_last_not_of(" \t");
  if (end == std::string::npos)
    return {};
  auto start = type.find_first_not_of(" \t");
  return lower(type.substr(start, end - start + 1));
}
bool xmlType(const std::string &type) {
  auto mime = essence(type);
  return mime == "application/atom+xml" || mime == "application/xml" || mime == "text/xml";
}
std::string resolve(const std::string &base, const std::string &reference) {
  auto host = origin(base);
  if (!safeUrl(base) || !safeUrl(reference) || host.empty())
    return {};
  auto ref = reference.substr(0, reference.find('#'));
  if (ref.starts_with("//"))
    ref = "https:" + ref;
  auto colon = ref.find(':');
  if (colon != std::string::npos && colon < ref.find_first_of("/?")) {
    if (origin(ref) != host)
      return {};
    auto path = ref.find_first_of("/?", 8);
    ref = path == std::string::npos ? "/" : ref.substr(path);
    if (ref[0] == '?')
      ref.insert(0, "/");
  } else {
    auto start = base.find_first_of("/?#", 8);
    std::string path = start == std::string::npos ? "/" : base.substr(start);
    path = path.substr(0, path.find('#'));
    if (path.empty() || path[0] != '/')
      path.insert(0, "/");
    if (ref.empty())
      ref = path;
    else if (ref[0] == '?')
      ref = path.substr(0, path.find('?')) + ref;
    else if (ref[0] != '/') {
      path = path.substr(0, path.find('?'));
      ref = path.substr(0, path.rfind('/') + 1) + ref;
    }
  }
  auto query = ref.find('?');
  std::string suffix = query == std::string::npos ? "" : ref.substr(query);
  std::string path = ref.substr(0, query), normal;
  size_t i = 1;
  while (i <= path.size()) {
    size_t end = path.find('/', i);
    auto part = path.substr(i, end == std::string::npos ? end : end - i);
    if (part == "..") {
      if (!normal.empty())
        normal.erase(normal.rfind('/'));
    } else if (part != ".")
      normal += "/" + part;
    if (end == std::string::npos)
      break;
    i = end + 1;
  }
  if (normal.empty() || path.ends_with("/.") || path.ends_with("/.."))
    normal += "/";
  auto result = host + normal + suffix;
  return result.size() <= MAX_URL ? result : "";
}

std::string searchUrl(const std::string &base, const std::string &pattern, const std::string &query) {
  if (query.empty() || query.size() > 96 || pattern.empty())
    return {};
  auto target = resolve(base, pattern);
  auto pos = target.find("{searchTerms}");
  // Substitution is limited to a query or path on the original TLS origin.
  if (pos == target.npos || target.find('{') != pos || target.find('}') != pos + 12 ||
      target.find_first_of("{}", pos + 13) != target.npos)
    return {};
  constexpr char hex[] = "0123456789ABCDEF";
  std::string encoded;
  for (unsigned char c : query) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
        c == '.' || c == '~')
      encoded += c;
    else {
      encoded += '%';
      encoded += hex[c >> 4];
      encoded += hex[c & 15];
    }
  }
  target.replace(pos, 13, encoded);
  return resolve(base, target);
}
std::string decodeSearch(char *bytes, size_t size, const std::string &url) {
  constexpr View ns = "http://a9.com/-/spec/opensearch/1.1/";
  if (!size || size > 16384 || !bytes || View(bytes, size).find("<!DOCTYPE") != View::npos ||
      View(bytes, size).find('\0') != View::npos)
    return {};
  pugi::xml_document doc;
  if (!doc.load_buffer_inplace(bytes, size, pugi::parse_default, pugi::encoding_utf8))
    return {};
  auto root = doc.document_element();
  unsigned count = 0;
  if (!named(root, "OpenSearchDescription", ns) || !bounded(root, 0, count))
    return {};
  for (auto node : root.children()) {
    auto method = node.attribute("method");
    if (!named(node, "Url", ns) || !xmlType(node.attribute("type").value()) ||
        (method && lower(method.value()) != "get"))
      continue;
    auto target = resolve(baseAt(node, baseAt(root, url)), node.attribute("template").value());
    if (!searchUrl(url, target, "q").empty())
      return target;
  }
  return {};
}

const char *decode(char *bytes, size_t size, const std::string &url, size_t offset, Feed &out) {
  if (!bytes || !size || size > MAX_FEED || !safeUrl(url) || origin(url).empty())
    return "Catalog size or address is unsupported.";
  View raw(bytes, size);
  if (raw.find("<!DOCTYPE") != View::npos || raw.find('\0') != View::npos)
    return "Unsupported XML declaration.";
  pugi::xml_document doc;
  if (!doc.load_buffer_inplace(bytes, size, pugi::parse_default, pugi::encoding_utf8))
    return "Invalid catalog XML.";
  unsigned count = 0;
  auto root = doc.document_element();
  if (!bounded(root, 0, count))
    return "Catalog exceeds the reader limits.";
  const bool single = named(root, "entry");
  if (!single && !named(root, "feed"))
    return "Expected an OPDS 1 Atom catalog.";
  auto feedBase = single ? url : baseAt(root, url);
  Feed result;
  const auto author = child(root, "author");
  const View authorUri = child(author, "uri").child_value();
  if (!single && View(child(author, "name").child_value()) == "Kavita" &&
      authorUri == "https://www.kavitareader.com") {
    const View id = child(root, "id").child_value();
    if (id == "root") result.shelf = Shelf::KavitaRoot;
    else if (id == "libraries") result.shelf = Shelf::Libraries;
    else if (id.starts_with("library-")) result.shelf = Shelf::Library;
    else if (id.starts_with("series-")) result.shelf = Shelf::Series;
  }
  unsigned librarySections = 0;
  size_t index = 0;
  for (auto n = single ? root : root.first_child(); n; n = n.next_sibling()) {
    auto base = baseAt(n, feedBase);
    if (named(n, "link")) {
      auto target = resolve(base, n.attribute("href").value());
      auto rel = n.attribute("rel").value();
      if (token(rel, "search") && !target.empty()) {
        auto mime = essence(n.attribute("type").value());
        if (xmlType(mime) && !searchUrl(base, target, "q").empty())
          result.searchTemplate = target;
        else if (mime == "application/opensearchdescription+xml" && target.find_first_of("{}") == target.npos)
          result.searchDescription = target;
      }
      if (token(rel, "next"))
        result.next = target;
      if (token(rel, "previous") || token(rel, "prev"))
        result.previous = target;
    }
    if (!named(n, "entry"))
      continue;
    const auto position = index++;
    const bool visible = position >= offset && position - offset < PAGE_SIZE;
    if (position >= offset && !visible) result.more = true;
    const bool librarySection = result.shelf == Shelf::KavitaRoot && View(child(n, "id").child_value()) == "allLibraries";
    if (!visible && !librarySection) continue;
    Entry e;
    e.title = textOf(child(n, "title"), 180);
    e.author = textOf(child(child(n, "author"), "name"), 120);
    for (auto meta : n.children()) {
      constexpr View terms = "http://purl.org/dc/terms/", dc = "http://purl.org/dc/elements/1.1/";
      if (named(meta, "language", dc) || named(meta, "language", terms))
        e.language = textOf(meta, 40);
      if (named(meta, "publisher", dc) || named(meta, "publisher", terms))
        e.publisher = textOf(meta, 120);
      if (named(meta, "issued", terms) || named(meta, "date", dc))
        e.issued = textOf(meta, 48);
    }
    auto id = child(n, "id").child_value();
    if (std::strlen(id) <= MAX_URL)
      e.id = id;
    if (e.title.empty())
      e.title = "(Untitled)";
    unsigned acquisitionLinks = 0, navigationLinks = 0;
    for (auto link : n.children()) {
      if (!named(link, "link") || !link.attribute("href") || link.first_child())
        continue;
      auto target = resolve(baseAt(link, base), link.attribute("href").value());
      auto rel = link.attribute("rel").value();
      auto type = essence(link.attribute("type").value());
      if (token(rel, "http://opds-spec.org/acquisition") || token(rel, "http://opds-spec.org/acquisition/open-access"))
        ++acquisitionLinks;
      if (!e.id.empty() && type == "application/epub+zip" &&
          (token(rel, "http://opds-spec.org/acquisition") ||
           token(rel, "http://opds-spec.org/acquisition/open-access"))) {
        e.acquisition = target;
        e.advertisedBytes = 0;
        std::string_view raw = link.attribute("length").value();
        uint64_t value = 0;
        auto [end, err] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
        if (err == std::errc{} && end == raw.data() + raw.size())
          e.advertisedBytes = value;
      }
      if (xmlType(type) && (!*rel || token(rel, "subsection") || token(rel, "alternate"))) {
        ++navigationLinks;
        e.navigation = target;
      }
    }
    e.multipleTargets = navigationLinks + acquisitionLinks > 1;
    if (librarySection) {
      ++librarySections;
      result.librariesLink = !e.multipleTargets && acquisitionLinks == 0 ? e.navigation : "";
      result.librariesOffset = position / PAGE_SIZE * PAGE_SIZE;
    }
    if (visible) result.rows.push_back(std::move(e));
  }
  if (librarySections != 1) result.librariesLink.clear();
  out = std::move(result);
  return nullptr;
}
Follow quickLink(const Feed &feed, bool openingRoot) {
  if (openingRoot && feed.shelf == Shelf::KavitaRoot && !feed.librariesLink.empty() &&
      feed.librariesOffset / PAGE_SIZE + 1 <= 12)
    return Follow::Libraries;
  if ((feed.shelf != Shelf::Libraries && feed.shelf != Shelf::Library && feed.shelf != Shelf::Series) ||
      feed.rows.size() != 1 || feed.more || !feed.next.empty() || !feed.previous.empty() || feed.rows[0].multipleTargets)
    return Follow::None;
  const auto &only = feed.rows[0];
  if (!only.navigation.empty() && only.acquisition.empty()) return Follow::OnlyFolder;
  if (feed.shelf == Shelf::Series && !only.acquisition.empty() && only.navigation.empty()) return Follow::OnlyEdition;
  return Follow::None;
}
} // namespace Opds
