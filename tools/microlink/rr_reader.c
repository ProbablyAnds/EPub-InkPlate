// Reader-specific identity and diagnostics for the pinned MicroLink component.
#include "microlink_internal.h"
#include "rr_microlink.h"
#include "ml_filter.h"
#include "x25519.h"
#include "esp_random.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"
#include "cJSON.h"
#include "nvs.h"
#include <string.h>
#include <stdio.h>
#include <time.h>

#if !CONFIG_ML_PACKET_FILTER_ENFORCE || !CONFIG_ML_DERP_VERIFY_CERT || !CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#error The reader requires enforced packet filtering and verified DERP certificates.
#endif
#if CONFIG_ML_ZERO_COPY_WG || CONFIG_ML_SUBNET_ROUTER || CONFIG_ML_ENABLE_CELLULAR || CONFIG_ML_MAX_PEERS != 1
#error The reader is a single-peer Wi-Fi client with no forwarded subnet.
#endif
#if CONFIG_ML_CTRL_TLS && !CONFIG_ML_CTRL_TLS_VERIFY_CERT
#error An outer control TLS connection must verify the certificate and hostname.
#endif

typedef struct {
    uint8_t version, machine[32], node[32], disco[32];
} rr_keys_t;

static const char *key_space(bool fixture) { return fixture ? "rr_tun_test" : "rr_tun_owner"; }

static esp_err_t load_keys(bool fixture, rr_keys_t *keys) {
    nvs_handle_t nvs;
    esp_err_t rc = nvs_open(key_space(fixture), NVS_READONLY, &nvs);
    if (rc != ESP_OK) return rc;
    size_t len = sizeof(*keys);
    rc = nvs_get_blob(nvs, "identity", keys, &len);
    nvs_close(nvs);
    if (rc == ESP_OK && (len != sizeof(*keys) || keys->version != 1))
        return ESP_ERR_INVALID_VERSION;
    return rc;
}

static bool store_keys(bool fixture, const rr_keys_t *keys) {
    nvs_handle_t nvs;
    if (nvs_open(key_space(fixture), NVS_READWRITE, &nvs) != ESP_OK) return false;
    esp_err_t rc = nvs_set_blob(nvs, "identity", keys, sizeof(*keys));
    if (rc == ESP_OK) rc = nvs_commit(nvs);
    nvs_close(nvs);
    return rc == ESP_OK;
}

bool rr_ml_forget(bool fixture) {
    nvs_handle_t nvs;
    esp_err_t rc = nvs_open(key_space(fixture), NVS_READWRITE, &nvs);
    if (rc != ESP_OK) return false;
    rc = nvs_erase_key(nvs, "identity");
    if (rc == ESP_OK) rc = nvs_commit(nvs);
    nvs_close(nvs);
    return rc == ESP_OK || rc == ESP_ERR_NVS_NOT_FOUND;
}

static bool matches_public(const uint8_t public_key[32], const char *expected) {
    uint8_t hash[32];
    static const char hex[] = "0123456789abcdef";
    if (!expected || strnlen(expected, 17) != 16 || mbedtls_sha256(public_key, 32, hash, 0) != 0)
        return false;
    for (size_t i = 0; i < 8; ++i) {
        if (expected[i * 2] != hex[hash[i] >> 4] ||
            expected[i * 2 + 1] != hex[hash[i] & 15]) return false;
    }
    return true;
}

static bool matches_node(const rr_keys_t *keys, const char *expected) {
    uint8_t public_key[32];
    x25519_base(public_key, keys->node, 1);
    return matches_public(public_key, expected);
}

bool rr_ml_owner_matches(const char *expected_node) {
    if (!expected_node || strnlen(expected_node, 17) != 16) return false;
    rr_keys_t owner = {0};
    bool ok = load_keys(false, &owner) == ESP_OK && matches_node(&owner, expected_node);
    mbedtls_platform_zeroize(&owner, sizeof(owner));
    return ok;
}

