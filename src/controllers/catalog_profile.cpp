#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
#include "controllers/catalog_profile.hpp"
#include "models/opds.hpp"
#include "controllers/native_catalog_target.hpp"
#include "esp_app_desc.h"
#include "models/edition_digest.hpp"
#include "driver/uart.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "reader_paths.hpp"
#include "controllers/settings_store.hpp"

#include <charconv>
#include <cstdio>

#include "nvs_flash.h"
#include <cstring>

namespace SettingsStore {
namespace {
constexpr char fixtureNamespace[] = "rr_fixture_cfg";
const char *run() {
  const char *name = strrchr(ReaderPaths::root(), '/');
  if (!ReaderPaths::fixtureProfile || !name || strncmp(name, "/rr-test-", 9))
    return nullptr;
  const char *id = name + 9;
  return strlen(id) == 24 && strspn(id, "0123456789abcdef") == 24 ? id : nullptr;
}
esp_err_t checkRun(nvs_handle_t h, const char *id) {
  char stored[25]{};
  size_t n = sizeof(stored);
  const auto err = nvs_get_str(h, "run", stored, &n);
  if (err != ESP_OK)
    return err;
  return n == sizeof(stored) && !memcmp(stored, id, sizeof(stored)) ? ESP_OK : ESP_ERR_INVALID_STATE;
}
} // namespace
bool claimFixture() {
  auto *id = run();
  nvs_handle_t h;
  if (!id || nvs_open(fixtureNamespace, NVS_READWRITE, &h) != ESP_OK)
    return false;
  auto err = checkRun(h, id);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    err = nvs_set_str(h, "run", id);
    if (err == ESP_OK)
      err = nvs_commit(h);
  }
  nvs_close(h);
  return err == ESP_OK;
}
esp_err_t open(const char *ownerNamespace, nvs_open_mode_t mode, nvs_handle_t *h) {
  if (!ReaderPaths::fixtureProfile)
    return nvs_open(ownerNamespace, mode, h);
  auto *id = run();
  if (!id)
    return ESP_ERR_INVALID_STATE;
  auto err = nvs_open(fixtureNamespace, mode, h);
  if (err == ESP_OK) {
    err = checkRun(*h, id);
    if (err != ESP_OK)
      nvs_close(*h);
  }
  return err;
}
bool clearFixture() {
  // Cleanup is allowed immediately after mounting SD, before NVSMgr::setup.
  auto *id = run();
  if (!id || nvs_flash_init() != ESP_OK)
    return false;
  nvs_handle_t h;
  auto err = nvs_open(fixtureNamespace, NVS_READONLY, &h);
  if (err == ESP_ERR_NVS_NOT_FOUND)
    return true;
  if (err != ESP_OK)
    return false;
  err = checkRun(h, id);
  nvs_close(h);
  if (err == ESP_ERR_NVS_NOT_FOUND || err == ESP_ERR_INVALID_STATE)
    return true;
  if (err != ESP_OK || open(nullptr, NVS_READWRITE, &h) != ESP_OK)
    return false;
  // Remove the claim last. A reset halfway through leaves cleanup retryable.
  for (const char *key : {"station", "forget", "catalog_label", "profile", "native_profile", "native_selected", "run"}) {
    err = nvs_erase_key(h, key);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
      break;
    err = nvs_commit(h);
    if (err != ESP_OK)
      break;
  }
  nvs_close(h);
  return err == ESP_OK;
}
} // namespace SettingsStore

