// Exercises real adapter control, identity persistence and socket I/O using
// an in-memory NVS and a deterministic simulated coordinator.
#include "controllers/native_tunnel.hpp"
#include "controllers/native_tunnel_policy.hpp"
#include "controllers/catalog_profile.hpp"
#include <array>
#include <cassert>
#include <cerrno>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Bytes = std::vector<uint8_t>;
std::map<int, Bytes> nvs;
std::vector<netif *> interfaces;
unsigned opens = 0, writes = 0, commits = 0, destroys = 0, joins = 0, checks = 0;
bool policy = true, clockOk = true, stuck = false, writeFail = false, install = true;
bool rejectExpired = true, previousQualification = true;
std::array<uint8_t, 32> expiringKey{};
unsigned stackMargin = 1400, entropy = 0;
microlink_t *current = nullptr;
microlink_state_t nextState = ML_STATE_CONNECTED;
std::string reportedTag = "tag:ribbitreader";
int64_t ms = 0;
void check(bool ok, const char *name) {
    if (!ok) throw std::runtime_error(name);
    ++checks;
}
}
namespace ReaderPaths { bool fixtureProfile = true; }
bool Catalog::ownerQualifiedForPeer(const char *peer) {
    return ReaderPaths::fixtureProfile && previousQualification && peer && !strcmp(peer, "100.65.2.3");
}
bool Clock::valid(time_t) { return clockOk; }
void vTaskDelay(unsigned ticks) { ms += ticks; }
int64_t esp_timer_get_time() { return ms * 1000; }
unsigned uxTaskGetStackHighWaterMark(void *) { return stackMargin; }
void esp_fill_random(void *out, size_t len) {
    for (size_t i = 0; i < len; ++i)
        static_cast<uint8_t *>(out)[i] = static_cast<uint8_t>(++entropy * 17U);
}
void ml_filter_get_stats(ml_filter_stats_t *out) { out->configured = policy; }
netif *netif_get_by_index(uint8_t index) {
    if (!index) return nullptr;
    for (auto *iface : interfaces) if (iface->num + 1 == index) return iface;
    return nullptr;
}
bool ml_wg_mgr_peer_is_up(microlink_t *, uint32_t) { return true; }
int ml_wg_mgr_post_request(microlink_t *, int, uint32_t) { return 0; }
uint32_t ml_tasks_alive(const microlink_t *ml) { return ml->started ? 15 : 0; }
esp_err_t nvs_open(const char *space, int mode, nvs_handle_t *h) {
    ++opens;
    if (!strcmp(space, "rr_tun_test")) *h = 1;
    else if (!strcmp(space, "rr_tun_owner")) *h = 2;
    else return ESP_FAIL;
    return mode == NVS_READONLY && !nvs.count(*h) ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *, void *buf, size_t *len) {
    if (!nvs.count(h)) return ESP_ERR_NVS_NOT_FOUND;
    auto &b = nvs.at(h);
    if (*len < b.size()) return ESP_FAIL;
    memcpy(buf, b.data(), b.size()); *len = b.size();
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *, const void *ptr, size_t n) {
    if (writeFail) return ESP_FAIL;
    ++writes;
    const auto *b = static_cast<const uint8_t *>(ptr);
    nvs[h] = Bytes(b, b + n);
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *) { return nvs.erase(h) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND; }
esp_err_t nvs_commit(nvs_handle_t) { ++commits; return ESP_OK; }
void nvs_close(nvs_handle_t) {}

