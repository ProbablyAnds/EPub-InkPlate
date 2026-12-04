#pragma once
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD && RR_HAS_MICROLINK
#include "models/opds_import.hpp"
#include "esp_transport.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

namespace Catalog {
// One GET owns this handle. The HTTP client borrows it and is destroyed first.
class NativeHttps {
public:
  using Sample = void (*)(const char *);
  NativeHttps(const std::string &hostname, const char *ca, const Opds::Cancel &cancel, int64_t deadline,
              Sample sample = nullptr);
  ~NativeHttps();
  NativeHttps(const NativeHttps &) = delete;
  NativeHttps &operator=(const NativeHttps &) = delete;
  esp_transport_handle_t transport() const { return handle; }
  const char *failure() const { return error; }
  unsigned certificateFlags() const { return flags; }
  int tlsError() const { return tlsCode; }
  const char *failureKind() const { return kind; }

private:
  const std::string &name;
  const char *pem;
  const Opds::Cancel &cancelled;
  const int64_t requestDeadline;
  Sample sample;
  int64_t ioDeadline = 0;
  esp_transport_handle_t handle = nullptr;
  mbedtls_ssl_config config{};
  mbedtls_ssl_context ssl{};
  mbedtls_x509_crt anchor{};
  bool opened = false;
  const char *error = nullptr;
  const char *kind = nullptr;
  int tlsCode = 0;
  unsigned flags = 0;
  bool trust();
  int connect(const char *host, int port, int timeout);
  int receive(char *out, int size, int timeout);
  int send(const char *data, int size, int timeout);
  void close();
  void bound(int timeout);
  uint32_t timeSlice() const;
  static int bioRead(void *ctx, unsigned char *data, size_t n);
  static int bioWrite(void *ctx, const unsigned char *data, size_t n);
};
} // namespace Catalog
#endif
