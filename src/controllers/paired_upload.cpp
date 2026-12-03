#if (EPUB_INKPLATE_BUILD && INKPLATE_6PLUS) || defined(RIBBIT_PAIRED_HOST)
#include "models/card_writer.hpp"
#include "models/private_route.hpp"
#include "models/upload_gate.hpp"
#include "models/upload_http.hpp"
#include "models/opds_import.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>

#if defined(RIBBIT_PAIRED_HOST)
#include "../../test/paired_upload_platform.hpp"
#else
#include "controllers/web_server.hpp"
#include "controllers/wifi.hpp"
#include "controllers/catalog_transport.hpp"
#include "screen.hpp"
#include "models/books_dir.hpp"
#include "models/card_storage.hpp"
#include "controllers/event_mgr.hpp"
#include "models/page_locs.hpp"
#include "esp_random.h"
#include "reader_paths.hpp"
#include "viewers/msg_viewer.hpp"
#include "esp_timer.h"
#include "lwip/sockets.h"
extern const char companion[] asm("_binary_paired_upload_html_start");
#endif

namespace {
using namespace UploadSession;
constexpr char source[] = "local-browser-v1";
Gate gate;
std::mutex details;
std::atomic<bool> running{false}, receiving{false};
std::atomic<size_t> consumed{};
unsigned completed = 0;
std::string localHost, localOrigin, lastMessage, sessionVolume;
std::atomic<bool> opened{};
std::atomic<unsigned> fixtureOffset{};
uint64_t now() { return esp_timer_get_time() / 1000000 + fixtureOffset.load(); }
bool live() { return !CardWriter::powerPaused() && gate.alive(now()); }
void setMessage(std::string message) {
  std::lock_guard guard(details);
  lastMessage = std::move(message);
}
bool writeAll(int fd, std::string_view data) {
  while (!data.empty()) {
    auto n = send(fd, data.data(), data.size(), 0);
    if (n <= 0)
      return false;
    data.remove_prefix(n);
  }
  return true;
}
void reply(int fd, unsigned status, std::string_view body, bool html = false) {
  const char *reason = status == 200   ? "OK"
                       : status == 404 ? "Not Found"
                       : status == 403 ? "Forbidden"
                       : status == 410 ? "Gone"
                       : status == 409 ? "Conflict"
                       : status == 413 ? "Content Too Large"
                       : status == 429 ? "Too Many Requests"
                                       : "Request Failed";
  char header[768];
  auto n = snprintf(
      header, sizeof(header),
      "HTTP/1.1 %u %s\r\nConnection: close\r\nContent-Length: %zu\r\nContent-Type: %s; charset=utf-8\r\n"
      "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
      "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
      "connect-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'\r\n\r\n",
      status, reason, body.size(), html ? "text/html" : "application/json");
  if (n > 0 && static_cast<size_t>(n) < sizeof(header) && writeAll(fd, {header, static_cast<size_t>(n)}))
    writeAll(fd, body);
}
void failure(int fd, unsigned code, const char *message) {
  // Only callers' fixed firmware diagnostics are accepted here.
  reply(fd, code, std::string("{\"error\":\"") + message + "\"}");
}
bool readBody(int fd, std::string &prefix, size_t total, const Opds::Sink &sink, const char *&error) {
  char buf[2048];
  if (prefix.size() > total)
    return false;
  size_t count = prefix.size();
  if (!prefix.empty() && (error = sink(prefix.data(), prefix.size())))
    return false;
  prefix.clear();
  while (count < total && live()) {
    auto n = recv(fd, buf, std::min(sizeof(buf), total - count), 0);
    if (n <= 0)
      return false;
    if ((error = sink(buf, n)))
      return false;
    count += n;
  }
  return count == total && live();
}
const char *indexed(const std::string &name, bool duplicate) {
  if (booksDir.findByFilename(name.c_str()) < 0) {
    int16_t index = -1;
    if (!booksDir.refresh(const_cast<char *>(name.c_str()), index, false, false) ||
        booksDir.findByFilename(name.c_str()) < 0)
      return "index-pending";
  }
  return duplicate ? "duplicate" : "added";
}
std::string receipt(const char *state, const std::string &digest) {
  return std::string("{\"state\":\"") + state + "\",\"digest\":\"" + digest + "\"}";
}
void dispatch(int fd) {
  timeval timeout{3, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  std::string header;
  const auto deadline = now() + 6;
  while (header.size() < 6144 && now() <= deadline && live()) {
    char buf[512];
    auto n = recv(fd, buf, sizeof(buf), 0);
    if (n <= 0)
      return;
    header.append(buf, n);
    if (header.find("\r\n\r\n") != header.npos)
      break;
  }
  auto split = header.find("\r\n\r\n");
  Request req;
  if (split == header.npos || !parseRequest(std::string_view(header).substr(0, split), req))
    return failure(fd, 400, "Invalid request.");
  std::string prefix = header.substr(split + 4);
  header.clear();
  if (req.host != localHost && !(localHost.find(':') == localHost.npos && req.host == localHost + ":80"))
    return failure(fd, 403, "Use the address on the reader.");
  if ((!req.origin.empty() && req.origin != localOrigin) || (req.method == "POST" && req.origin != localOrigin))
    return failure(fd, 403, "Invalid origin.");
  if (!live())
    return failure(fd, 410, "Session ended.");
  if (req.method == "GET" && req.path == "/")
    return reply(fd, 200, companion, true);
  if (req.method == "POST" && req.path == "/pair") {
    if (req.length != 6)
      return failure(fd, 400, "Enter six digits.");
    std::string code, token;
    const char *err = nullptr;
    if (!readBody(
            fd, prefix, req.length,
            [&](const char *p, size_t n) -> const char * {
              code.append(p, n);
              return nullptr;
            },
            err))
      return;
    unsigned result = gate.pair(now(), code, token);
    if (result != 200)
      return failure(fd, result,
                     result == 429   ? "Wait one minute and retry."
                     : result == 409 ? "A browser is already paired."
                                     : "Pairing failed.");
    return reply(fd, 200, "{\"token\":\"" + token + "\"}");
  }
  const bool status = req.method == "GET" && req.path == "/status";
  const bool end = req.method == "POST" && req.path == "/end";
  const bool upload = req.method == "POST" && req.path == "/intake";
  if (!status && !end && !upload)
    return failure(fd, 404, "Unknown endpoint.");
  if (!req.auth.starts_with("Bearer ") || !gate.authorized(now(), std::string_view(req.auth).substr(7)))
    return failure(fd, 403, "Pair on the reader.");
  if (end) {
    gate.revoke();
    return reply(fd, 200, "{\"state\":\"ended\"}");
  }
  auto storage = Catalog::storage();
  if (CardStorage::volumeId(false) != sessionVolume) {
    gate.revoke();
    setMessage("Card changed");
    return failure(fd, 410, "Card changed. Start a new session.");
  }
  if (status && req.id.empty()) {
    auto space = storage.available();
    auto room = space > Opds::CARD_RESERVE ? space - Opds::CARD_RESERVE : 0;
    return reply(fd, 200,
                 "{\"available\":" + std::to_string(room) +
                     ",\"remaining\":" + std::to_string(gate.remaining(now())) + "}");
  }
  if (!validId(req.id))
    return failure(fd, 400, "Invalid request ID.");
  CardWriter::Lease writer;
  if (!writer)
    return failure(fd, 409, "Card is busy. Retry.");
  std::string name, digest;
  bool duplicate = false;
  if (status) {
    if (!Opds::findPublication(storage, source, req.id, name, digest, &duplicate, [] { return !live(); }))
      return failure(fd, 404, "No completed receipt.");
    return reply(fd, 200, receipt(indexed(name, duplicate), digest));
  }
  if (!req.length || req.length > FILE_LIMIT)
    return failure(fd, 413, "EPUB limit is 25 MiB.");
  if (Opds::essence(req.contentType) != "application/epub+zip")
    return failure(fd, 415, "Select an EPUB file.");
  if (!gate.admit(now(), std::string_view(req.auth).substr(7)))
    return failure(fd, 410, "Session ended.");
  struct Finish {
    ~Finish() {
      receiving = false;
      gate.finish();
    }
  } finish;
  consumed = 0;
  receiving = true;
  setMessage("Receiving EPUB");
  Opds::Transfer transfer = [&](const std::string &, size_t limit, bool, const Opds::Sink &sink,
                                std::string &) -> const char * {
    if (req.length > limit)
      return "Not enough free space on the card.";
    const char *err = nullptr;
    bool ok = readBody(
        fd, prefix, req.length,
        [&](const char *p, size_t n) {
          auto writeError = sink(p, n);
          if (!writeError)
            consumed += n;
          return writeError;
        },
        err);
    setMessage(ok ? "Checking EPUB" : "Transfer interrupted");
    return ok ? nullptr : (err ? err : "Transfer interrupted.");
  };
  Opds::Entry entry;
  entry.id = req.id;
  entry.acquisition = "local";
  const char *err = Opds::importBook(
      storage, transfer, source, entry, name, [] { return !live(); }, {}, false, &duplicate, true);
  if (err) {
    setMessage(err);
    return failure(fd, 422, err);
  }
  if (!Opds::findPublication(storage, source, req.id, name, digest, &duplicate, [] { return !live(); })) {
    setMessage("Receipt unavailable");
    return failure(fd, 409, "Check the card and retry.");
  }
  setMessage("Updating Library index");
  auto state = indexed(name, duplicate);
  {
    std::lock_guard guard(details);
    ++completed;
    lastMessage = std::string(state) == "added"       ? "Book added"
                  : std::string(state) == "duplicate" ? "Already in Library"
                                                      : "Saved. Library index pending.";
  }
  reply(fd, 200, receipt(state, digest));
}
#if defined(RIBBIT_PAIRED_HOST)
} // namespace
#else
void serve(void *arg) {
  int listener = static_cast<int>(reinterpret_cast<intptr_t>(arg));
  uint64_t nextCardCheck = now() + 3;
  while (live()) {
    if (now() >= nextCardCheck) {
      if (CardStorage::volumeId(false) != sessionVolume) {
        setMessage("Card changed");
        gate.revoke();
        break;
      }
      nextCardCheck = now() + 3;
    }
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(listener, &ready);
    timeval poll{0, 250000};
    if (select(listener + 1, &ready, nullptr, nullptr, &poll) <= 0)
      continue;
    sockaddr_in peer{};
    socklen_t size = sizeof(peer);
    auto fd = accept(listener, reinterpret_cast<sockaddr *>(&peer), &size);
    if (fd < 0)
      continue;
    if (wifi.localPeer(peer.sin_addr.s_addr))
      dispatch(fd);
    close(fd);
  }
  close(listener);
  gate.revoke();
  // No other task tears this radio down until the listener and active file finish.
  wifi.stop();
  {
    std::lock_guard guard(details);
    localOrigin.clear();
    localHost.clear();
  }
  running.store(false);
  vTaskDelete(nullptr);
}
} // namespace
namespace UploadSession {
std::string address() {
  std::lock_guard guard(details);
  return localOrigin;
}
std::string displayCode() { return gate.displayCode(); }
Status status() {
  const unsigned left = gate.remaining(now());
  const bool client = gate.hasClient();
  std::lock_guard guard(details);
  return {
      running && gate.alive(now()), client, receiving.load(), left, completed, consumed.load(), lastMessage};
}
bool extend() { return gate.extend(now()); }
bool advanceFixtureTime(unsigned seconds) {
  if (!ReaderPaths::fixtureProfile || !running || seconds > SESSION_SECONDS + FILE_GRACE_SECONDS + 1)
    return false;
  fixtureOffset += seconds;
  return true;
}
} // namespace UploadSession
bool startWebServerHeadless(WebServerMode mode) {
  if (running)
    return false;
  CardWriter::Lease startWriter;
  if (!startWriter)
    return false;
  sessionVolume = CardStorage::volumeId(true);
  if (sessionVolume.empty() || Catalog::storage().available() <= Opds::CARD_RESERVE)
    return false;
  if (mode == WebServerMode::AP && !wifi.apActive())
    wifi.stop();
  if (!(mode == WebServerMode::AP ? wifi.startAp() : wifi.startSta()))
    return false;
  auto ip = wifi.getIpAddress();
  if (!PrivateRoute::localAddress(ntohl(ip.addr))) {
    wifi.stop();
    return false;
  }
  int32_t port = 80;
  config.get(Config::Ident::PORT, &port);
  if (port <= 0 || port > 65535) {
    wifi.stop();
    return false;
  }
  int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in endpoint{};
  endpoint.sin_family = AF_INET;
  endpoint.sin_port = htons(port);
  endpoint.sin_addr.s_addr = ip.addr;
  if (fd < 0 || bind(fd, reinterpret_cast<sockaddr *>(&endpoint), sizeof(endpoint)) || listen(fd, 2)) {
    if (fd >= 0)
      close(fd);
    wifi.stop();
    return false;
  }
  unsigned char random[16];
  esp_fill_random(random, sizeof(random));
  const char *hex = "0123456789abcdef";
  std::string bearer;
  for (auto byte : random) {
    bearer += hex[byte >> 4];
    bearer += hex[byte & 15];
  }
  char code[7];
  snprintf(code, sizeof(code), "%06lu", static_cast<unsigned long>(esp_random() % 1000000));
  char host[24];
  snprintf(host, sizeof(host), IPSTR, IP2STR(&ip));
  {
    std::lock_guard guard(details);
    localHost = host;
    if (port != 80)
      localHost += ":" + std::to_string(port);
    localOrigin = "http://" + localHost;
    completed = 0;
    lastMessage = "Waiting for browser";
  }
  fixtureOffset = 0;
  consumed = 0;
  gate.open(code, std::move(bearer), now());
  running = true;
  opened = true;
  // EPUB validation invokes miniz's 11 KiB inflator on the worker stack.
  if (xTaskCreate(serve, "rr-intake", 24 * 1024, reinterpret_cast<void *>(static_cast<intptr_t>(fd)), 4,
                  nullptr) != pdPASS) {
    gate.revoke();
    running = false;
    close(fd);
    wifi.stop();
    return false;
  }
  return true;
}
bool startWebServer(WebServerMode mode) {
  pageLocs.stopControlTask();
  bool ok = startWebServerHeadless(mode);
  if (ok)
    MsgViewer::show(MsgViewer::MsgType::WIFI, true, true, "Receive books",
                    "Open %s. Pairing code %s. Tap to end.", UploadSession::address().c_str(),
                    UploadSession::displayCode().c_str());
  else
    MsgViewer::show(MsgViewer::MsgType::ALERT, true, true, "Receive books",
                    "Cannot start a local upload session.");
  return ok;
}
void stopWebServer() {
  gate.revoke();
  while (running.load())
    vTaskDelay(pdMS_TO_TICKS(25));
  if (opened.exchange(false))
    eventMgr.setStayOn(false);
}
#endif

#endif