microlink_t *microlink_init(const microlink_config_t *cfg) {
    assert(!current);
    current = new microlink_t{};
    current->config = *cfg;
    if (rr_ml_load_keys(current) != ESP_OK) { delete current; current = nullptr; }
    return current;
}
esp_err_t microlink_start(microlink_t *ml) {
    ml->started = true;
    if (ml->rr_expiry_mode) {
        check(!ml->config.auth_key && !ml->auth_url[0], "expiry uses no cached challenge or auth key");
        if (ml->rr_expiry_mode == RR_ML_EXPIRY_REQUEST)
            memcpy(expiringKey.data(), ml->wg_public_key, 32);
        else check(!memcmp(expiringKey.data(), ml->wg_public_key, 32), "confirmation uses same reader identity");
        cJSON *reply = cJSON_CreateObject();
        bool revoked = ml->rr_expiry_mode == RR_ML_EXPIRY_CONFIRM && rejectExpired;
        cJSON_AddBoolToObject(reply, "NodeKeyExpired", revoked);
        cJSON_AddBoolToObject(reply, "MachineAuthorized", !revoked);
        rr_ml_expiry_response(ml, reply, true);
        cJSON_Delete(reply);
        return ESP_OK;
    }
    ml->state = nextState; ml->vpn_ip = 0x64400009; ml->rr_peer_installed = install;
    cJSON *self = cJSON_CreateObject();
    cJSON_AddItemToArray(cJSON_AddArrayToObject(self, "Tags"), cJSON_CreateString(reportedTag.c_str()));
    rr_ml_update_tag(ml, self);
    cJSON_Delete(self);
    return ESP_OK;
}
esp_err_t microlink_stop(microlink_t *ml) {
    ++joins;
    if (stuck) return ESP_FAIL;
    ml->started = false; ml->state = ML_STATE_IDLE;
    return ESP_OK;
}
void microlink_destroy(microlink_t *ml) {
    assert(current == ml);
    ++destroys;
    rr_ml_free_relays(ml);
    delete ml;
    current = nullptr;
}
bool microlink_is_connected(const microlink_t *ml) { return ml->state == ML_STATE_CONNECTED; }
uint32_t microlink_get_vpn_ip(const microlink_t *ml) { return ml->vpn_ip; }
microlink_state_t microlink_get_state(const microlink_t *ml) { return ml->state; }
esp_err_t microlink_get_auth_url(microlink_t *, char *url, size_t len) {
    // Locally constructed synthetic string. The test checks presence only.
    snprintf(url, len, "%s%s", "https://login.tailscale.com/a/", "fake-local-challenge");
    return ESP_OK;
}
void microlink_tcp_close(microlink_tcp_socket_t *s) { ::close(s->fd); free(s); }

