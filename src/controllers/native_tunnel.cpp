#include "controllers/native_tunnel.hpp"
#if RR_HAS_MICROLINK && EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
#include "controllers/catalog_profile.hpp"
#include "controllers/native_tunnel_policy.hpp"
#include "controllers/clock.hpp"
#include "reader_paths.hpp"
#include "rr_microlink.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include <algorithm>
#include <atomic>
#include <ctime>
#include <mutex>
#include <sys/time.h>

namespace NativeTunnel {
namespace {
microlink_t *client = nullptr;
microlink_tcp_socket_t *stream = nullptr;
uint32_t peer = 0;
bool fixture = false, relayOnly = false, ephemeral = false, stopping = false;
bool ownerCheckRequested = false;
uint32_t qualifiedPeer = 0;
char qualifiedOwner[17]{};
char auth[160]{};
portMUX_TYPE resultLock = portMUX_INITIALIZER_UNLOCKED;
Snapshot observed{};
std::atomic_bool ownsNetwork{false};
std::recursive_mutex lifecycle;

bool clockReady() {
  if (Clock::valid(time(nullptr))) return true;
#if DATE_TIME_RTC
  time_t t = 0;
  Clock::getDateTime(t);
  timeval now{t, 0};
  if (Clock::valid(t) && settimeofday(&now, nullptr) == 0) return true;
#endif
  return false;
}

int64_t nowMs() { return esp_timer_get_time() / 1000; }
void waitMs(uint32_t ms) { vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(ms))); }
}

bool active() { return ownsNetwork.load(); }
bool useQualifiedOwner(const char *expectedNode, const char *peerIpv4) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  if (!lock || !ReaderPaths::fixtureProfile || active()) return false;
  ownerCheckRequested = true;
  const uint32_t address = peerAddress(peerIpv4);
  if (!address || !expectedNode || strnlen(expectedNode, sizeof(qualifiedOwner)) != 16)
    return false;
  if (qualifiedPeer && (qualifiedPeer != address || strcmp(qualifiedOwner, expectedNode))) return false;
  if (!Catalog::ownerQualifiedForPeer(peerIpv4) || !rr_ml_owner_matches(expectedNode)) return false;
  qualifiedPeer = address;
  memcpy(qualifiedOwner, expectedNode, sizeof(qualifiedOwner));
  return true;
}

bool matchesOwner(const char *expectedNode) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  return lock && !ReaderPaths::fixtureProfile && !active() && rr_ml_owner_matches(expectedNode);
}

bool matchesPeer(const char *ip) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  return lock && client && !stopping && peer == peerAddress(ip) && rr_ml_policy_ready(client);
}
void close() {
  std::lock_guard lock(lifecycle);
  if (stream) {
    microlink_tcp_close(stream);
    stream = nullptr;
  }
}

Snapshot snapshot() {
  portENTER_CRITICAL(&resultLock);
  Snapshot s = observed;
  portEXIT_CRITICAL(&resultLock);
  rr_ml_counts_t counts{};
  rr_ml_counts(&counts);
  s.directTx = counts.direct_tx;
  s.directRx = counts.direct_rx;
  s.derpTx = counts.derp_tx;
  s.derpRx = counts.derp_rx;
  s.minTaskStack = counts.min_stack;
  s.handshakeTx = counts.handshake_tx;
  s.handshakeRx = counts.handshake_rx;
  s.relayStage = counts.relay_stage;
  s.socketError = counts.socket_error;
  return s;
}

bool stop() {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  if (!lock) return false;
  close();
  if (client) {
    stopping = true;
    if (microlink_stop(client) != ESP_OK) return false;
    microlink_destroy(client);
    client = nullptr;
  }
  mbedtls_platform_zeroize(auth, sizeof(auth));
  peer = 0;
  stopping = false;
  portENTER_CRITICAL(&resultLock);
  observed.active = false;
  observed.policyReady = false;
  portEXIT_CRITICAL(&resultLock);
  ownsNetwork = false;
  return true;
}