bool rr_ml_promote_fixture(const char *expected_node) {
    if (!expected_node || strnlen(expected_node, 17) != 16) return false;
    rr_keys_t src = {0}, dest = {0};
    bool ok = false;
    esp_err_t source = load_keys(true, &src);
    esp_err_t rc = load_keys(false, &dest);
    if (source == ESP_OK && matches_node(&src, expected_node)) {
        // Resume safely after an interruption between the two NVS commits.
        if ((rc == ESP_ERR_NVS_NOT_FOUND && store_keys(false, &src)) ||
            (rc == ESP_OK && memcmp(&src, &dest, sizeof(src)) == 0))
            ok = rr_ml_forget(true);
    } else if (source == ESP_ERR_NVS_NOT_FOUND && rc == ESP_OK) {
        ok = matches_node(&dest, expected_node);
    }
    mbedtls_platform_zeroize(&src, sizeof(src));
    mbedtls_platform_zeroize(&dest, sizeof(dest));
    return ok;
}

static void keypair(uint8_t secret[32], uint8_t pub[32], const uint8_t saved[32]) {
    if (saved) memcpy(secret, saved, 32);
    else esp_fill_random(secret, 32); // Called only with Wi-Fi running (hardware RNG).
    secret[0] &= 248;
    secret[31] = (secret[31] & 127) | 64;
    x25519_base(pub, secret, 1);
}

esp_err_t rr_ml_load_keys(microlink_t *ml) {
    rr_keys_t keys = {0};
    const bool owner_check = ml->config.rr_qualified_owner[0] != 0;
    if (owner_check && (!ml->config.rr_fixture || ml->config.rr_ephemeral ||
                        (ml->config.auth_key && ml->config.auth_key[0]))) return ESP_ERR_INVALID_STATE;
    esp_err_t rc = ml->config.rr_ephemeral ? ESP_ERR_NVS_NOT_FOUND :
                   load_keys(ml->config.rr_fixture && !owner_check, &keys);
    if (owner_check && rc == ESP_OK && !matches_node(&keys, ml->config.rr_qualified_owner))
        rc = ESP_ERR_INVALID_STATE;
    bool have = rc == ESP_OK;
    if (have || (!owner_check && rc == ESP_ERR_NVS_NOT_FOUND)) {
        keypair(ml->machine_private_key, ml->machine_public_key, have ? keys.machine : NULL);
        keypair(ml->wg_private_key, ml->wg_public_key, have ? keys.node : NULL);
        keypair(ml->disco_private_key, ml->disco_public_key, have ? keys.disco : NULL);
        ml->rr_keys_saved = have;
        rc = ESP_OK;
    }
    mbedtls_platform_zeroize(&keys, sizeof(keys));
    return rc;
}

bool rr_ml_register_accepted(const cJSON *reply, bool complete_ok) {
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(reply, "Error");
    return complete_ok && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "MachineAuthorized")) &&
           cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(reply, "NodeKeyExpired")) &&
           (!err || (cJSON_IsString(err) && err->valuestring[0] == 0));
}