static void testRelayMap() {
    microlink_t ml{};
    ml.config.priority_peer_ip = NativeTunnel::peerAddress("100.65.2.3");
    cJSON *map = cJSON_Parse(R"({"Peers":[{"ID":2,"Addresses":["100.65.0.1/32"],"HomeDERP":9},{"ID":3,"Addresses":["fd00::3/128","100.65.2.3/32"],"HomeDERP":60}],"DERPMap":{"Regions":{}}})");
    auto *regions = cJSON_GetObjectItem(cJSON_GetObjectItem(map, "DERPMap"), "Regions");
    for (unsigned i = 1; i <= 60; ++i) {
        auto *region = cJSON_AddObjectToObject(regions, std::to_string(i).c_str());
        cJSON_AddNumberToObject(region, "RegionID", i);
        auto *nodes = cJSON_AddArrayToObject(region, "Nodes");
        if (i == 60) {
            for (auto bad : {R"({"HostName":"127.0.0.1"})", R"({"HostName":"relay-a.invalid","STUNOnly":true})",
                             R"({"HostName":"-relay.invalid"})", R"({"HostName":"relay-a.invalid","DERPPort":-1})",
                             R"({"HostName":"relay-a.invalid","CertName":"other.invalid"})"}) {
                cJSON_AddItemToArray(nodes, cJSON_Parse(bad));
            }
        }
        auto *node = cJSON_CreateObject();
        cJSON_AddItemToArray(nodes, node);
        cJSON_AddStringToObject(node, "HostName", ("relay" + std::to_string(i) + ".example.invalid").c_str());
        if (i == 60) cJSON_AddNumberToObject(node, "DERPPort", 8443);
    }
    rr_ml_relay_t relay;
    check(rr_ml_update_relays(&ml, map) && rr_ml_relay_endpoint(&ml, &relay), "fresh catalog relay selected");
    check(relay.region == 60 && relay.port == 8443 && !strcmp(relay.host, "relay60.example.invalid"),
          "full authenticated map beyond 32 regions and four nodes");
    check(!rr_ml_update_relays(&ml, map), "same verified relay does not request reconnect");
    cJSON_Delete(map);
    auto update = [&](const char *json) {
        auto *delta = cJSON_Parse(json);
        check(delta != nullptr, "parse test map");
        bool reconnect = rr_ml_update_relays(&ml, delta);
        cJSON_Delete(delta);
        return reconnect;
    };
    check(!update(R"({"PeersChangedPatch":[{"NodeID":2,"DERPRegion":30},{"NodeID":3,"Online":true}]})"),
          "unrelated or absent DERP changes preserve catalog route");
    check(update(R"({"PeersChangedPatch":[{"NodeID":3,"DERPRegion":40}]})") && rr_ml_relay_endpoint(&ml, &relay) &&
          relay.region == 40 && relay.port == 443, "peer delta moves to new region, requesting reconnect");
    check(update(R"({"PeersRemoved":[3]})") && !rr_ml_relay_endpoint(&ml, &relay), "removal drops relay");
    check(update(R"({"PeersChanged":[{"ID":7,"Addresses":["100.65.2.3/32"],"DERP":"127.3.3.40:15"}]})") &&
          rr_ml_relay_endpoint(&ml, &relay) && relay.region == 15, "legacy peer DERP selection");
    check(update(R"({"PeersChangedPatch":[{"NodeID":7,"DERPRegion":77}]})") && !rr_ml_relay_endpoint(&ml, &relay),
          "missing authenticated region has no fallback");
    check(!update(R"({"PeersChangedPatch":[{"NodeID":7,"DERPRegion":65538}]})"), "region cannot wrap");
    check(!update(R"({"Peers":[{"ID":9,"Addresses":["100.65.2.3/24"],"HomeDERP":1}]})"),
          "subnet advertisement cannot substitute for exact peer");
    check(update(R"({"Peers":[{"ID":10,"Addresses":["100.65.2.3/32"],"HomeDERP":60}]})"), "peer restored");
    check(update(R"({"DERPMap":{"Regions":{"60":{"RegionID":60,"Avoid":true,"Nodes":[{"HostName":"avoided.invalid"}]}}}})") &&
          !rr_ml_relay_endpoint(&ml, &relay), "authenticated map can withdraw the previous route");
    rr_ml_free_relays(&ml);
}

static void testExplicitAuthorization() {
    auto *approved = cJSON_Parse(R"({"MachineAuthorized":true,"NodeKeyExpired":false})");
    check(rr_ml_register_accepted(approved, true), "explicit complete positive registration");
    check(!rr_ml_register_accepted(approved, false), "partial or unverified register response");
    cJSON_Delete(approved);
    for (const char *doc : {R"({})", R"({"MachineAuthorized":false,"NodeKeyExpired":false})",
                            R"({"MachineAuthorized":true,"NodeKeyExpired":true})",
                            R"({"MachineAuthorized":true,"NodeKeyExpired":false,"Error":"denied"})"}) {
        auto *resp = cJSON_Parse(doc);
        check(!rr_ml_register_accepted(resp, true), "closed on absent/negative/malformed registration");
        cJSON_Delete(resp);
    }
    microlink_t ml{};
    ml.state = ML_STATE_CONNECTED; ml.rr_peer_installed = true; ml.vpn_ip = 100;
    auto self = [&](const char *fields) {
        auto *obj = cJSON_Parse((std::string(R"({"Tags":["tag:ribbitreader"],)") + fields + "}").c_str());
        check(obj, "test self node parses");
        rr_ml_update_tag(&ml, obj);
        cJSON_Delete(obj);
        return rr_ml_policy_ready(&ml);
    };
    check(self(R"("KeyExpiry":"0001-01-01T00:00:00Z")"), "Go zero expiry permits tagged reader");
    check(self(R"("KeyExpiry":"2100-11-30T11:28:30.123456+02:30")"), "valid future timezone-aware expiry");
    check(ml.rr_self_expiry == 4131248310U, "expiry converted to UTC epoch");
    check(!self(R"("Expired":true)") && !self(R"("MachineAuthorized":false)"), "explicit self revocation applies immediately");
    check(!self(R"("KeyExpiry":"2001-01-01T00:00:00Z")") && !self(R"("KeyExpiry":"2099-02-29T00:00:00Z")"),
          "elapsed or malformed expiry denies stream");
}

