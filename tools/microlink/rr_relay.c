// MicroLink has one relay socket. Reach the pinned peer at its advertised
// HomeDERP and advertise that same region for replies. Both the peer and
// the available TLS hostnames come from authenticated control netmaps.
#include "microlink_internal.h"
#include "rr_microlink.h"
#include "cJSON.h"
#include "nacl_box.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static portMUX_TYPE relay_lock = portMUX_INITIALIZER_UNLOCKED;

bool rr_ml_server_info(const uint8_t reader_key[32], const uint8_t server_key[32],
                       const uint8_t *frame, size_t len) {
    const size_t overhead = NACL_BOX_NONCEBYTES + NACL_BOX_MACBYTES;
    if (!reader_key || !server_key || !frame || len < overhead + 2 || len > 65536) return false;
    size_t plain_len = len - overhead;
    char *plain = ml_psram_malloc(plain_len + 1);
    if (!plain) return false;
    bool valid = false;
    if (nacl_box_open((uint8_t *)plain, frame + NACL_BOX_NONCEBYTES, len - NACL_BOX_NONCEBYTES,
                      frame, server_key, reader_key) == 0) {
        plain[plain_len] = 0;
        const char *end = NULL;
        cJSON *info = cJSON_ParseWithLengthOpts(plain, plain_len + 1, &end, true);
        valid = cJSON_IsObject(info) && end == plain + plain_len;
        cJSON_Delete(info);
    }
    free(plain);
    return valid;
}

static bool valid_hostname(const char *s) {
    if (!s || !s[0] || strnlen(s, sizeof(((rr_ml_relay_t *)0)->host)) >= sizeof(((rr_ml_relay_t *)0)->host))
        return false;
    bool dot = false, has_letter = false;
    size_t label = 0;
    char prev = 0;
    for (; *s; prev = *s++) {
        if (*s == '.') {
            if (!label || prev == '-') return false;
            label = 0; dot = true; continue;
        }
        bool alpha = (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z');
        if (!alpha && (*s < '0' || *s > '9') && (*s != '-' || !label)) return false;
        if (++label > 63) return false;
        has_letter |= alpha;
    }
    return dot && has_letter && label && prev != '-';
}

static bool usable_region(const cJSON *region, rr_ml_relay_t *out) {
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(region, "RegionID");
    if (!cJSON_IsNumber(id) || id->valueint < 1 || id->valueint > 65535 ||
        id->valuedouble != id->valueint || cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(region, "Avoid")))
        return false;
    const cJSON *nodes = cJSON_GetObjectItemCaseSensitive(region, "Nodes"), *node;
    cJSON_ArrayForEach(node, nodes) {
        const cJSON *host = cJSON_GetObjectItemCaseSensitive(node, "HostName");
        const cJSON *cert = cJSON_GetObjectItemCaseSensitive(node, "CertName");
        const cJSON *port = cJSON_GetObjectItemCaseSensitive(node, "DERPPort");
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(node, "STUNOnly")) ||
            !cJSON_IsString(host) || !valid_hostname(host->valuestring) ||
            (cert && (!cJSON_IsString(cert) || (cert->valuestring[0] && strcmp(cert->valuestring, host->valuestring)))) ||
            (port && (!cJSON_IsNumber(port) || port->valueint < 0 || port->valueint > 65535 ||
                      port->valuedouble != port->valueint))) continue;
        out->region = (uint16_t)id->valueint;
        out->port = port && port->valueint ? (uint16_t)port->valueint : 443;
        memcpy(out->host, host->valuestring, strlen(host->valuestring) + 1);
        return true;
    }
    return false;
}

static uint16_t advertised_region(const cJSON *item, const char *field) {
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(item, field);
    if (id) {
        if (cJSON_IsNumber(id) && id->valueint >= 1 && id->valueint <= UINT16_MAX &&
            id->valueint == id->valuedouble) return (uint16_t)id->valueint;
        return 0;
    }
    const cJSON *legacy = cJSON_GetObjectItemCaseSensitive(item, "DERP");
    static const char prefix[] = "127.3.3.40:";
    if (!cJSON_IsString(legacy) || strncmp(legacy->valuestring, prefix, sizeof(prefix) - 1)) return 0;
    const char *p = legacy->valuestring + sizeof(prefix) - 1;
    uint32_t value = 0;
    while (*p >= '0' && *p <= '9') {
        value = value * 10 + (unsigned)(*p++ - '0');
        if (value > UINT16_MAX) return 0;
    }
    return *p ? 0 : (uint16_t)value;
}

static void clear_peer(microlink_t *ml) {
    ml->rr_catalog_region = 0;
    ml->rr_catalog_id = 0;
    ml->rr_catalog_key[0] = 0;
}

static void save_peer_key(microlink_t *ml, const cJSON *item) {
    const cJSON *key = cJSON_GetObjectItemCaseSensitive(item, "Key");
    if (!cJSON_IsString(key)) return;
    const char *s = key->valuestring;
    if (!strncmp(s, "nodekey:", 8)) s += 8;
    if (strlen(s) == 64) memcpy(ml->rr_catalog_key, s, 65);
}