// Tailscale encodes KeyExpiry as RFC 3339. Zero Go time means no expiry.
// Use UTC civil dates directly so the reader's display timezone is irrelevant.
static uint32_t expiry_time(const cJSON *value) {
    if (!value) return 0;
    if (!cJSON_IsString(value)) return 1;
    const char *s = value->valuestring;
    if (!strcmp(s, "0001-01-01T00:00:00Z")) return 0;
    int y, m, d, h, min, sec, n = 0;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &m, &d, &h, &min, &sec, &n) != 6 ||
        n != 19 || y < 1970 || m < 1 || m > 12 || d < 1 || h < 0 || h > 23 || min < 0 || min > 59 ||
        sec < 0 || sec > 59) return 1;
    s += n;
    if (*s == '.') {
        if (*++s < '0' || *s > '9') return 1;
        while (*s >= '0' && *s <= '9') ++s;
    }
    int offset = 0;
    if (strcmp(s, "Z")) {
        int oh, om, used = 0;
        if ((*s != '+' && *s != '-') || sscanf(s + 1, "%2d:%2d%n", &oh, &om, &used) != 2 ||
            used != 5 || s[6] || oh < 0 || oh > 23 || om < 0 || om > 59) return 1;
        offset = (oh * 60 + om) * 60 * (*s == '+' ? 1 : -1);
    }
    const bool leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
    static const uint16_t month_start[] = {0,31,59,90,120,151,181,212,243,273,304,334,365};
    if (d > month_start[m] - month_start[m - 1] + (m == 2 && leap)) return 1;
    int prev = y - 1;
    int64_t days = (y - 1970) * 365 + prev / 4 - prev / 100 + prev / 400 - 477 +
                   month_start[m - 1] + (m > 2 && leap) + d - 1;
    int64_t stamp = ((days * 24 + h) * 60 + min) * 60 + sec - offset;
    return stamp <= 0 ? 1 : stamp >= UINT32_MAX ? UINT32_MAX : (uint32_t)stamp;
}

void rr_ml_update_tag(microlink_t *ml, const cJSON *self) {
    if (!self) return; // incremental netmap without a replacement self Node
    const cJSON *tags = cJSON_GetObjectItemCaseSensitive(self, "Tags");
    const cJSON *tag = cJSON_GetArrayItem(tags, 0);
    bool scoped = cJSON_IsArray(tags) && cJSON_GetArraySize(tags) == 1 &&
                  cJSON_IsString(tag) && strcmp(tag->valuestring, "tag:ribbitreader") == 0;
    const cJSON *expired = cJSON_GetObjectItemCaseSensitive(self, "Expired");
    const cJSON *authorized = cJSON_GetObjectItemCaseSensitive(self, "MachineAuthorized");
    uint32_t expiry = (expired && !cJSON_IsFalse(expired)) || (authorized && !cJSON_IsTrue(authorized))
                      ? 1 : expiry_time(cJSON_GetObjectItemCaseSensitive(self, "KeyExpiry"));
    __atomic_store_n(&ml->rr_self_expiry, expiry, __ATOMIC_RELEASE);
    __atomic_store_n(&ml->rr_scoped, scoped, __ATOMIC_RELEASE);
}

static bool self_current(microlink_t *ml) {
    uint32_t expiry = __atomic_load_n(&ml->rr_self_expiry, __ATOMIC_ACQUIRE);
    return !expiry || (int64_t)time(NULL) < expiry;
}

bool rr_ml_policy_ready(microlink_t *ml) {
    ml_filter_stats_t stats;
    ml_filter_get_stats(&stats);
    return microlink_is_connected(ml) && self_current(ml) && __atomic_load_n(&ml->rr_scoped, __ATOMIC_ACQUIRE) &&
           stats.configured && microlink_get_vpn_ip(ml) != 0 &&
           __atomic_load_n(&ml->rr_peer_installed, __ATOMIC_ACQUIRE);
}

const char *rr_ml_wait_reason(microlink_t *ml) {
    if (!microlink_is_connected(ml)) {
        // Last attempted coordinator stage, preserved during its retry delay.
        switch (__atomic_load_n(&ml->rr_coord_stage, __ATOMIC_ACQUIRE)) {
        case 1: return "Tunnel endpoint discovery timed out.";
        case 2: return "Control server DNS timed out.";
        case 3: return "Control server TCP or TLS timed out.";
        case 4: return "Control server Noise handshake timed out.";
        case 5: return "Control server HTTP/2 setup timed out.";
        case 6: return "Reader registration timed out.";
        case 7: return "Reader network map timed out.";
        default: return "Reader control connection timed out.";
        }
    }
    if (!self_current(ml)) return "Reader login expired or was rejected. Connect again.";
    if (!__atomic_load_n(&ml->rr_scoped, __ATOMIC_ACQUIRE)) return "Reader tag approval is required.";
    ml_filter_stats_t stats;
    ml_filter_get_stats(&stats);
    if (!stats.configured) return "Reader packet filter has not arrived.";
    return "Catalog peer is absent from the reader network map.";
}