namespace {
constexpr size_t CA_LIMIT = 3072;
constexpr size_t PROFILE_LIMIT = Opds::MAX_URL + CA_LIMIT + 200;
constexpr uart_port_t PORT = UART_NUM_0;
bool readExact(char *buf, size_t size, int64_t deadline) {
  size_t received = 0;
  while (received != size && esp_timer_get_time() < deadline) {
    auto n = uart_read_bytes(PORT, buf + received, size - received, pdMS_TO_TICKS(75));
    if (n < 0)
      return false;
    received += n;
  }
  return received == size;
}
} // namespace
namespace Catalog {
bool validCa(const std::string &pem) {
  if (pem.empty())
    return true;
  if (pem.find('\0') != pem.npos || !pem.starts_with("-----BEGIN CERTIFICATE-----"))
    return false;
  mbedtls_x509_crt cert;
  mbedtls_x509_crt_init(&cert);
  bool valid = mbedtls_x509_crt_parse(&cert, reinterpret_cast<const unsigned char *>(pem.c_str()),
                                      pem.size() + 1) == 0 &&
               mbedtls_x509_crt_get_ca_istrue(&cert) == 1 && !cert.next;
  mbedtls_x509_crt_free(&cert);
  return valid;
}
bool clearFixtureSettings() { return SettingsStore::clearFixture(); }
static Profile emptyProfile(bool native) {
  Profile profile;
  profile.native = native;
  if (native)
    profile.label = "Private catalog";
  return profile;
}
static Profile readProfile(bool native, bool owner = false) {
  Profile result = emptyProfile(native);
  nvs_handle_t h;
  if ((owner ? nvs_open("rr_catalog_v1", NVS_READONLY, &h) :
               SettingsStore::open("rr_catalog_v1", NVS_READONLY, &h)) != ESP_OK)
    return result;
  size_t n = 0;
  if (nvs_get_blob(h, native ? "native_profile" : "profile", nullptr, &n) == ESP_OK && n > 0 && n <= PROFILE_LIMIT) {
    std::string s(n, '\0');
    if (nvs_get_blob(h, native ? "native_profile" : "profile", s.data(), &n) == ESP_OK) {
      const bool overlay = s.starts_with("RRN1\n");
      if (native != overlay) {
        nvs_close(h);
        return result;
      }
      if (overlay) {
        s.erase(0, 5);
        const auto split = s.find('\n');
        if (split != s.npos) {
          result.peer = s.substr(0, split);
          s.erase(0, split + 1);
        }
      }
      bool keyed = s.starts_with("RR3\n");
      if (keyed || s.starts_with("RR2\n")) {
        s.erase(0, 4);
        auto split = s.find('\n');
        if (split != s.npos) {
          result.label = s.substr(0, split);
          s.erase(0, split + 1);
        }
        split = s.find('\n');
        if (split != s.npos) {
          result.gateway = s.substr(0, split);
          s.erase(0, split + 1);
        }
        if (keyed) {
          split = s.find('\n');
          if (split != s.npos) {
            result.key = s.substr(0, split);
            s.erase(0, split + 1);
          }
        }
      }
      auto end = s.find('\n');
      if (end != s.npos) {
        result.url = s.substr(0, end);
        result.ca = s.substr(end + 1);
      }
    }
  }
  nvs_close(h);
  if (!result.url.empty() && result.key.empty())
    result.key = Opds::digestText(result.url);
  if (!result.url.empty() &&
      (result.key.size() != 64 || result.key.find_first_not_of("0123456789abcdef") != result.key.npos))
    return emptyProfile(native);
  if (native && !result.url.empty() &&
      (!overlayPeer(result.peer) || !result.gateway.empty() || nativeHostname(result.url, "").empty()))
    return emptyProfile(true);
  return result;
}
Profile homeProfile() { return readProfile(false); }
Profile nativeProfile() { return readProfile(true); }

static constexpr const char *qualifiedKey = "qualified_elf";
#if RR_HAS_MICROLINK
using ElfDigest = uint8_t[sizeof(esp_app_desc_t::app_elf_sha256)];
static bool readQualifiedElf(ElfDigest &recorded) {
  nvs_handle_t h;
  if (nvs_open("rr_catalog_v1", NVS_READONLY, &h) != ESP_OK)
    return false;
  size_t len = sizeof(recorded);
  const ElfDigest unset{};
  const bool valid = nvs_get_blob(h, qualifiedKey, recorded, &len) == ESP_OK &&
                     len == sizeof(recorded) && memcmp(recorded, unset, len) != 0;
  nvs_close(h);
  return valid;
}
#endif
bool nativeQualified() {
#if RR_HAS_MICROLINK
  ElfDigest recorded{};
  return !ReaderPaths::fixtureProfile && readQualifiedElf(recorded) &&
         !memcmp(recorded, esp_app_get_description()->app_elf_sha256, sizeof(recorded));
#else
  return false;
#endif
}
bool ownerQualifiedForPeer(const char *peerIpv4) {
#if RR_HAS_MICROLINK
  ElfDigest accepted{};
  if (!ReaderPaths::fixtureProfile || !peerIpv4 || !readQualifiedElf(accepted))
    return false;
  const auto profile = readProfile(true, true);
  return !profile.url.empty() && profile.peer == peerIpv4;
#else
  return false;
#endif
}
bool qualifyNativeImage() {
#if RR_HAS_MICROLINK
  if (ReaderPaths::fixtureProfile)
    return false;
  nvs_handle_t h;
  if (nvs_open("rr_catalog_v1", NVS_READWRITE, &h) != ESP_OK)
    return false;
  const auto &digest = esp_app_get_description()->app_elf_sha256;
  const bool saved = nvs_set_blob(h, qualifiedKey, digest, sizeof(digest)) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  return saved && nativeQualified();
#else
  return false;
#endif
}
Profile selectedProfile() {
  nvs_handle_t h;
  if ((!ReaderPaths::fixtureProfile && !nativeQualified()) ||
      SettingsStore::open("rr_catalog_v1", NVS_READONLY, &h) != ESP_OK)
    return homeProfile();
  uint8_t selected = 0;
  nvs_get_u8(h, "native_selected", &selected);
  nvs_close(h);
  return selected == 1 ? nativeProfile() : homeProfile();
}
bool selectNative(bool selected) {
  nvs_handle_t h;
  if ((selected && !ReaderPaths::fixtureProfile && !nativeQualified()) ||
      SettingsStore::open("rr_catalog_v1", NVS_READWRITE, &h) != ESP_OK)
    return false;
  bool ok = nvs_set_u8(h, "native_selected", selected) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  return ok;
}
static bool saveProfile(const Profile &profile, bool native) {
  if (native && !profile.url.empty() &&
      (!overlayPeer(profile.peer) || !profile.gateway.empty() || nativeHostname(profile.url, "").empty()))
    return false;
  if (profile.label.empty() || profile.label.size() > 56 || profile.label.find("://") != profile.label.npos ||
      profile.label.find_first_of("\n\r\t") != profile.label.npos || profile.gateway.size() > 15 ||
      profile.gateway.find_first_not_of("0123456789.") != profile.gateway.npos ||
      profile.url.size() > Opds::MAX_URL || profile.ca.size() > CA_LIMIT ||
      (!profile.url.empty() && Opds::resolve(profile.url, "").empty()) ||
      (profile.url.empty() && !profile.ca.empty()) || !validCa(profile.ca))
    return false;
  nvs_handle_t h;
  if (SettingsStore::open("rr_catalog_v1", NVS_READWRITE, &h) != ESP_OK)
    return false;
  auto previous = readProfile(native);
  std::string key;
  if (!previous.url.empty() && !Opds::resolve(previous.url, profile.url).empty())
    key = previous.key;
  else if (!profile.url.empty()) {
    // This non-secret logical ID survives credential rotation on one origin.
    uint8_t seed[32];
    esp_fill_random(seed, sizeof(seed));
    key = Opds::digestText(std::string_view(reinterpret_cast<const char *>(seed), sizeof(seed)));
  }
  std::string encoded =
      "RR3\n" + profile.label + "\n" + profile.gateway + "\n" + key + "\n" + profile.url + "\n" + profile.ca;
  if (native)
    encoded.insert(0, "RRN1\n" + profile.peer + "\n");
  const char *blob = native ? "native_profile" : "profile";
  auto err = profile.url.empty() ? nvs_erase_key(h, blob)
                                 : nvs_set_blob(h, blob, encoded.data(), encoded.size());
  bool ok = (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  if (!ok)
    return false;
  auto readback = readProfile(native);
  return readback.url == profile.url &&
         (profile.url.empty() || (readback.ca == profile.ca && readback.label == profile.label &&
                                  readback.gateway == profile.gateway && readback.key == key &&
                                  (!native || readback.peer == profile.peer)));
}
bool saveHome(const Profile &profile) { return !profile.native && saveProfile(profile, false); }
bool saveNative(const Profile &profile) { return saveProfile(profile, true); }
const char *receiveHomeProfile(Profile &draft, bool uartAlreadyOpen) {
  if (ReaderPaths::fixtureProfile ||
      (uartAlreadyOpen ? !uart_is_driver_installed(PORT) :
                         uart_driver_install(PORT, 8192, 0, 0, nullptr, 0) != ESP_OK))
    return "USB setup is unavailable.";
  struct Close {
    bool ownsDriver;
    ~Close() { if (ownsDriver) uart_driver_delete(PORT); }
  } close{!uartAlreadyOpen};
  uint32_t nonce = esp_random();
  const char *protocol = draft.native ? "RR-CA2" : "RR-CA1";
  printf("\n%s READY %08lx\n", protocol, (unsigned long)nonce);
  fflush(stdout);
  const int64_t deadline = esp_timer_get_time() + 20000000;
  std::string header;
  char c = 0;
  while (header.size() < 64 && readExact(&c, 1, deadline)) {
    if (c == '\n')
      break;
    header += c;
  }
  unsigned long check = 0;
  size_t urlBytes = 0, caBytes = 0, peerBytes = 0;
  char extra;
  const bool validHeader = draft.native
      ? (sscanf(header.c_str(), "RR-CA2 %lx %zu %zu %zu %c", &check, &urlBytes, &caBytes, &peerBytes, &extra) == 4 &&
         peerBytes > 0 && peerBytes <= 15)
      : sscanf(header.c_str(), "RR-CA1 %lx %zu %zu %c", &check, &urlBytes, &caBytes, &extra) == 3;
  if (c != '\n' || !validHeader ||
      check != nonce || urlBytes == 0 || urlBytes > Opds::MAX_URL || caBytes > CA_LIMIT)
    return "USB setup expired or invalid.";
  Profile profile{std::string(urlBytes, '\0'), std::string(caBytes, '\0')};
  profile.peer.resize(peerBytes);
  bool saved = readExact(profile.url.data(), urlBytes, deadline) &&
               readExact(profile.ca.data(), caBytes, deadline) && readExact(profile.peer.data(), peerBytes, deadline) &&
               (!draft.native || (overlayPeer(profile.peer) && !nativeHostname(profile.url, "").empty())) &&
               !Opds::resolve(profile.url, "").empty() &&
               validCa(profile.ca);
  if (saved) {
    draft.url = std::move(profile.url);
    draft.ca = std::move(profile.ca);
    draft.peer = std::move(profile.peer);
  }
  printf("\n%s %s %08lx\n", protocol, saved ? "RECEIVED" : "FAILED", (unsigned long)nonce);
  fflush(stdout);
  return saved ? nullptr : "Cannot receive the private address or CA.";
}
} // namespace Catalog
#endif
