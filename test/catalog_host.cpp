#include "models/opds_import.hpp"
#include "models/catalog_queue.hpp"
#include "models/upload_gate.hpp"
#include "models/upload_http.hpp"
#include "models/card_writer.hpp"
#include "models/private_route.hpp"
#include "controllers/native_catalog_target.hpp"
#include "epub_zip_reader.h"
#include <curl/curl.h>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <csignal>
#include <sys/resource.h>

namespace fs = std::filesystem;
namespace {
struct Request {
  const Opds::Sink *sink;
  size_t limit, received{};
  const char *error{};
};
size_t receive(char *p, size_t width, size_t count, void *arg) {
  auto &req = *static_cast<Request *>(arg);
  auto n = width * count;
  if (n > req.limit - req.received) return 0;
  req.received += n;
  req.error = (*req.sink)(p, n);
  return req.error ? 0 : n;
}
Opds::Transfer curlGet(const char *ca) {
  return [ca](const std::string &url, size_t limit, bool book, const Opds::Sink &sink, std::string &final)->const char * {
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(), curl_easy_cleanup);
    auto handle = client.get();
    Request req{&sink, limit};
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_PROXY, "");
    curl_easy_setopt(handle, CURLOPT_CAINFO, ca);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 6L);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &req);
    auto code = curl_easy_perform(handle);
    if (req.error) return req.error;
    if (code != CURLE_OK) return "transfer";
    long status = 0;
    char *type = nullptr;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(handle, CURLINFO_CONTENT_TYPE, &type);
    if (status != 200 || !type) return "http";
    if (book ? Opds::essence(type) != "application/epub+zip" : !Opds::xmlType(type)) return "media";
    final = url;
    return nullptr;
  };
}
void check(bool result, const char *step) {
  if (!result) { std::cerr << "FAIL " << step << std::endl; std::exit(1); }
  std::cout << "PASS " << step << '\n';
}
void verifyInflaterWorkspace() {
  std::ifstream input("test/fixtures/minimal.epub", std::ios::binary);
  std::string data((std::istreambuf_iterator<char>(input)), {});
  mz_zip_archive zip{};
  check(mz_zip_reader_init_mem(&zip, data.data(), data.size(), 0), "open compressed EPUB for workspace checks");
  auto index = mz_zip_reader_locate_file(&zip, "META-INF/container.xml", nullptr, 0);
  mz_zip_archive_file_stat entry{};
  assert(index >= 0 && mz_zip_reader_file_stat(&zip, index, &entry) && entry.m_method == 8);
  auto accept = [](void *, mz_uint64, const void *, size_t count) { return count; };
  tinfl_decompressor inflater{};
  auto alloc = zip.m_pAlloc;
  zip.m_pAlloc = [](void *, size_t, size_t) -> void * { return nullptr; };
  check(!mz_zip_reader_extract_to_callback_with_inflater(&zip, index, accept, nullptr, 0, nullptr) &&
        !mz_zip_reader_extract_to_callback_with_inflater(&zip, index, accept, nullptr, 0, &inflater),
        "missing inflater or transfer workspace fails without an internal stack fallback");
  std::string output(entry.m_uncomp_size, 0);
  check(mz_zip_reader_extract_to_mem_no_alloc(&zip, index, output.data(), output.size(), 0, nullptr, 0),
        "original no-allocation ZIP extraction works with allocation disabled");
  zip.m_pAlloc = alloc;
  check(mz_zip_reader_extract_to_callback_with_inflater(&zip, index, accept, nullptr, 0, &inflater),
        "same archive and inflater recover after refused allocation");
  mz_zip_reader_end(&zip);
}

}
void checkQuickCatalog() {
  const std::string author="<author><name>Kavita</name><uri>https://www.kavitareader.com</uri></author>";
  const std::string folder="<entry><id>7</id><title>Book</title><link rel='subsection' type='application/atom+xml' href='opaque-folder'/></entry>";
  const std::string libs="<entry><id>allLibraries</id><title>Bibliothèques</title><link rel='subsection' type='application/atom+xml' href='opaque-index'/></entry>";
  const std::string epub="<entry><id>9</id><title>Volume</title><link rel='http://opds-spec.org/acquisition' type='application/epub+zip' href='opaque-book'/></entry>";
  auto decode=[&](std::string id,std::string content, bool known=true) {
    Opds::Feed feed;
    auto xml="<feed xmlns='http://www.w3.org/2005/Atom'><id>"+id+"</id>"+(known?author:"")+content+"</feed>";
    assert(!Opds::decode(xml.data(),xml.size(),"https://example.test/start",0,feed));
    return feed;
  };
  std::string many;
  for (size_t i=0;i<Opds::PAGE_SIZE;++i) many+=folder;
  const auto root=decode("root",many+libs);
  using enum Opds::Follow;
  assert(Opds::quickLink(root,true)==Libraries && root.librariesLink=="https://example.test/opaque-index" &&
         root.librariesOffset==Opds::PAGE_SIZE && root.rows.size()==Opds::PAGE_SIZE);
  assert(Opds::quickLink(root,false)==None && Opds::quickLink(decode("root",libs+libs),true)==None &&
         Opds::quickLink(decode("root",libs,false),true)==None);
  auto unsafe=libs;
  unsafe.replace(unsafe.find("opaque-index"),12,"https://other.test/catalog");
  assert(Opds::quickLink(decode("root",unsafe),true)==None);
  assert(Opds::quickLink(decode("libraries",folder+folder),false)==None &&
         Opds::quickLink(decode("library-X",folder),false)==OnlyFolder &&
         Opds::quickLink(decode("series-7",epub),false)==OnlyEdition &&
         Opds::quickLink(decode("series-7",epub+epub),false)==None &&
         Opds::quickLink(decode("generic",folder),false)==None);
  const auto paged=decode("library-X",folder+"<link rel='next' href='page-two'/>");
  assert(Opds::quickLink(paged,false)==None &&
         Opds::quickLink(decode("library-X",folder+"<link rel='prev' href='page-one'/>"),false)==None);
  auto formats=epub;
  formats.insert(formats.find("</entry>"),"<link rel='http://opds-spec.org/acquisition' type='application/pdf' href='another-format'/>");
  assert(Opds::quickLink(decode("series-7",formats),false)==None);
  std::cout<<"PASS localized offset library links and safe singleton shortcuts preserve multi-library, title, format and page choices\n";
}
int main(int argc, char **argv) {
  assert(argc == 5);
  checkQuickCatalog();
  verifyInflaterWorkspace();
  std::string url = argv[1], digest = argv[3], root = argv[4];
  auto get = curlGet(argv[2]);
  const auto none = []{ return false; };
  const std::string books = root + "/books";
  fs::create_directory(books);
  Opds::Storage s{root, books, [] { return uint64_t(40 * 1024 * 1024); }, [](const auto &){ return false; }, none};
  Opds::Feed main, publications, extras;
  check(!Opds::fetchFeed(get, url, 0, main) && main.rows.size() == 1, "TLS generic XML root");
  check(!Opds::fetchFeed(get, main.rows[0].navigation, 0, publications) && publications.rows.size() == 2, "xml:base navigation");
  auto a = publications.rows[0], b = publications.rows[1];
  check(a.title == b.title && a.author != b.author && a.id != b.id && b.acquisition.ends_with("/files/b"), "duplicate titles and direct EPUB selection");
  check(!Opds::fetchFeed(get, publications.next, 0, extras) && extras.rows.size() == 3, "relative pagination");
  for (const char *unsupported : {"bad-xml", "html", "opds2"})
    check(Opds::fetchFeed(get, Opds::resolve(url,unsupported), 0, main), unsupported);
  check(Opds::fetchFeed(curlGet("/dev/null"), url, 0, main), "untrusted CA blocked");
  check(Opds::resolve(url,"https://invalid.example/").empty() && Opds::resolve(url,"http://127.0.0.1/private").empty() &&
        Opds::resolve(url,"//invalid.example/").empty(), "origin and downgrade checks");
  check(Opds::resolve(url,"?page=2") == url+"?page=2" && Opds::resolve(url,"../catalog/root#entry") == url, "relative page resolution");
  auto parse = [&](std::string xml, size_t skip, Opds::Feed &feed){ return Opds::decode(xml.data(), xml.size(), url, skip, feed); };
  check(parse("<feed/>", 0, main) && parse("<!DOCTYPE feed><feed/>", 0, main) && parse("<feed", 0, main), "namespace, doctype and malformed XML rejected");
  std::string many = "<atom:feed xmlns:atom='http://www.w3.org/2005/Atom'>";
  for (int i=0; i<10; ++i) many += "<atom:entry><atom:title>"+std::to_string(i)+"</atom:title></atom:entry>";
  many += "</atom:feed>";
  check(!parse(many,0,main) && main.rows.size()==6 && main.more && !parse(many,6,main) && main.rows.size()==4 && !main.more, "bounded continuation");
  check(Opds::validateBook("test/fixtures/minimal.epub") && !Opds::validateBook("test/fixtures/no_container.epub") &&
        !Opds::validateBook("test/fixtures/bad_mimetype.epub"), "ZIP, container, EPUB mimetype and spine validation");
  std::string name;
  check(Opds::importBook(s, get, url, extras.rows[0], name, none) && fs::is_empty(books), "truncated transfer leaves shelf empty");
  check(Opds::importBook(s, get, url, extras.rows[1], name, none) && fs::is_empty(books), "denied transfer leaves shelf empty");
  check(Opds::importBook(s, get, url, extras.rows[2], name, none) && fs::is_empty(books), "corrupt ZIP rejected");
  unsigned count = 0;
  auto err = Opds::importBook(s, get, url, b, name, [&]{return ++count > 1;});
  check(err && !strcmp(err, "Download cancelled.") && fs::is_empty(books), "cancel after response begins");
  auto tiny = s; tiny.available = []{return 512ULL;};
  check(Opds::importBook(tiny,get,url,b,name,none) && fs::is_empty(books), "free space reserve");
  // Force a genuine short filesystem write only inside this temporary test
  // process. No changes to the card, mount or workstation limits are needed.
  struct rlimit original{};
  assert(getrlimit(RLIMIT_FSIZE,&original) == 0);
  auto savedSignal = std::signal(SIGXFSZ, SIG_IGN);
  struct rlimit shortFile{256, original.rlim_max};
  assert(setrlimit(RLIMIT_FSIZE,&shortFile) == 0);
  auto diskError = Opds::importBook(s,get,url,b,name,none);
  assert(setrlimit(RLIMIT_FSIZE,&original) == 0);
  std::signal(SIGXFSZ,savedSignal);
  check(diskError && !strcmp(diskError,"Insufficient card space or write error.") && fs::is_empty(books),
        "mid-transfer short write restores empty shelf");
  auto full = s; full.atCapacity = []{return true;};
  check(Opds::importBook(full,get,url,b,name,none) && fs::is_empty(books), "library capacity");
  check(Opds::importBook(s,get,url,b,name,none,std::string(64,'a')) && fs::is_empty(books), "digest mismatch");
  bool existing = true;
  check(!Opds::importBook(s,get,url,b,name,none,digest,false,&existing) && !existing && Opds::fileDigest(books+"/"+name)==digest, "chunked EPUB import with matching SHA-256");
  check(Opds::provenance(root,name,digest)==Opds::Provenance::Catalog &&
        Opds::provenance(root,"manually-copied.epub",digest)==Opds::Provenance::Unknown &&
        Opds::provenance(root,name,std::string(64,'0'))==Opds::Provenance::Unknown,
        "provenance requires exact publication filename and verified SHA");
  auto offline = [](const auto &, size_t, bool, const auto &, auto &)->const char *{return "unexpected transfer";};
  std::string second;
  check(!Opds::importBook(full,offline,url,b,second,none,digest,false,&existing) && existing && second==name, "offline duplicate, including at capacity");
  check(!Opds::importBook(s,get,url,b,second,none,{},true) && second==name, "unchanged edition preserves filename");
  auto changed = b; changed.acquisition = a.acquisition;
  check(!Opds::importBook(s,get,url,changed,second,none,{},true) && second != name &&
        Opds::fileDigest(books+"/"+name)==digest, "distinct edition preserves original bytes");
  auto base = root+"/rr-import-v1/"+name.substr(0,name.rfind('.'));
  fs::rename(base+".ok",base+".txn");
  check(!Opds::importBook(s,offline,url,b,second,none,digest) && fs::exists(base+".ok"), "recover after final rename");
  fs::rename(base+".ok",base+".txn"); fs::rename(books+"/"+name,base+".part");
  check(Opds::recover(s) && fs::exists(books+"/"+name) && fs::exists(base+".ok"), "boot recovery of staged intent");
  check(!Opds::recover(s), "idempotent boot reconciliation");
  std::ofstream(books+"/"+name,std::ios::binary | std::ios::trunc) << "owner file";
  check(!Opds::importBook(s,get,url,b,second,none,digest) && second!=name && fs::file_size(books+"/"+name)==10, "preserve changed destination");
  bool clean = true;
  for (const auto &entry : fs::directory_iterator(root+"/rr-import-v1")) clean &= entry.path().extension() != ".part";
  check(clean, "no partial download");

  auto atom = [](const std::string &inside){return "<feed xmlns='http://www.w3.org/2005/Atom'>"+inside+"</feed>";};
  check(!parse(atom("<link rel='search' type='application/atom+xml' href='search?q={searchTerms}'/>"),0,main) &&
        Opds::searchUrl(url,main.searchTemplate,"A B & 岩").ends_with("search?q=A%20B%20%26%20%E5%B2%A9"),
        "advertised remote search encodes punctuation and UTF-8");
  check(!parse(atom("<link rel='search' type='application/opensearchdescription+xml' href='search.xml'/>"),0,main) &&
        main.searchDescription.ends_with("/search.xml") && main.searchTemplate.empty(),"advertised same-origin OpenSearch descriptor");
  std::string desc="<os:OpenSearchDescription xmlns:os='http://a9.com/-/spec/opensearch/1.1/'><os:Url type='application/atom+xml' template='find?q={searchTerms}'/></os:OpenSearchDescription>";
  check(Opds::decodeSearch(desc.data(),desc.size(),url).ends_with("find?q={searchTerms}"),"native OpenSearch GET template");
  check(Opds::searchUrl(url,"https://invalid.example/s?q={searchTerms}","fish").empty() &&
        Opds::searchUrl(url,"/q={searchTerms}&x={required}","fish").empty(),"unsupported search variables and off-origin templates refused");
  auto alias=b;alias.id="browser-fixture-request";
  check(!Opds::importBook(full,get,"local-browser-v1",alias,second,none,{},false,&existing,true) &&
        existing && Opds::fileDigest(books+"/"+second)==digest,"identical incoming EPUB across sources at 200-book capacity");
  std::string receipt,checksum;bool duplicate=false;
  int receiptChecks=0;
  auto checkingReceipt=[&]{++receiptChecks;};
  check(!Opds::findPublication(full,"local-browser-v1","no receipt",receipt,checksum,nullptr,{},checkingReceipt) &&
        receiptChecks==0,"a new catalog title needs no foreground edition check");
  check(Opds::findPublication(full,"local-browser-v1",alias.id,receipt,checksum,&duplicate,{},checkingReceipt) && duplicate &&
        receiptChecks==1 &&
        receipt==second && checksum==digest,"duplicate receipt survives lost browser response");
  auto profileHash=Opds::digestText(url), itemHash=Opds::digestText(url+'\0'+b.id);
  CatalogQueue::Journal queue;
  check(!queue.add(root,{profileHash,itemHash,"A title",{"D"+Opds::digestText("folder"),"N","L"}}) &&
        !queue.add(root,{profileHash,Opds::digestText("other"),"Second title",{}}),"persisted ordered queue");
  CatalogQueue::Journal nextQueue;
  check(nextQueue.load(root)&&nextQueue.items.size()==2&&nextQueue.items[0].publication==itemHash&&
        nextQueue.items[0].route.size()==3,"queue restart preserves opaque identities and order");
  auto slot=root+(nextQueue.generation%2?"/rr-import-v1/queue-v1-b":"/rr-import-v1/queue-v1-a");
  std::ifstream qin(slot);std::string serialized((std::istreambuf_iterator<char>(qin)),{});
  check(serialized.find(url)==serialized.npos && serialized.find(b.acquisition)==serialized.npos,"queue omits private catalog and acquisition URLs");
  std::ofstream(slot,std::ios::trunc)<<"partial";
  check(nextQueue.load(root)&&nextQueue.items.size()==1&&nextQueue.items.front().publication==itemHash,
        "torn queue checkpoint falls back to last valid generation");
  check(nextQueue.save(root)&&nextQueue.load(root)&&nextQueue.items.size()==1,"torn queue-bank header is repaired on the next successful save");
  auto emptyCard=root+"/new-volume";fs::create_directories(emptyCard+"/rr-import-v1");
  std::ofstream(emptyCard+"/rr-import-v1/format",std::ios::binary)<<"Ribbit";
  check(Opds::prepareStorage(emptyCard)&&Opds::ownsStorage(emptyCard),"interrupted first import marker is recoverable");
  auto foreign=root+"/foreign-volume";fs::create_directories(foreign+"/rr-import-v1");
  std::ofstream(foreign+"/rr-import-v1/format",std::ios::binary)<<"unrelated";
  check(!Opds::prepareStorage(foreign)&&fs::file_size(foreign+"/rr-import-v1/format")==9,"foreign import directory is preserved");
  {
    CardWriter::Lease first;CardWriter::Lease second;
    check(bool(first)&&!second&&CardWriter::busy(),"one publisher at a time on the mounted card");
  }
  check(!CardWriter::busy(),"card writer released on all scope exits");
  UploadSession::Gate gate;const std::string bearer(32,'a');std::string paired;
  gate.open("012345",bearer,100);
  bool denied=true;for(int i=0;i<4;i++)denied &= gate.pair(100,"123456",paired)==403 && paired.empty();
  check(denied,"wrong pairing code leaves browser unauthorized");
  check(gate.pair(100,"123456",paired)==429 && gate.pair(159,"012345",paired)==429,"limited pairing retries");
  check(gate.pair(160,"012345",paired)==200&&paired==bearer&&gate.displayCode().empty()&&
        gate.pair(160,"012345",paired)==409,"one paired browser and erased displayed challenge");
  check(!gate.authorized(160,"bad")&&gate.admit(999,bearer)&&!gate.admit(999,bearer),"bearer and concurrent intake admission");
  check(!gate.authorized(1000,bearer)&&gate.alive(1000)&&!gate.alive(1030),"bounded active-file grace and expiry");
  gate.revoke();
  check(!gate.alive(999)&&gate.displayCode().empty()&&!gate.authorized(999,bearer),"immediate manual session revocation");
  UploadSession::Request req;
  const std::string wire="POST /intake HTTP/1.1\r\nHost: 192.168.0.2\r\nOrigin: http://192.168.0.2\r\nContent-Length: 12\r\nX-Request-ID: "+bearer;
  check(UploadSession::parseRequest(wire,req)&&req.length==12&&UploadSession::validId(req.id),"bounded HTTP-parser and opaque request identity");
  req={};check(!UploadSession::parseRequest(wire+"\r\nHost: other",req),"ambiguous protected HTTP headers rejected");
  req={};check(!UploadSession::parseRequest(wire+"\r\nTransfer-Encoding: chunked",req),"conflicting request body framing rejected");

  check(PrivateRoute::catalogDestination(0x0a000005,true,false)&&PrivateRoute::catalogDestination(0xac1f0001,true,false)&&
        !PrivateRoute::catalogDestination(0xac200001,true,false)&&!PrivateRoute::catalogDestination(0x08080808,true,true)&&
        !PrivateRoute::catalogDestination(0x64400001,true,false)&&PrivateRoute::catalogDestination(0x64400001,false,true)&&
        !PrivateRoute::catalogDestination(0xc0a80101,false,false)&&PrivateRoute::catalogDestination(0xc0a80101,false,true),
        "private route bounds reject public, off-link and unqualified native traffic");
  check(Opds::resolve("https://catalog.test:443/","https://CATALOG.TEST/book")=="https://catalog.test/book" &&
        Opds::resolve("https://catalog.test:99999/","").empty() &&
        Opds::resolve("https://catalog.test:bad/","").empty() && Opds::resolve("https://key@host.test/","").empty(),
        "HTTPS authority validates userinfo and port and canonicalizes default TLS port");
  check(Catalog::overlayPeer("100.64.0.1") && Catalog::overlayPeer("100.127.255.255") &&
        !Catalog::overlayPeer("100.63.255.255") && !Catalog::overlayPeer("100.128.0.1") &&
        !Catalog::overlayPeer("192.168.1.1") && !Catalog::overlayPeer("100.64.0.256") &&
        !Catalog::overlayPeer("100.064.0.1") && !Catalog::overlayPeer("100.100.100.100") &&
        !Catalog::overlayPeer("100.64.1") &&
        !Catalog::overlayPeer("100.64.1.2.") && !Catalog::overlayPeer("100.64.-1.1"),
        "native transport requires an unambiguous overlay IPv4");
  const std::string privateBase = "https://catalog.example.ts.net/fixture";
  check(Catalog::nativeHostname(privateBase, "https://CATALOG.example.ts.net:443/book") == "catalog.example.ts.net" &&
        Catalog::nativeHostname(privateBase, "/next") == "catalog.example.ts.net" &&
        Catalog::nativeHostname(privateBase, "//other.example.ts.net/key").empty() &&
        Catalog::nativeHostname(privateBase, "http://catalog.example.ts.net/book").empty() &&
        Catalog::nativeHostname("https://catalog.example.ts.net:8443/", "").empty() &&
        Catalog::nativeHostname("https://100.64.0.1/", "").empty() &&
        Catalog::nativeHostname("https://catalog/", "").empty() &&
        Catalog::nativeHostname("https://-invalid.example/", "").empty() &&
        Catalog::nativeHostname("https://name.example-/book", "").empty(),
        "native SNI and Host use the configured full name, HTTPS origin and port 443");
  std::string catalogRoot="https://catalog.test/private/root",profileId=Opds::digestText("logical-profile");
  auto doc=[](const std::string &rows){return "<feed xmlns='http://www.w3.org/2005/Atom'>"+rows+"</feed>";};
  std::string folder="<entry><id>books</id><title>Books</title><link rel='subsection' type='application/atom+xml' href='shelf'/></entry>";
  std::string searchLink="<link rel='search' type='application/atom+xml' href='search?q={searchTerms}'/>";
  auto bookRow=[](const char *id){return std::string("<entry><id>")+id+"</id><title>A &amp; B</title><link rel='http://opds-spec.org/acquisition' type='application/epub+zip' href='new-acquire'/></entry>";};
  auto folderEntry=Opds::Entry{};folderEntry.id="books";
  auto target=Opds::Entry{};target.id="stable-2";target.title="A & B";
  CatalogQueue::Item safe{Opds::digestText(profileId),CatalogQueue::publicationId(profileId,target),target.title,{CatalogQueue::folderStep(folderEntry),"S"}};
  std::vector<std::string> fetched;
  Opds::Transfer graph=[&](const std::string &url,size_t,bool,const Opds::Sink &sink,std::string &final)->const char*{
    std::string xml;
    if(url==catalogRoot)xml=doc(folder);
    else if(url.ends_with("/shelf"))xml=doc(searchLink);
    else if(url.ends_with("/search?q=A%20%26%20B"))xml=doc(bookRow("wrong-edition")+"<link rel='next' href='last'/>");
    else if(url.ends_with("/last"))xml=doc(bookRow("stable-2"));
    else return "unexpected route";
    final=url;fetched.push_back(url);return sink(xml.data(),xml.size());
  };
  Opds::Entry fresh;
  check(!CatalogQueue::resolve(graph,none,catalogRoot,profileId,safe,fresh) && fresh.id==target.id &&
        fresh.acquisition.ends_with("/new-acquire") && fetched.size()==4,
        "rebooted queue resolves reordered remote search by saved title and exact publication identity");
  fetched.clear();
  check(CatalogQueue::resolve(graph,none,catalogRoot,"different-profile",safe,fresh)&&fetched.empty(),
        "a different verified profile cannot discharge the queued item");
  auto expiry = s;
  expiry.root = root + "/expired-acquisition";
  expiry.books = expiry.root + "/books";
  fs::create_directories(expiry.books);
  Opds::Entry selected = target;
  selected.acquisition = "https://catalog.test/expired";
  unsigned staleRequests = 0, renewedRequests = 0;
  Opds::Transfer rotated = [&](const std::string &address, size_t limit, bool book, const Opds::Sink &sink,
                               std::string &final) -> const char * {
    if (address.ends_with("/expired")) {
      ++staleRequests;
      return "Catalog item is no longer available.";
    }
    if (!book || !address.ends_with("/new-acquire"))
      return "Unexpected acquisition.";
    ++renewedRequests;
    return get(b.acquisition, limit, true, sink, final);
  };
  std::string received;
  const char *stale = Opds::importBook(expiry, rotated, profileId, selected, received, none);
  check(stale && !strcmp(stale, "Catalog item is no longer available.") && fs::is_empty(expiry.books) &&
        !CatalogQueue::resolve(graph, none, catalogRoot, profileId, safe, selected) &&
        !Opds::importBook(expiry, rotated, profileId, selected, received, none) &&
        Opds::fileDigest(expiry.books + "/" + received) == digest && staleRequests == 1 && renewedRequests == 1,
        "explicit refresh after an expired acquisition imports the matching edition through the reissued link");
  auto removed = safe;
  target.id = "withdrawn-edition";
  removed.publication = CatalogQueue::publicationId(profileId, target);
  Opds::Entry missing;
  check(CatalogQueue::resolve(graph, none, catalogRoot, profileId, removed, missing) && missing.acquisition.empty(),
        "a withdrawn edition cannot be replaced by a different same-title search match");
  auto volume=s;
  volume.root=root+"/card-swap";volume.books=volume.root+"/books";fs::create_directories(volume.books);
  std::string mounted="first-card";
  volume.volume=[&](bool){return mounted;};
  auto replaced=[&](const std::string &u,size_t n,bool book,const Opds::Sink &sink,std::string &final){
    auto error=get(u,n,book,sink,final);mounted="replacement-card";return error;};
  check(Opds::importBook(volume,replaced,url,b,second,none) && fs::is_empty(volume.books),
        "card replacement before commit cannot publish a staged EPUB on the replacement card");
  auto sourcePath=books+"/"+receipt;
  bool stopped=false;
  check(Opds::fileDigest(sourcePath,[&]{stopped=true;return true;}).empty()&&stopped,"long local hash work obeys transfer teardown");
  gate.open("123456",bearer,0);check(gate.extend(899)&&gate.remaining(899)==900&&gate.remaining(1800)==0,
        "reader extension updates the actual monotonic expiry");
}