bool rr_ml_accept_keys(microlink_t *ml, uint8_t fingerprint[8]) {
    if (!rr_ml_policy_ready(ml) || (ml->config.rr_qualified_owner[0] && !ml->rr_keys_saved)) return false;
    uint8_t digest[32];
    if (mbedtls_sha256(ml->wg_public_key, 32, digest, 0) != 0) return false;
    if (!ml->rr_keys_saved && !ml->config.rr_ephemeral) {
        rr_keys_t keys = {.version = 1};
        memcpy(keys.machine, ml->machine_private_key, 32);
        memcpy(keys.node, ml->wg_private_key, 32);
        memcpy(keys.disco, ml->disco_private_key, 32);
        ml->rr_keys_saved = store_keys(ml->config.rr_fixture, &keys);
        mbedtls_platform_zeroize(&keys, sizeof(keys));
        if (!ml->rr_keys_saved) return false;
    }
    memcpy(fingerprint, digest, 8);
    ml->rr_was_authorized = true;
    return true;
}

bool rr_ml_prepare_expiry(microlink_t *ml, const char *node, unsigned mode) {
    if (!ml || !ml->config.rr_fixture || !ml->config.rr_ephemeral || ml->config.rr_qualified_owner[0] ||
        !ml->rr_was_authorized ||
        ml->rr_keys_saved || ml->started || ml_tasks_alive(ml) || !matches_public(ml->wg_public_key, node))
        return false;
    rr_ml_counts_t traffic;
    rr_ml_counts(&traffic);
    if ((!traffic.direct_tx && !traffic.derp_tx) || (!traffic.direct_rx && !traffic.derp_rx)) return false;
    if (mode == RR_ML_EXPIRY_REQUEST) {
        if (ml->rr_expiry_mode != 0) return false;
    } else if (mode != RR_ML_EXPIRY_CONFIRM || ml->rr_expiry_mode != RR_ML_EXPIRY_REQUEST ||
               rr_ml_expiry_status(ml) != 1) {
        return false;
    }
    // All four workers were joined, including the owner of the login URL.
    ml->config.auth_key = NULL;
    mbedtls_platform_zeroize(ml->auth_url, sizeof(ml->auth_url));
    ml->rr_scoped = ml->rr_peer_installed = false;
    ml->rr_expiry_mode = (uint8_t)mode;
    __atomic_store_n(&ml->rr_expiry_result, 0, __ATOMIC_RELEASE);
    return true;
}

int rr_ml_expiry_status(microlink_t *ml) {
    return __atomic_load_n(&ml->rr_expiry_result, __ATOMIC_ACQUIRE);
}

// The Go HTTP/2 encoder emits the static-table entry 8 for :status 200.
// Accept this leading pseudo-header after optional HPACK table size updates.
// Unrecognized encodings leave qualification incomplete.
bool rr_ml_headers_ok(const uint8_t *p, size_t n, uint8_t flags) {
    if (!p || !n) return false;
    if (flags & 8) {
        size_t padding = *p++;
        if (--n < padding) return false;
        n -= padding;
    }
    if (flags & 32) {
        if (n < 5) return false;
        p += 5; n -= 5;
    }
    while (n && (*p & 0xe0) == 0x20) {
        uint8_t size = *p++ & 31; --n;
        if (size == 31) {
            while (n && (*p & 0x80)) { ++p; --n; }
            if (!n) return false;
            ++p; --n;
        }
    }
    return n && *p == 0x88;
}