static void testRelayAuthentication() {
    // Independent libsodium crypto_box_easy vector. Reader scalar 33..64,
    // server scalar 1..32, nonce 0..23 and ServerInfo {"Version":2}.
    auto decode = [](const char *hex) {
        Bytes bytes;
        for (; *hex; hex += 2) {
            const char digits[] = {hex[0], hex[1], 0};
            bytes.push_back(static_cast<uint8_t>(std::strtoul(digits, nullptr, 16)));
        }
        return bytes;
    };
    uint8_t reader[32];
    for (unsigned i = 0; i < 32; ++i) reader[i] = 33 + i;
    auto server = decode("07a37cbc142093c8b755dc1b10e86cb426374ad16aa853ed0bdfc0b2b86d1c7c");
    auto info = decode("000102030405060708090a0b0c0d0e0f1011121314151617"
                       "934f0a713f9fb50750f4fdef75599c3669d78d3c284e14bd97d07b3182");
    check(rr_ml_server_info(reader, server.data(), info.data(), info.size()), "standard NaCl DERP ServerInfo opens");
    check(!rr_ml_server_info(reader, server.data(), info.data(), 25), "truncated ServerInfo rejected");
    info.back() ^= 1;
    check(!rr_ml_server_info(reader, server.data(), info.data(), info.size()), "corrupt ServerInfo rejected");
    info.back() ^= 1; server[0] ^= 1;
    check(!rr_ml_server_info(reader, server.data(), info.data(), info.size()), "wrong relay key rejected");
    check(!strcmp(NativeTunnel::diagnosticKind("Cannot bind the reader overlay address."), "bind_source") &&
          !strcmp(NativeTunnel::diagnosticKind("Catalog peer WireGuard handshake timed out."), "wg_handshake") &&
          !NativeTunnel::diagnosticKind("unclassified"), "socket, WireGuard and unknown diagnostics separated");
}

static void testNetifNumbers() {
    netif station{{'s','t'}, 0}, loop{{'l','o'}, 1}, wg{{'w','g'}, 0};
    interfaces = {&station};
    check(rr_ml_assign_netif_number(&wg) && wg.num == 1, "station-first startup gets distinct WG number");
    interfaces = {&loop, &station};
    check(rr_ml_assign_netif_number(&wg) && wg.num == 2, "restart with occupied old WG number finds free index");
    interfaces = {&station, &wg, &loop};
    check(netif_get_by_index(wg.num + 1) == &wg && netif_get_by_index(station.num + 1) == &station,
          "numeric PCB bindings survive reorder");
    interfaces.clear();
    std::array<netif, 255> occupied{};
    for (unsigned n = 0; n < 254; ++n) {
        occupied[n].num = n;
        interfaces.push_back(&occupied[n]);
    }
    check(rr_ml_assign_netif_number(&wg) && wg.num == 254, "index 255 remains usable");
    interfaces.push_back(&wg);
    netif another{{'w','g'}, 87};
    check(!rr_ml_assign_netif_number(&another) && another.num == 87 && !netif_get_by_index(0),
          "exhausted indices fail without installing an unbound interface");
    interfaces.clear();
}