const char *start(const Options &opts, const Cancel &cancel, const Login &login) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  if (!lock) return "Reader tunnel is busy.";
  uint32_t address = peerAddress(opts.peerIpv4);
  if (!address) return "Invalid catalog peer.";
  if (opts.fixture != ReaderPaths::fixtureProfile || ((opts.relayOnly || opts.ephemeral) && !opts.fixture) ||
      (opts.challengeTtlMs && (!opts.ephemeral || opts.challengeTtlMs > 60000)))
    return "Reader identity scope mismatch.";
  const bool ownerCheck = opts.fixture && !opts.ephemeral && ownerCheckRequested;
  if (ownerCheck && (qualifiedPeer != address || (opts.authKey && opts.authKey[0])))
    return "Qualified reader identity or catalog does not match.";
  if (client) {
    if (!stopping && address == peer && opts.fixture == fixture && opts.relayOnly == relayOnly &&
        opts.ephemeral == ephemeral &&
        rr_ml_policy_ready(client)) return nullptr;
    return "Disconnect the existing reader session first.";
  }
  if (cancel && cancel()) return "Download cancelled.";
  if (!clockReady()) return "Set the reader clock before connecting.";
  if (opts.authKey && opts.authKey[0]) {
    size_t n = strnlen(opts.authKey, sizeof(auth));
    if (!opts.fixture || n >= sizeof(auth)) return "Invalid enrollment credential.";
    memcpy(auth, opts.authKey, n + 1);
  }
  ownsNetwork = true;
  rr_ml_reset_counts();
  portENTER_CRITICAL(&resultLock);
  observed = {};
  portEXIT_CRITICAL(&resultLock);
  peer = address;
  fixture = opts.fixture;
  relayOnly = opts.relayOnly;
  ephemeral = opts.ephemeral;
  microlink_config_t cfg{};
  cfg.auth_key = auth;
  cfg.device_name = ephemeral ? "ribbit-reader-check" : "ribbit-reader";
  cfg.enable_derp = true;
  cfg.enable_stun = cfg.enable_disco = !relayOnly;
  cfg.max_peers = 1;
  cfg.priority_peer_ip = address;
  cfg.advertise_routes = "";
  cfg.rr_fixture = fixture;
  cfg.rr_relay_only = relayOnly;
  cfg.rr_ephemeral = ephemeral;
  if (ownerCheck) memcpy(cfg.rr_qualified_owner, qualifiedOwner, sizeof(qualifiedOwner));
  client = microlink_init(&cfg);
  const char *error = nullptr;
  if (!client || microlink_start(client) != ESP_OK)
    error = "Cannot start the reader tunnel. Check available memory.";
  if (!error) {
    portENTER_CRITICAL(&resultLock);
    observed.active = true;
    portEXIT_CRITICAL(&resultLock);
  }
  int64_t deadline = nowMs() + 90000;
  char shown[MICROLINK_AUTH_URL_MAX]{};
  while (!error) {
    if (cancel && cancel()) { error = "Download cancelled."; break; }
    if (nowMs() >= deadline) {
      if (microlink_is_connected(client)) error = rr_ml_wait_reason(client);
      else if (shown[0] && opts.challengeTtlMs) error = "Reader login expired (fixture timer).";
      else if (shown[0]) error = "Reader login expired. Connect again.";
      else error = rr_ml_wait_reason(client);
      break;
    }
    auto state = microlink_get_state(client);
    if (state == ML_STATE_AUTH_FAILED) {
      error = shown[0] ? "Reader login expired or was rejected. Connect again." : "Reader enrollment was rejected.";
      break;
    }
    if (state == ML_STATE_NEEDS_LOGIN) {
      if (ownerCheck) { error = "The qualified reader requires authorization."; break; }
      if (!login) { error = "Approve this reader through private setup."; break; }
      char url[MICROLINK_AUTH_URL_MAX]{};
      if (microlink_get_auth_url(client, url, sizeof(url)) == ESP_OK && strcmp(shown, url) != 0) {
        if (trustedLogin(url)) {
          if (!shown[0]) deadline = nowMs() + (opts.challengeTtlMs ? opts.challengeTtlMs : 240000);
          memcpy(shown, url, sizeof(shown));
          login(url);
        } else error = "Unexpected reader sign-in address.";
      }
      mbedtls_platform_zeroize(url, sizeof(url));
      if (error) break;
    }
    if (rr_ml_policy_ready(client)) {
      uint8_t hash[8];
      if (!rr_ml_accept_keys(client, hash)) { error = "Cannot save the authorized reader identity."; break; }
      constexpr char hex[] = "0123456789abcdef";
      portENTER_CRITICAL(&resultLock);
      for (unsigned i = 0; i < sizeof(hash); ++i) {
        observed.node[2 * i] = hex[hash[i] >> 4];
        observed.node[2 * i + 1] = hex[hash[i] & 15];
      }
      observed.policyReady = true;
      portEXIT_CRITICAL(&resultLock);
      break;
    }
    waitMs(100);
  }
  if (shown[0]) login(nullptr);
  mbedtls_platform_zeroize(shown, sizeof(shown));
  if (error && !stop()) return "Reader tunnel is still disconnecting.";
  return error;
}