void rr_ml_expiry_response(microlink_t *ml, const cJSON *reply, bool complete_ok) {
    int result = -1;
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(reply, "Error");
    const cJSON *expired = cJSON_GetObjectItemCaseSensitive(reply, "NodeKeyExpired");
    const cJSON *authorized = cJSON_GetObjectItemCaseSensitive(reply, "MachineAuthorized");
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(reply, "AuthURL");
    if (complete_ok && cJSON_IsObject(reply) && (!err || (cJSON_IsString(err) && !err->valuestring[0])) &&
        cJSON_IsBool(expired) && cJSON_IsBool(authorized)) {
        if (ml->rr_expiry_mode == RR_ML_EXPIRY_REQUEST) result = 1;
        if (ml->rr_expiry_mode == RR_ML_EXPIRY_CONFIRM &&
            (cJSON_IsTrue(expired) || cJSON_IsFalse(authorized) || (cJSON_IsString(url) && url->valuestring[0])))
            result = 1;
    }
    __atomic_store_n(&ml->rr_expiry_result, result, __ATOMIC_RELEASE);
}

bool rr_ml_peer_up(microlink_t *ml) {
    return rr_ml_policy_ready(ml) && ml_wg_mgr_peer_is_up(ml, ml->config.priority_peer_ip);
}

void rr_ml_handshake(microlink_t *ml) {
    if (rr_ml_policy_ready(ml))
        ml_wg_mgr_post_request(ml, ML_PEER_REQ_HANDSHAKE, ml->config.priority_peer_ip);
}

// Data callbacks run on the DERP, WG and lwIP threads. The caller's adapter
// permits only one context and joins all of them before reusing counters.
static portMUX_TYPE count_lock = portMUX_INITIALIZER_UNLOCKED;
static rr_ml_counts_t counts;
static bool sampled_stack;
void rr_ml_reset_counts(void) {
    portENTER_CRITICAL(&count_lock);
    memset(&counts, 0, sizeof(counts));
    sampled_stack = false;
    portEXIT_CRITICAL(&count_lock);
}
void rr_ml_counts(rr_ml_counts_t *out) {
    portENTER_CRITICAL(&count_lock);
    *out = counts;
    portEXIT_CRITICAL(&count_lock);
}
void rr_ml_sent(bool relay, size_t bytes) {
    portENTER_CRITICAL(&count_lock);
    if (relay) counts.derp_tx += bytes;
    else counts.direct_tx += bytes;
    portEXIT_CRITICAL(&count_lock);
}
void rr_ml_received(bool relay, size_t bytes) {
    portENTER_CRITICAL(&count_lock);
    if (relay) counts.derp_rx += bytes;
    else counts.direct_rx += bytes;
    portEXIT_CRITICAL(&count_lock);
}
void rr_ml_handshake_sent(uint8_t type, size_t bytes) {
    if (!((type == 1 && bytes == 148) || (type == 2 && bytes == 92))) return;
    portENTER_CRITICAL(&count_lock);
    ++counts.handshake_tx;
    portEXIT_CRITICAL(&count_lock);
}
void rr_ml_handshake_received(void) {
    portENTER_CRITICAL(&count_lock);
    ++counts.handshake_rx;
    portEXIT_CRITICAL(&count_lock);
}
void rr_ml_relay_stage(microlink_t *ml, uint8_t stage) {
    __atomic_store_n(&ml->rr_derp_stage, stage, __ATOMIC_RELEASE);
    portENTER_CRITICAL(&count_lock);
    counts.relay_stage = stage;
    portEXIT_CRITICAL(&count_lock);
}
void rr_ml_socket_error(int error) {
    portENTER_CRITICAL(&count_lock);
    counts.socket_error = error;
    portEXIT_CRITICAL(&count_lock);
}
void rr_ml_stack_sample(void) {
    uint32_t bytes = uxTaskGetStackHighWaterMark(NULL); // IDF port counts bytes.
    portENTER_CRITICAL(&count_lock);
    if (!sampled_stack || bytes < counts.min_stack) counts.min_stack = bytes;
    sampled_stack = true;
    portEXIT_CRITICAL(&count_lock);
}