static void update_catalog_region(microlink_t *ml, const cJSON *map) {
    const cJSON *peers = cJSON_GetObjectItemCaseSensitive(map, "Peers");
    if (!peers) peers = cJSON_GetObjectItemCaseSensitive(map, "peers");
    if (peers) clear_peer(ml);
    else peers = cJSON_GetObjectItemCaseSensitive(map, "PeersChanged");
    if (cJSON_IsArray(peers)) {
        char cidr[20];
        uint32_t ip = ml->config.priority_peer_ip;
        snprintf(cidr, sizeof(cidr), "%u.%u.%u.%u/32", (unsigned)(ip >> 24),
                 (unsigned)((ip >> 16) & 255), (unsigned)((ip >> 8) & 255), (unsigned)(ip & 255));
        const cJSON *peer;
        cJSON_ArrayForEach(peer, peers) {
            const cJSON *id = cJSON_GetObjectItemCaseSensitive(peer, "ID");
            const cJSON *addresses = cJSON_GetObjectItemCaseSensitive(peer, "Addresses"), *address;
            bool matched = false;
            cJSON_ArrayForEach(address, addresses) {
                if (cJSON_IsString(address) && !strcmp(address->valuestring, cidr)) { matched = true; break; }
            }
            if (matched) {
                ml->rr_catalog_id = cJSON_IsNumber(id) ? id->valuedouble : 0;
                ml->rr_catalog_region = advertised_region(peer, "HomeDERP");
                save_peer_key(ml, peer);
            } else if (ml->rr_catalog_id && cJSON_IsNumber(id) && id->valuedouble == ml->rr_catalog_id) {
                clear_peer(ml);
            }
        }
    }
    const cJSON *removed = cJSON_GetObjectItemCaseSensitive(map, "PeersRemoved"), *item;
    cJSON_ArrayForEach(item, removed) {
        if (ml->rr_catalog_id && cJSON_IsNumber(item) && item->valuedouble == ml->rr_catalog_id) clear_peer(ml);
        if (cJSON_IsString(item) && ml->rr_catalog_key[0]) {
            const char *s = item->valuestring;
            if (!strncmp(s, "nodekey:", 8)) s += 8;
            if (!strcmp(s, ml->rr_catalog_key)) clear_peer(ml);
        }
    }
    const cJSON *patches = cJSON_GetObjectItemCaseSensitive(map, "PeersChangedPatch"), *patch;
    cJSON_ArrayForEach(patch, patches) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(patch, "NodeID");
        if (!ml->rr_catalog_id || !cJSON_IsNumber(id) || id->valuedouble != ml->rr_catalog_id) continue;
        if (cJSON_GetObjectItemCaseSensitive(patch, "DERPRegion") || cJSON_GetObjectItemCaseSensitive(patch, "DERP"))
            ml->rr_catalog_region = advertised_region(patch, "DERPRegion");
        save_peer_key(ml, patch);
    }
}

bool rr_ml_update_relays(microlink_t *ml, const cJSON *map) {
    update_catalog_region(ml, map);
    const cJSON *derp = cJSON_GetObjectItemCaseSensitive(map, "DERPMap");
    const cJSON *regions = cJSON_GetObjectItemCaseSensitive(derp, "Regions");
    if (derp) {
        // Keep one verified name per region for later PeersChangedPatch
        // moves. Inspect the whole authenticated map, including entries
        // beyond the upstream STUN table's 32 regions and four nodes.
        int n = cJSON_GetArraySize(regions);
        rr_ml_relay_t *next = NULL;
        if (cJSON_IsObject(regions) && n > 0 && n <= 256) next = ml_psram_calloc(n, sizeof(*next));
        size_t used = 0;
        if (next) {
            const cJSON *region;
            cJSON_ArrayForEach(region, regions) {
                if (usable_region(region, &next[used])) ++used;
            }
        }
        free(ml->rr_relay_map);
        ml->rr_relay_map = next;
        ml->rr_region_count = used;
    }
    const rr_ml_relay_t *entries = ml->rr_relay_map;
    rr_ml_relay_t selected = {0};
    for (size_t i = 0; i < ml->rr_region_count; ++i) {
        if (entries[i].region == ml->rr_catalog_region) {
            selected = entries[i];
            break;
        }
    }
    portENTER_CRITICAL(&relay_lock);
    bool changed = memcmp(&selected, &ml->rr_relay, sizeof(selected)) != 0;
    ml->rr_relay = selected;
    portEXIT_CRITICAL(&relay_lock);
    return changed;
}

bool rr_ml_relay_endpoint(microlink_t *ml, rr_ml_relay_t *out) {
    portENTER_CRITICAL(&relay_lock);
    *out = ml->rr_relay;
    portEXIT_CRITICAL(&relay_lock);
    return out->region != 0;
}

void rr_ml_free_relays(microlink_t *ml) {
    free(ml->rr_relay_map);
    ml->rr_relay_map = NULL;
    ml->rr_region_count = 0;
}

const char *rr_ml_peer_wait_reason(microlink_t *ml) {
    rr_ml_relay_t relay;
    if (!rr_ml_relay_endpoint(ml, &relay)) return "Catalog relay is missing from the authenticated network map.";
    switch (__atomic_load_n(&ml->rr_derp_stage, __ATOMIC_ACQUIRE)) {
    case 1: return "Catalog relay DNS or TCP connection timed out.";
    case 2: return "Catalog relay TLS verification or handshake failed.";
    case 3: return "Catalog relay registration did not finish.";
    default: return "Catalog peer WireGuard handshake timed out.";
    }
}
