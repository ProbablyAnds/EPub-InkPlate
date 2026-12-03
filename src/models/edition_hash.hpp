#pragma once
#include <string>
#if defined(ESP_PLATFORM)
#include "mbedtls/sha256.h"
#else
#include <openssl/evp.h>
#endif

namespace Opds {
class EditionHash {
#if defined(ESP_PLATFORM)
  mbedtls_sha256_context ctx;
public:
  EditionHash() { mbedtls_sha256_init(&ctx); mbedtls_sha256_starts(&ctx, 0); }
  ~EditionHash() { mbedtls_sha256_free(&ctx); }
  void update(const char *p, size_t n) { mbedtls_sha256_update(&ctx, reinterpret_cast<const unsigned char *>(p), n); }
#else
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
public:
  EditionHash() { EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr); }
  ~EditionHash() { EVP_MD_CTX_free(ctx); }
  void update(const char *p, size_t n) { EVP_DigestUpdate(ctx, p, n); }
#endif
  std::string finish() {
    unsigned char bytes[32]{};
#if defined(ESP_PLATFORM)
    mbedtls_sha256_finish(&ctx, bytes);
#else
    EVP_DigestFinal_ex(ctx, bytes, nullptr);
#endif
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned char b : bytes) { out += hex[b >> 4]; out += hex[b & 15]; }
    return out;
  }
};
}
