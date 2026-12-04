#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD && RR_HAS_MICROLINK
#include "controllers/native_catalog_tls.hpp"
#include "controllers/native_tunnel.hpp"
#include "esp_crt_bundle.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/net_sockets.h"
#ifdef CONFIG_MBEDTLS_SSL_PROTO_TLS1_3
#include "psa/crypto.h"
#endif
#include <algorithm>
#include <cstring>

#if !CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT || !CONFIG_MBEDTLS_HAVE_TIME_DATE
#error Native catalog requires custom HTTP transport and certificate validity date checking
#endif

namespace Catalog {
namespace {
NativeHttps &owner(esp_transport_handle_t t) {
  return *static_cast<NativeHttps *>(esp_transport_get_context_data(t));
}
bool wantsIo(int result) {
  return result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE;
}
} // namespace

NativeHttps::NativeHttps(const std::string &hostname, const char *ca, const Opds::Cancel &cancel, int64_t deadline,
                         Sample sample)
    : name(hostname), pem(ca), cancelled(cancel), requestDeadline(deadline), sample(sample) {
  mbedtls_ssl_init(&ssl);
  mbedtls_ssl_config_init(&config);
  mbedtls_x509_crt_init(&anchor);
  handle = esp_transport_init();
  if (!handle)
    return;
  esp_transport_set_context_data(handle, this);
  esp_transport_set_default_port(handle, 443);
  esp_transport_set_func(handle,
      [](auto t, const char *host, int port, int ms) { return owner(t).connect(host, port, ms); },
      [](auto t, char *out, int n, int ms) { return owner(t).receive(out, n, ms); },
      [](auto t, const char *data, int n, int ms) { return owner(t).send(data, n, ms); },
      [](auto t) { owner(t).close(); return 0; }, nullptr, nullptr, nullptr);
}
NativeHttps::~NativeHttps() {
  close();
  if (handle)
    esp_transport_destroy(handle);
  mbedtls_ssl_free(&ssl);
  mbedtls_ssl_config_free(&config);
  mbedtls_x509_crt_free(&anchor);
}
void NativeHttps::bound(int timeout) {
  ioDeadline = std::min<int64_t>(requestDeadline, esp_timer_get_time() + 1000LL * std::max(timeout, 0));
}
uint32_t NativeHttps::timeSlice() const {
  if (cancelled())
    return 0;
  int64_t left = ioDeadline - esp_timer_get_time();
  return left <= 0 ? 0 : std::min<int64_t>(125, (left + 999) / 1000);
}
bool NativeHttps::trust() {
  mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
  if (pem && *pem) {
    tlsCode = mbedtls_x509_crt_parse(&anchor, reinterpret_cast<const unsigned char *>(pem), strlen(pem) + 1);
    if (tlsCode || !mbedtls_x509_crt_get_ca_istrue(&anchor) || anchor.next)
      return false;
    mbedtls_ssl_conf_ca_chain(&config, &anchor, nullptr);
    return true;
  }
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
  return esp_crt_bundle_attach(&config) == ESP_OK;
#else
  return false;
#endif
}
int NativeHttps::connect(const char *host, int port, int timeout) {
  if (opened || !host || name != host || port != 443) {
    kind = "destination";
    error = "Private catalog destination does not match the profile.";
    return -1;
  }
  bound(timeout);
  if (!timeSlice()) {
    error = cancelled() ? "Download cancelled." : "Catalog transfer timed out.";
    kind = "peer_timeout";
    return -1;
  }
  const auto left = (ioDeadline - esp_timer_get_time()) / 1000;
  if (left <= 0) {
    kind = "peer_timeout";
    error = "Catalog peer connection timed out.";
    return -1;
  }
  if ((error = NativeTunnel::open(cancelled, static_cast<uint32_t>(left)))) {
    kind = "peer_open";
    return -1;
  }
  opened = true;
  if (sample) sample("tcp-ready");
  // Peer discovery and DERP registration can consume the TCP connect window.
  // TLS gets its own bounded window inside the same absolute GET deadline.
  bound(std::min(timeout, 15000));
  kind = "tls_setup";
  error = "Cannot initialize private catalog TLS.";
#ifdef CONFIG_MBEDTLS_SSL_PROTO_TLS1_3
  tlsCode = psa_crypto_init();
  if (tlsCode != PSA_SUCCESS)
    return -1;
#endif
  tlsCode = mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
  if (tlsCode)
    return -1;
  // Wi-Fi is active throughout the tunnel session and supplies hardware RNG entropy.
  mbedtls_ssl_conf_rng(&config, [](void *, unsigned char *out, size_t n) { esp_fill_random(out, n); return 0; }, nullptr);
  if (!trust()) {
    kind = "trust_setup";
    return -1;
  }
  if ((tlsCode = mbedtls_ssl_setup(&ssl, &config)) || (tlsCode = mbedtls_ssl_set_hostname(&ssl, name.c_str())))
    return -1;
  mbedtls_ssl_set_bio(&ssl, this, bioWrite, bioRead, nullptr);
  if (sample) sample("tls-start");
  kind = "tls_handshake";
  int rc;
  do {
    if (!timeSlice()) {
      kind = "tls_timeout";
      tlsCode = MBEDTLS_ERR_SSL_TIMEOUT;
      error = cancelled() ? "Download cancelled." : "Catalog TLS handshake timed out.";
      return -1;
    }
    rc = mbedtls_ssl_handshake(&ssl);
  } while (wantsIo(rc));
  tlsCode = rc;
  const auto verification = mbedtls_ssl_get_verify_result(&ssl);
  // All bits set means no verification result, not a list of certificate faults.
  flags = verification == UINT32_MAX ? 0 : verification;
  if (rc || verification) {
    if (cancelled())
      error = "Download cancelled.";
    else if (rc == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED || rc == MBEDTLS_ERR_X509_FATAL_ERROR ||
             flags) {
      kind = "certificate";
      error = "Certificate rejected. Check trust, hostname and clock.";
      if (sample) sample("tls-rejected");
    } else if (rc == MBEDTLS_ERR_SSL_TIMEOUT) {
      kind = "tls_timeout";
      error = "Catalog TLS handshake timed out.";
    } else
      error = "Cannot reach the catalog over verified TLS.";
    return -1;
  }
  error = nullptr;
  kind = nullptr;
  return 0;
}
int NativeHttps::bioRead(void *ctx, unsigned char *data, size_t n) {
  auto ms = static_cast<NativeHttps *>(ctx)->timeSlice();
  if (!ms)
    return MBEDTLS_ERR_SSL_TIMEOUT;
  const int got = NativeTunnel::read(data, n, ms);
  return got == -2 ? MBEDTLS_ERR_SSL_WANT_READ : got < 0 ? MBEDTLS_ERR_NET_RECV_FAILED : got;
}
int NativeHttps::bioWrite(void *ctx, const unsigned char *data, size_t n) {
  auto ms = static_cast<NativeHttps *>(ctx)->timeSlice();
  if (!ms)
    return MBEDTLS_ERR_SSL_TIMEOUT;
  const int sent = NativeTunnel::write(data, n, ms);
  return sent == -2 ? MBEDTLS_ERR_SSL_WANT_WRITE : sent <= 0 ? MBEDTLS_ERR_NET_SEND_FAILED : sent;
}
int NativeHttps::receive(char *out, int size, int timeout) {
  bound(timeout);
  int rc;
  do {
    if (!timeSlice()) {
      tlsCode = MBEDTLS_ERR_SSL_TIMEOUT;
      return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
    }
    rc = mbedtls_ssl_read(&ssl, reinterpret_cast<unsigned char *>(out), size);
  } while (wantsIo(rc));
  // Only an authenticated close_notify can terminate a close-delimited
  // response. A TCP EOF before HTTP framing is complete is an interruption.
  if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
    return ERR_TCP_TRANSPORT_CONNECTION_CLOSED_BY_FIN;
  if (rc <= 0) {
    tlsCode = rc;
    return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
  }
  return rc;
}
int NativeHttps::send(const char *data, int size, int timeout) {
  bound(timeout);
  int rc;
  do {
    if (!timeSlice()) {
      tlsCode = MBEDTLS_ERR_SSL_TIMEOUT;
      return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
    }
    rc = mbedtls_ssl_write(&ssl, reinterpret_cast<const unsigned char *>(data), size);
  } while (wantsIo(rc));
  if (rc <= 0) {
    tlsCode = rc;
    return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
  }
  return rc;
}
void NativeHttps::close() {
  if (opened) {
    NativeTunnel::close();
    opened = false;
  }
}
} // namespace Catalog
#endif