const char *open(const Cancel &cancel, uint32_t timeoutMs) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  if (!lock) return "Reader tunnel is busy.";
  if (!client || stream || stopping) return "Reader tunnel is unavailable.";
  if (!rr_ml_policy_ready(client)) return rr_ml_wait_reason(client);
  int64_t deadline = nowMs() + timeoutMs, retryAt = 0;
  while (nowMs() < deadline) {
    if (cancel && cancel()) { close(); return "Download cancelled."; }
    if (!rr_ml_policy_ready(client)) { close(); return rr_ml_wait_reason(client); }
    if (stream) {
      int rc = rr_ml_poll_open(stream, static_cast<uint32_t>(std::clamp<int64_t>(deadline - nowMs(), 0, 100)));
      if (rc > 0) return nullptr;
      if (rc != -2) { close(); return "Cannot connect to the catalog peer."; }
    } else if (rr_ml_peer_up(client)) {
      const char *reason;
      stream = rr_ml_open(client, &reason);
      if (!stream) return reason;
    } else {
      if (nowMs() >= retryAt) { rr_ml_handshake(client); retryAt = nowMs() + 3000; }
      waitMs(60);
    }
  }
  const char *reason = stream ? "Catalog TCP connection timed out." : rr_ml_peer_wait_reason(client);
  close();
  return reason;
}

