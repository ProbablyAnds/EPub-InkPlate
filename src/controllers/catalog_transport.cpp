#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
#include "controllers/catalog_transport.hpp"
#include "controllers/clock.hpp"
#include "controllers/native_catalog_target.hpp"
#include "controllers/native_catalog_tls.hpp"
#include "controllers/native_tunnel.hpp"
#include "controllers/wifi.hpp"
#include "screen.hpp"
#include "himem.hpp"
#include "models/books_dir.hpp"
#include "models/card_writer.hpp"
#include "models/card_storage.hpp"
#include "reader_paths.hpp"
#include "helpers/reader_selftest.hpp"

#include "esp_http_client.h"
#include "esp_tls_errors.h"
#include <cerrno>
#include <dirent.h>
#include <atomic>
#include "esp_log.h"
#include "esp_crt_bundle.h"
#include "mbedtls/x509.h"
#include "mbedtls/net_sockets.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include <ctime>
#include <memory>
#include <strings.h>

uint32_t generateId(const uint8_t *, uint32_t);
namespace {
Catalog::RetryCounts retries{};
std::atomic<Catalog::Phase> stage{Catalog::Phase::Preparing};
std::atomic<int32_t> expected{-1};
std::atomic<bool> viaGateway{}, nameResolved{};
using HttpClient =
    std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>, decltype(&esp_http_client_cleanup)>;
struct Diagnostic {
  int sdk = 0, tls = 0, flags = 0, socket = 0, http = 0;
  const char *kind = nullptr;
} last;
#if RR_HAS_MICROLINK
void captureNativeFailure(const Catalog::NativeHttps &overlay, int sdk) {
  last.kind = overlay.failureKind();
  last.sdk = sdk;
  const int tls = overlay.tlsError();
  last.tls = tls < 0 ? -tls : tls;
  last.flags = overlay.certificateFlags();
  last.socket = NativeTunnel::snapshot().socketError;
}
#endif
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
// The IDF 5.5.4 bundle verifier returns CERT_VERIFY_FAILED on an unknown
// issuer. mbedTLS promotes a callback's error to X509_FATAL_ERROR and
// esp-tls doesn't preserve its original verification flags on that path.
struct BundleCheck {
  int (*verify)(void *, mbedtls_x509_crt *, int, uint32_t *);
  void *context;
  uint32_t rejectedFlags;
};
thread_local BundleCheck bundleCheck{};
int observeBundleVerification(void *context, mbedtls_x509_crt *cert, int depth, uint32_t *flags) {
  auto &check = *static_cast<BundleCheck *>(context);
  int result = check.verify(check.context, cert, depth, flags);
  if (result == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && (*flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED))
    check.rejectedFlags = *flags;
  return result;
}
esp_err_t attachBundle(void *config) {
  auto result = esp_crt_bundle_attach(config);
  if (result != ESP_OK || !config)
    return result;
  auto *ssl = static_cast<mbedtls_ssl_config *>(config);
  bundleCheck = {ssl->MBEDTLS_PRIVATE(f_vrfy), ssl->MBEDTLS_PRIVATE(p_vrfy), 0};
  if (!bundleCheck.verify)
    return ESP_ERR_INVALID_STATE;
  mbedtls_ssl_conf_verify(ssl, observeBundleVerification, &bundleCheck);
  return ESP_OK;
}
#endif
// The SDK prints the complete request URL on parser errors and echoes
// header data at debug level. Catalog paths may contain a server key.
struct PrivateHttpLogs {
  esp_log_level_t previous = esp_log_level_get("HTTP_CLIENT");
  PrivateHttpLogs() { esp_log_level_set("HTTP_CLIENT", ESP_LOG_NONE); }
  ~PrivateHttpLogs() { esp_log_level_set("HTTP_CLIENT", previous); }
};
struct Headers {
  std::string type, location;
  bool chunked = false;
};
esp_err_t header(esp_http_client_event_t *event) {
  if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value) {
    auto &h = *static_cast<Headers *>(event->user_data);
    auto n = strlen(event->header_value);
    if (!strcasecmp(event->header_key, "Content-Type") && n <= 160)
      h.type = event->header_value;
    if (!strcasecmp(event->header_key, "Transfer-Encoding") && !strcasecmp(event->header_value, "chunked"))
      h.chunked = true;
    if (!strcasecmp(event->header_key, "Location") && n <= Opds::MAX_URL)
      h.location = event->header_value;
  }
  return ESP_OK;
}
const char *openGet(esp_http_client_config_t &cfg, HttpClient &client, int64_t deadline,
                    const Opds::Cancel &cancel, unsigned &additional, const std::string &host
#if RR_HAS_MICROLINK
                    , const Catalog::NativeHttps *overlay
#endif
                    ) {
  unsigned *retryReason = nullptr;
  for (;;) {
    if (cancel())
      return "Download cancelled.";
    const auto remainingMs = (deadline - esp_timer_get_time()) / 1000;
    if (remainingMs < 1) {
      if (retryReason)
        ++retries.exhausted;
      return "Catalog transfer timed out.";
    }
    int connectMs = 12000;
#if RR_HAS_MICROLINK
    if (overlay)
      connectMs = 30000;
#endif
    cfg.timeout_ms = std::min<int64_t>(connectMs, remainingMs);
    if (retryReason) {
      ++additional;
      ++retries.attempted;
      ++*retryReason;
    }
    last = {};
    client.reset(esp_http_client_init(&cfg));
    if (!client) {
      last.kind = "http_init";
      return "Cannot initialize HTTPS.";
    }
    auto headerError = esp_http_client_set_header(client.get(), "Host", host.c_str());
    if (headerError != ESP_OK) {
      last.sdk = headerError;
      last.kind = "http_host";
      return "Cannot set catalog hostname.";
    }
#if RR_HAS_MICROLINK
    if (overlay && ReaderPaths::fixtureProfile)
      ReaderSelfTest::nativeResourceSample("http-ready");
#endif
    auto error = esp_http_client_open(client.get(), 0);
    if (error == ESP_OK)
      return nullptr;
#if RR_HAS_MICROLINK
    if (overlay) {
      captureNativeFailure(*overlay, error);
      if (!last.kind)
        last.kind = "http_open";
      return cancel() ? "Download cancelled." :
             overlay->failure() ? overlay->failure() : "Cannot reach the catalog over the private connection.";
    }
#endif
    last.socket = esp_http_client_get_errno(client.get());
    last.sdk = esp_http_client_get_and_clear_last_tls_error(client.get(), &last.tls, &last.flags);
    if (!last.sdk)
      last.sdk = error;
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    if (cfg.crt_bundle_attach && last.tls == -MBEDTLS_ERR_X509_FATAL_ERROR)
      last.flags |= bundleCheck.rejectedFlags;
#endif
    if (last.sdk == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME)
      return "DNS could not resolve the configured server.";
    if (last.flags & (MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE))
      return "Certificate rejected. Check the clock and certificate validity.";
    if (last.flags & MBEDTLS_X509_BADCERT_CN_MISMATCH)
      return "Certificate rejected. Check the configured hostname.";
    if (last.flags || last.tls == -MBEDTLS_ERR_X509_CERT_VERIFY_FAILED)
      return "Certificate rejected. Check trust and clock.";
    if (last.sdk == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT && !last.tls &&
        (last.socket == 0 || last.socket == ETIMEDOUT)) {
      retryReason = &retries.initialTimeout;
    } else if (last.sdk == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED &&
               (last.socket == 0 || last.socket == ECONNRESET) && last.tls == -MBEDTLS_ERR_NET_CONN_RESET) {
      retryReason = &retries.peerReset;
    } else if (last.sdk == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED &&
               (last.socket == 0 || last.socket == ECONNRESET) && last.tls == -MBEDTLS_ERR_SSL_CONN_EOF) {
      retryReason = &retries.peerEof;
    } else {
      return "Cannot reach the catalog over HTTPS.";
    }
    // These transport failures occurred before the TLS connection opened.
    // No response or sink bytes have been consumed. Start a fresh HTTPS GET.
    if (additional >= 2) {
      ++retries.exhausted;
      return "Cannot reach the catalog over HTTPS.";
    }
    client.reset();
  }
}

} // namespace
namespace Catalog {
void phase(Phase step, int32_t total) {
  if (step == Phase::Joining || step == Phase::Tunnel || step == Phase::OpeningShelf || step == Phase::RequestingBook)
    last = {};
  expected = total;
  if (stage.exchange(step) != step) {
    if (const auto *label=progressStage(step)) ReaderSelfTest::onlineUx("work",label);
  }
}
Phase phase() { return stage.load(); }
int32_t expectedBytes() { return expected.load(); }
bool usedGateway() { return viaGateway.load(); }
bool usedDns() { return nameResolved.load(); }
RetryCounts retryCounts() { return retries; }
bool rejectedUntrustedIssuer() { return (last.flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) != 0; }
const char *diagnostic(const char *step, const char *reason) {
  const char *kind = "response";
#if RR_HAS_MICROLINK
  const char *tunnelKind = NativeTunnel::diagnosticKind(reason);
#endif
  if (strstr(reason, "cancel"))
    kind = "cancel";
#if RR_HAS_MICROLINK
  else if (tunnelKind)
    kind = tunnelKind;
#endif
  else if (last.kind)
    kind = last.kind;
  else if (strstr(reason, "sign-in required"))
    kind = "auth";
  else if (strstr(reason, "enroll") || strstr(reason, "approval") || strstr(reason, "identity") ||
           strstr(reason, "login") || strstr(reason, "authorization"))
    kind = "enrollment";
  else if (strstr(reason, "Wi-Fi"))
    kind = wifi.lastJoinStage();
  else if (strstr(reason, "memory"))
    kind = "heap";
  else if (strstr(reason, "directly"))
    kind = "lan_route";
  else if (strstr(reason, "card"))
    kind = "card";
  else if (strstr(reason, "EPUB"))
    kind = "epub";
  else if (strstr(reason, "Certificate"))
    kind = "certificate";
  else if (strstr(reason, "reach") || strstr(reason, "catalog peer") || strstr(reason, "tunnel"))
    kind = "connect";
  else if (strstr(reason, "clock"))
    kind = "clock";
  else if (strstr(reason, "OPDS") || strstr(reason, "XML"))
    kind = "format";
  else if (strstr(reason, "interrupted"))
    kind = "short";
  else if (strstr(reason, "time"))
    kind = "timeout";
  else if (strstr(reason, "denied"))
    kind = "denied";
  else if (strstr(reason, "limit"))
    kind = "limit";
  static char result[80];
  snprintf(result, sizeof(result), "%s.%s.h%d.e%x.t%x.f%x.s%d", step, kind, last.http, (unsigned)last.sdk,
           (unsigned)last.tls, (unsigned)last.flags, last.socket);
  return result;
}
Opds::Storage storage() {
  return {ReaderPaths::root(),
          ReaderPaths::books(),
          []() -> uint64_t {
            uint64_t total = 0, free = 0;
            return esp_vfs_fat_info("/sdcard", &total, &free) == ESP_OK ? free : 0;
          },
          [](const std::string &name) {
            auto id = generateId(reinterpret_cast<const uint8_t *>(name.data()), name.size());
            return booksDir.getSortedIdxFromId(id) >= 0;
          },
          [] {
            if (booksDir.getBookCount() >= 200)
              return true;
            DIR *dir = opendir(ReaderPaths::books());
            if (!dir)
              return true;
            unsigned count = 0;
            while (auto *it = readdir(dir)) {
              size_t n = strlen(it->d_name);
              if (n > 5 && !strcasecmp(it->d_name + n - 5, ".epub") && ++count >= 200)
                break;
            }
            closedir(dir);
            return count >= 200;
          },
          [](bool create) { return CardStorage::volumeId(create); }};
}
void recoverPendingImports() {
  CardWriter::Lease writer;
  if (writer && Opds::recover(storage())) {
    int16_t ignored = -1;
    booksDir.refresh(nullptr, ignored);
  }
}
Opds::Transfer transport(const char *ca, Opds::Cancel cancel, Progress progress, const std::string &gateway,
                         const Profile *native) {
  return [=](const std::string &requested, size_t limit, bool book, const Opds::Sink &sink,
             std::string &final) -> const char * {
    last = {};
    PrivateHttpLogs privateLogs;
    auto url = Opds::resolve(requested, "");
    if (url.empty())
      return "Enter a valid HTTPS catalog address.";
    auto plausible = [](time_t t) { return t >= 1704067200 && static_cast<int64_t>(t) < 4102444800LL; };
    if (!plausible(time(nullptr))) {
#if DATE_TIME_RTC
      time_t t;
      Clock::getDateTime(t);
      if (plausible(t)) {
        timeval tv{t, 0};
        settimeofday(&tv, nullptr);
      }
#endif
      if (!plausible(time(nullptr)))
        return "Set the reader clock before connecting.";
    }
    const int64_t transferSeconds = book ? 180 : (native ? 55 : 35);
    int64_t deadline = esp_timer_get_time() + transferSeconds * 1000000;
    unsigned additional = 0;
    std::vector<std::string> visited;
    for (unsigned hop = 0; hop <= 3; ++hop) {
      if (cancel())
        return "Download cancelled.";
      if (!native && ReaderPaths::fixtureProfile && !wifi.fixtureDestination(url))
        return "Fixture requires a directly attached LAN address.";
      if (std::find(visited.begin(), visited.end(), url) != visited.end())
        return "Catalog redirect loop.";
      visited.push_back(url);
      Headers response;
      esp_http_client_config_t cfg{};
      phase(Phase::Resolving);
      std::string pinned, host, tlsName;
      bool routed = false;
#if RR_HAS_MICROLINK
      HimemUniquePtr<NativeHttps> overlay;
#endif
      if (native) {
#if RR_HAS_MICROLINK
        if (!native->native || !gateway.empty() || !overlayPeer(native->peer) ||
            !NativeTunnel::matchesPeer(native->peer.c_str()) || (tlsName = nativeHostname(native->url, url)).empty())
          return "Private catalog destination does not match the profile.";
        host = tlsName;
        // The custom transport receives this hostname, verifies it again, and
        // opens only the current MicroLink peer's TCP stream. No DNS or LAN dial.
        pinned = url;
        overlay = makeUniqueHimem<NativeHttps>(tlsName, ca, cancel, deadline,
            ReaderPaths::fixtureProfile ? ReaderSelfTest::nativeResourceSample : nullptr);
        if (!overlay || !(cfg.transport = overlay->transport()))
          return "Insufficient memory for private catalog TLS.";
#else
        return "Native Tailscale is unavailable on this image.";
#endif
      } else if (auto err = wifi.pinCatalog(url, gateway, pinned, host, tlsName, routed)) {
        return err;
      }
      viaGateway = routed;
      nameResolved = !native && tlsName.find_first_not_of("0123456789.") != tlsName.npos;
      // The socket connects to the private IP just checked. SNI and certificate
      // verification use the original hostname, independently of the HTTP Host.
      cfg.url = pinned.c_str();
      cfg.common_name = tlsName.c_str();
      cfg.cert_pem = ca && *ca ? ca : nullptr;
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
      bundleCheck = {};
      if (!cfg.cert_pem)
        cfg.crt_bundle_attach = attachBundle;
#endif
      cfg.disable_auto_redirect = true;
      cfg.event_handler = header;
      cfg.user_data = &response;
      HttpClient client(nullptr, esp_http_client_cleanup);
      phase(Phase::TLS);
      if (ReaderPaths::fixtureProfile)
        ReaderSelfTest::catalogStage("tls-start");
      if (auto error = openGet(cfg, client, deadline, cancel, additional, host
#if RR_HAS_MICROLINK
                               , overlay.get()
#endif
                               ))
        return error;
#if RR_HAS_MICROLINK
      if (native && ReaderPaths::fixtureProfile)
        ReaderSelfTest::nativeResourceSample("tls");
#endif
      auto *raw = client.get();
      if (cancel())
        return "Download cancelled.";
      auto readTimeout = [&] {
        int64_t ms = (deadline - esp_timer_get_time()) / 1000;
        if (ms < 1)
          return false;
        esp_http_client_set_timeout_ms(raw, std::min<int64_t>(4000, ms));
        return true;
      };
      if (!readTimeout())
        return "Catalog transfer timed out.";
      auto declared = esp_http_client_fetch_headers(raw);
      int status = esp_http_client_get_status_code(raw);
      last.http = status;
      if (declared < 0) {
        last.sdk = (int)declared;
#if RR_HAS_MICROLINK
        if (overlay)
          captureNativeFailure(*overlay, static_cast<int>(declared));
        else
#endif
          last.socket = esp_http_client_get_errno(raw);
        return "Cannot read catalog response.";
      }
      if (status >= 300 && status < 400) {
        if (response.location.empty())
          return "Redirect lacks a valid destination.";
        url = Opds::resolve(url, response.location);
        if (url.empty())
          return "Redirect to another server refused.";
        continue;
      }
      if (status == 401)
        return "Catalog sign-in required. Check the private address.";
      if (status == 403)
        return "The catalog denied access to this item.";
      if (status == 200 && Opds::essence(response.type) == "text/html")
        return "Server returned a web page. Check the private OPDS address.";
      if (status == 404 || status == 410)
        return "Catalog item is no longer available.";
      if (status != 200)
        return "Catalog returned an unexpected response.";
      if (book ? (Opds::essence(response.type) != "application/epub+zip" &&
                  Opds::essence(response.type) != "application/octet-stream")
               : (!Opds::xmlType(response.type) &&
                  Opds::essence(response.type) != "application/opensearchdescription+xml"))
        return book ? "Server did not return an EPUB." : "Server did not return OPDS 1 XML.";
      phase(book ? Phase::Receiving : Phase::Reading,
            declared > 0 && declared <= static_cast<int64_t>(limit) ? static_cast<int32_t>(declared) : -1);
      if (declared > static_cast<int64_t>(limit))
        return "Transfer exceeds available space or size limit.";
      // Allocate only after verification and a usable response. The ESP32
      // needs internal memory for the radio while the response is streamed.
      constexpr size_t chunkBytes = 8192;
      auto buffer = makeUniqueHimem<char[]>(chunkBytes);
      if (!buffer)
        return "Insufficient memory for transfer.";
      size_t total = 0;
      for (;;) {
        if (cancel())
          return "Download cancelled.";
        if (!readTimeout())
          return "Catalog transfer timed out.";
        int requestedBytes = chunkBytes;
#if RR_HAS_MICROLINK
        if (native && book && ReaderPaths::fixtureProfile)
          requestedBytes = std::min<size_t>(chunkBytes, ReaderSelfTest::nativeFixtureReadSize(total, requestedBytes));
#endif
        int n = requestedBytes ? esp_http_client_read(raw, buffer.get(), requestedBytes) : 0;
        if (n < 0) {
          if (cancel())
            return "Download cancelled.";
          last.sdk = n;
#if RR_HAS_MICROLINK
          if (overlay)
            captureNativeFailure(*overlay, n);
          else
#endif
            last.socket = esp_http_client_get_errno(raw);
          return "Network transfer interrupted.";
        }
        if (n == 0)
          break;
        if (static_cast<size_t>(n) > limit - total)
          return "Transfer exceeds available space or size limit.";
#if RR_HAS_MICROLINK
        if (native && book && total == 0 && ReaderPaths::fixtureProfile) {
          ReaderSelfTest::nativeFixtureBody(cancel);
          if (cancel())
            return "Download cancelled.";
        }
#endif
        if (auto error = sink(buffer.get(), n))
          return error;
        total += n;
        progress(total);
      }
      if (!total || (declared > 0 && total != static_cast<size_t>(declared)) ||
          (response.chunked && !esp_http_client_is_complete_data_received(raw)))
        return "Network transfer interrupted.";
      final = url;
      if (additional)
        ++retries.recovered;
      return nullptr;
    }
    return "Too many catalog redirects.";
  };
}
} // namespace Catalog
#endif