int main() {
    using namespace NativeTunnel;
    testRelayMap();
    testExplicitAuthorization();
    testRelayAuthentication();
    testNetifNumbers();
    Options f{"100.65.2.3", true};
    auto never = [] { return false; };
    auto failure = [&](const Options &o, const char *msg) {
        const char *e = start(o, never);
        check(e && !strcmp(e, msg), msg);
    };
    for (auto ip : {"100.64.0.0","100.127.255.255","100.65.0.7"}) check(peerAddress(ip), "overlay address");
    for (auto ip : {"100.128.0.1","100.63.1.2","100.100.100.100","100.64.0.01","100.64.0.1/32",
                    "100.64.0.1:443","100.64.0.1.","100.64.","100.64.0.299"," 100.64.0.1","127.0.0.1",""})
        check(!peerAddress(ip), "reject noncanonical/nonpeer IPv4");
    check(!trustedLogin("https://login.tailscale.com.invalid/a/tmp"), "reject another login origin");
    check(!trustedLogin("https://login.tailscale.com/a/abc?redirect=x"), "reject unexpected challenge form");
    check(!trustedLogin("http://login.tailscale.com/a/abc"), "require TLS");
    Options owner{"100.65.2.3"};
    failure(owner, "Reader identity scope mismatch.");
    clockOk = false; failure(f, "Set the reader clock before connecting."); clockOk = true;
    auto noPersist = opens;
    Options temporary = f; temporary.ephemeral = true; temporary.challengeTtlMs = 170;
    nextState = ML_STATE_NEEDS_LOGIN;
    unsigned shown = 0, dismissed = 0;
    auto display = [&](const char *p) { if (p) ++shown; else ++dismissed; };
    auto *error = start(temporary, never, display);
    check(error && !strcmp(error,"Reader login expired (fixture timer)."), "injected expiry classified");
    check(shown == 1 && dismissed == 1 && !active(), "challenge securely dismissed on expiry");
    unsigned firstEntropy = entropy;
    error = start(temporary, [&] { return shown == 2; }, display);
    check(error && !strcmp(error, "Download cancelled.") && dismissed == 2, "fresh login cancels and dismisses");
    check(entropy > firstEntropy && opens == noPersist && nvs.empty(), "ephemeral fixture never accessed NVS");
    nextState = ML_STATE_AUTH_FAILED;
    failure(f, "Reader enrollment was rejected.");
    nextState = ML_STATE_CONNECTED; policy = false;
    failure(f, "Reader packet filter has not arrived."); policy = true;
    install = false; failure(f, "Catalog peer is absent from the reader network map."); install = true;
    reportedTag = "tag:wrong"; failure(f, "Reader tag approval is required."); reportedTag = "tag:ribbitreader";
    check(nvs.empty() && writes == 0, "no persisted keys before accepted tag, filter, peer");
    writeFail = true; failure(f, "Cannot save the authorized reader identity."); writeFail = false;
    check(!start(f, never) && active(), "accepted scoped fixture");
    auto saved = snapshot();
    std::string fp(saved.node);
    check(fp.size() == 16 && saved.policyReady && saved.active, "authenticated node fingerprint");
    check(writes == 1 && commits == 1 && nvs.count(1) && !nvs.count(2), "single fixture NVS commit");
    check(matchesPeer(f.peerIpv4) && !matchesPeer("100.65.2.4"), "catalog target must match current peer");
    check(expireEphemeral(fp.c_str(), never) != nullptr && active(), "cannot expire promotable node");
    check(!start(f, never) && writes == 1, "idempotent identical start");
    Options mismatch = f; mismatch.relayOnly = true;
    check(start(mismatch, never) != nullptr && active(), "no route change on live stream");
    check(!promoteFixture(fp.c_str()) && !forgetFixture(), "identity changes require stopped tunnel");
    check(open(never, 150) != nullptr, "no TCP fallback without WG interface");
    // Exercise bounded read/write and peer EOF using socketpair on an accepted
    // test session, independent of the kernel's external interfaces.
    int pair[2]; check(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0, "create local wire");
    microlink_tcp_socket_t s{current, pair[0], 0, 443, true};
    char buf[8]{};
    check(rr_ml_read(&s, buf, sizeof(buf), 1) == -2, "timeout is distinct from EOF");
    check(::write(pair[1], "ab", 2) == 2 && rr_ml_read(&s, buf, sizeof(buf), 10) == 2, "partial TCP read");
    check(rr_ml_write(&s, "cd", 2, 10) == 2 && ::read(pair[1], buf, 8) == 2, "partial TCP write");
    check(!memcmp(buf,"cd",2), "TLS bytes unchanged");
    policy = false; check(rr_ml_write(&s, "cd", 2, 1) == -1, "live filter invalidation prevents send"); policy = true;
    ::close(pair[1]); check(rr_ml_read(&s, buf, sizeof(buf), 10) == 0, "orderly EOF"); ::close(pair[0]);
    rr_ml_sent(false, 211); rr_ml_received(false, 496); rr_ml_sent(true, 401); rr_ml_received(true, 990);
    rr_ml_handshake_sent(1, 148); rr_ml_handshake_sent(2, 92);
    rr_ml_handshake_sent(4, 148); rr_ml_handshake_sent(1, 60);
    rr_ml_handshake_received(); rr_ml_relay_stage(current, 3);
    netif missing{{'w', 'g'}, 253};
    current->wg_netif = &missing;
    const char *socketReason = nullptr;
    check(!rr_ml_open(current, &socketReason) && !strcmp(diagnosticKind(socketReason), "bind_interface") &&
          snapshot().socketError, "report failing real Linux bind with errno");
    current->wg_netif = nullptr;
    rr_ml_stack_sample(); stackMargin = 1152; rr_ml_stack_sample();
    stuck = true; unsigned before = destroys;
    check(!stop() && active() && destroys == before, "timed-out stop retains live context");
    stuck = false; check(stop() && stop() && !active(), "retry and idempotent stop");
    auto final = snapshot();
    check(final.handshakeTx == 2 && final.handshakeRx == 1 && final.relayStage == 3 && final.socketError,
          "control diagnostics distinct from payload counters survive stop");
    check(final.directTx == 211 && final.directRx == 496 && final.derpTx == 401 && final.derpRx == 990,
          "per-route byte counters retained after stop");
    check(final.minTaskStack == 1152 && !final.active && !final.policyReady, "stack minimum and shutdown state");
    check(!start(f, never) && fp == snapshot().node && !snapshot().directTx && writes == 1,
          "reconnect retains keys and resets session counters");
    check(stop() && !promoteFixture("0000000000000000") && !promoteFixture("bad"), "reject wrong node");
    check(!promoteFixture(fp.c_str()) && !matchesOwner(fp.c_str()), "fixture cannot promote or rearm owner mode");
    ReaderPaths::fixtureProfile = false;
    check(!promoteFixture("0000000000000000") && !promoteFixture("bad"), "owner checks promotion fingerprint");
    check(promoteFixture(fp.c_str()) && !nvs.count(1) && nvs.count(2), "promote specifically qualified node");
    check(promoteFixture(fp.c_str()), "repeat after interrupted handoff");
    check(matchesOwner(fp.c_str()) && !matchesOwner("bad"), "normal-mode read-only owner fingerprint");
    check(!start(owner, never) && fp == snapshot().node && stop(), "owner reuses qualified node");
    ReaderPaths::fixtureProfile = true;
    check(!start(f, never) && fp != snapshot().node, "second isolated identity is fresh");
    auto other = snapshot(); check(stop(), "second fixture disconnected");
    ReaderPaths::fixtureProfile = false;
    check(!promoteFixture(other.node), "never replace different owner");
    ReaderPaths::fixtureProfile = true;
    check(forgetFixture() && !nvs.count(1) && nvs.count(2), "targeted fixture cleanup preserves owner");
    const uint8_t ok[] = {0x88}, tableUpdate[] = {0x3f, 0xe1, 0x1f, 0x88}, forbidden[] = {0x8d};
    check(rr_ml_headers_ok(ok, sizeof(ok), 4), "static 200 status");
    check(rr_ml_headers_ok(tableUpdate, sizeof(tableUpdate), 4), "HPACK table update before status");
    check(!rr_ml_headers_ok(forbidden, sizeof(forbidden), 4) && !rr_ml_headers_ok(ok, 1, 8),
          "unrecognized status and invalid padding fail expiry closed");
    for (bool rejects : {false, true}) {
        rejectExpired = rejects;
        check(!start(temporary, never), "enroll independent disposable node");
        auto node = snapshot();
        check(fp != node.node && expireEphemeral(node.node, never), "cannot expire without prior transfer");
        rr_ml_sent(false, 91); rr_ml_received(false, 490);
        check(expireEphemeral(fp.c_str(), never) && active(), "does not expire another fingerprint");
        const char *e = expireEphemeral(node.node, never);
        check((e == nullptr) == rejects && !active(), "post-expiry requires genuine same-key rejection");
        check(nvs.size() == 1 && nvs.count(2), "disposable identity never occupies persisted slot");
    }
    // A subsequent app-only update has only the promoted identity. Keep a
    // stale, different fixture row here to prove it is ignored and preserved.
    check(!start(f, never) && fp != snapshot().node && stop(), "unqualified fixture stays isolated");
    const auto durable = nvs;
    const auto previousWrites = writes, previousCommits = commits, previousEntropy = entropy;
    ReaderPaths::fixtureProfile = false;
    check(!useQualifiedOwner(fp.c_str(), f.peerIpv4), "normal boot cannot request qualification scope");
    ReaderPaths::fixtureProfile = true;
    previousQualification = false;
    check(!useQualifiedOwner(fp.c_str(), f.peerIpv4), "previous owner qualification required");
    failure(f, "Qualified reader identity or catalog does not match.");
    previousQualification = true;
    check(!useQualifiedOwner(nullptr, f.peerIpv4) && !useQualifiedOwner(fp.c_str(), "100.65.2.9") &&
          !useQualifiedOwner("0000000000000000", f.peerIpv4), "stored peer and existing public key both required");
    auto ownerBytes = nvs.at(2);
    nvs.erase(2);
    check(!useQualifiedOwner(fp.c_str(), f.peerIpv4), "missing owner rejected before handshake");
    nvs[2] = ownerBytes;
    nvs.at(2)[0] = 0;
    check(!useQualifiedOwner(fp.c_str(), f.peerIpv4), "invalid owner version rejected");
    nvs[2] = ownerBytes;
    check(useQualifiedOwner(fp.c_str(), f.peerIpv4) && useQualifiedOwner(fp.c_str(), f.peerIpv4),
          "accepted device-bound tuple can be received again");
    check(!useQualifiedOwner(other.node, f.peerIpv4), "bound fixture cannot switch to stale peer identity");
    Options foreign = f; foreign.peerIpv4 = "100.65.2.9";
    failure(foreign, "Qualified reader identity or catalog does not match.");
    Options withAuth = f; withAuth.authKey = "synthetic-local-test";
    failure(withAuth, "Qualified reader identity or catalog does not match.");
    check(!forgetOwner() && !promoteFixture(other.node), "qualification cannot modify durable owner");
    check(!start(f, never) && fp == snapshot().node && current->rr_keys_saved, "new image uses promoted owner keys");
    check(!useQualifiedOwner(fp.c_str(), f.peerIpv4) && start(withAuth, never), "live primary cannot change binding or auth");
    rr_ml_sent(false, 89); rr_ml_received(false, 92);
    check(expireEphemeral(fp.c_str(), never) && active() && stop(), "live upgrade primary cannot be expired");
    Options forced = f; forced.relayOnly = true;
    check(!start(forced, never) && fp == snapshot().node && current->config.rr_relay_only && stop(),
          "new forced relay session keeps accepted identity");
    unsigned prompts = 0;
    nextState = ML_STATE_NEEDS_LOGIN;
    check(start(f, never, [&](const char *) { ++prompts; }) && !prompts && !active(),
          "prior owner that requires reauthorization cannot expose or follow a login");
    nextState = ML_STATE_CONNECTED;
    nvs.erase(2);
    check(start(f, never) && !active() && !nvs.count(2), "missing owner on reconnect cannot rekey");
    nvs[2] = durable.at(1);
    check(start(f, never) && !active(), "changed owner on reconnect does not authenticate");
    nvs[2] = ownerBytes;
    check(durable == nvs && writes == previousWrites && commits == previousCommits && entropy == previousEntropy,
          "primary qualification never generates keys or writes either namespace");
    temporary.authKey = "synthetic-sacrificial-test";
    check(!start(temporary, never) && !current->config.rr_qualified_owner[0] && !current->rr_keys_saved &&
          fp != snapshot().node, "disposable keeps independent RAM keys when owner binding exists");
    auto expendable = snapshot();
    rr_ml_sent(false, 89); rr_ml_received(false, 92);
    check(!expireEphemeral(expendable.node, never) && durable == nvs, "only the disposable self-expires");
    check(!start(f, never) && fp == snapshot().node && stop() && durable == nvs,
          "unchanged owner still connects after disposable expiry");
    printf("%u native tunnel checks passed\n", checks);
}