int read(void *buf, size_t n, uint32_t ms) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  return lock && !stopping ? rr_ml_read(stream, buf, n, ms) : -1;
}
int write(const void *buf, size_t n, uint32_t ms) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  return lock && !stopping ? rr_ml_write(stream, buf, n, ms) : -1;
}
bool forgetFixture() {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  return lock && !active() && rr_ml_forget(true);
}
bool forgetOwner() {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  return lock && !ReaderPaths::fixtureProfile && !active() && rr_ml_forget(false);
}
bool promoteFixture(const char *expectedNode) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  return lock && !ReaderPaths::fixtureProfile && !active() && rr_ml_promote_fixture(expectedNode);
}
const char *expireEphemeral(const char *expectedNode, const Cancel &cancel) {
  std::unique_lock lock(lifecycle, std::try_to_lock);
  if (!lock || !ReaderPaths::fixtureProfile || !client || stopping || !fixture || !ephemeral)
    return "A disposable active reader is required.";
  auto s = snapshot();
  if (!expectedNode || strnlen(expectedNode, sizeof(s.node)) != 16 || strcmp(s.node, expectedNode) ||
      !rr_ml_policy_ready(client) || (!s.directTx && !s.derpTx) || (!s.directRx && !s.derpRx))
    return "Disposable reader identity or prior transfer unverified.";
  close();
  stopping = true; // Keep other operations out, including callbacks on this task.
  portENTER_CRITICAL(&resultLock);
  observed.policyReady = false;
  portEXIT_CRITICAL(&resultLock);
  const char *error = nullptr;
  for (unsigned mode : {RR_ML_EXPIRY_REQUEST, RR_ML_EXPIRY_CONFIRM}) {
    if (cancel && cancel()) { error = "Node expiry cancelled."; break; }
    if (microlink_stop(client) != ESP_OK) { error = "Cannot quiesce disposable node."; break; }
    mbedtls_platform_zeroize(auth, sizeof(auth));
    if (!rr_ml_prepare_expiry(client, expectedNode, mode) || microlink_start(client) != ESP_OK) {
      error = "Cannot start disposable node expiry check.";
      break;
    }
    const int64_t deadline = nowMs() + 90000;
    int result = 0;
    while (!(result = rr_ml_expiry_status(client)) && nowMs() < deadline) {
      if (cancel && cancel()) { error = "Node expiry cancelled."; break; }
      waitMs(100);
    }
    if (error) break;
    if (result != 1) {
      error = mode == RR_ML_EXPIRY_REQUEST ? "Control did not confirm the self-expiry request."
                                           : "Control did not reject the expired reader identity.";
      break;
    }
  }
  if (!stop()) return "Disposable node is still disconnecting.";
  return error;
}
}
#else
namespace NativeTunnel {
const char *start(const Options &, const Cancel &, const Login &) { return "Native reader tunnel unavailable."; }
const char *open(const Cancel &, uint32_t) { return "Native reader tunnel unavailable."; }
int read(void *, size_t, uint32_t) { return -1; }
int write(const void *, size_t, uint32_t) { return -1; }
void close() {}
bool stop() { return true; }
bool active() { return false; }
bool matchesPeer(const char *) { return false; }
Snapshot snapshot() { return {}; }
bool forgetFixture() { return false; }
bool forgetOwner() { return false; }
bool promoteFixture(const char *) { return false; }
bool useQualifiedOwner(const char *, const char *) { return false; }
bool matchesOwner(const char *) { return false; }
const char *expireEphemeral(const char *, const Cancel &) { return "Native reader tunnel unavailable."; }
}
#endif

#include <cstring>
const char *NativeTunnel::diagnosticKind(const char *reason) {
  if (!reason) return nullptr;
  static constexpr struct { const char *message, *token; } reasons[] = {
    {"Catalog peer is absent from the reader network map.", "peer_absent"},
    {"Reader tunnel authorization changed.", "policy_changed"},
    {"Reader tunnel is unavailable.", "policy_changed"},
    {"Catalog relay is missing from the authenticated network map.", "relay_map"},
    {"Catalog relay DNS or TCP connection timed out.", "relay_dial"},
    {"Catalog relay TLS verification or handshake failed.", "relay_tls"},
    {"Catalog relay registration did not finish.", "relay_auth"},
    {"Catalog peer WireGuard handshake timed out.", "wg_handshake"},
    {"Cannot create the catalog TCP socket.", "socket_create"},
    {"Cannot bind the catalog WireGuard interface.", "bind_interface"},
    {"Cannot bind the reader overlay address.", "bind_source"},
    {"Cannot configure the catalog TCP socket.", "socket_mode"},
    {"Cannot connect to the catalog peer.", "tcp_connect"},
    {"Catalog TCP connection timed out.", "tcp_timeout"},
  };
  for (const auto &entry : reasons)
    if (!std::strcmp(reason, entry.message)) return entry.token;
  return nullptr;
}
