#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace NativeTunnel {
using Cancel = std::function<bool()>;
// The private, expiring login URL is borrowed during this call. nullptr dismisses it.
using Login = std::function<void(const char *)>;

struct Options {
  const char *peerIpv4;
  bool fixture = false;
  bool relayOnly = false;
  const char *authKey = nullptr;
  bool ephemeral = false; // isolated RAM-only fixture identity
  uint32_t challengeTtlMs = 0; // fixture expiry injection after a real challenge
};

// Route counters belong to the single pinned peer. They count encrypted WG
// transport data, excluding keepalives and handshakes. Capture deltas around
// the acquisition. They survive stop() and are reset at the next start.
struct Snapshot {
  uint64_t directTx = 0, directRx = 0, derpTx = 0, derpRx = 0;
  char node[17] = {}; // first 8 bytes of SHA-256 of the reader's public node key
  bool active = false, policyReady = false;
  uint32_t minTaskStack = 0; // bytes, zero until measured
  uint32_t handshakeTx = 0, handshakeRx = 0; // written or authenticated WG control packets
  uint8_t relayStage = 0; // none, DNS/TCP, TLS, DERP registration, ready
  int socketError = 0; // numeric errno from the most recent tunnel TCP failure
};

// One catalog worker owns the lifecycle and the single open stream. Wi-Fi
// must already be up. Repeated start with an identical live session is safe.
const char *start(const Options &, const Cancel &, const Login &login = {});
const char *open(const Cancel &, uint32_t timeoutMs);
// Positive = bytes, 0 = EOF, -1 = fatal, -2 = no progress before timeout.
int read(void *, size_t, uint32_t timeoutMs);
int write(const void *, size_t, uint32_t timeoutMs);
void close();
// On false workers are still draining. Retain ownership and retry before
// powering down Wi-Fi or starting another session.
bool stop();
bool active();
bool matchesPeer(const char *peerIpv4);
Snapshot snapshot();
const char *diagnosticKind(const char *reason); // fixed token for known tunnel errors

// Targeted identity operations, only while fully stopped. Promotion requires
// an authorized fixture identity and never overwrites a different owner node.
bool forgetFixture();
bool forgetOwner();
bool promoteFixture(const char *expectedNode);
// An upgrade fixture may use the accepted identity only for its stored peer.
// A binding lasts for this fixture boot, including fresh relay/direct sessions.
bool useQualifiedOwner(const char *expectedNode, const char *peerIpv4);
// Normal-mode activation can confirm an existing owner without moving any keys.
bool matchesOwner(const char *expectedNode);
// Self-expire only an active RAM-only fixture node with authenticated prior
// peer traffic. A second control registration must deny the same node key.
const char *expireEphemeral(const char *expectedNode, const Cancel &cancel);
} // namespace NativeTunnel
