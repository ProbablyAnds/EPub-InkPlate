// Host-side ESP hooks for the reader adapter and its real identity/stream code.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <openssl/crypto.h>
#include <openssl/sha.h>
#include <cjson/cJSON.h>

typedef int esp_err_t;
enum { ESP_OK, ESP_FAIL, ESP_ERR_NVS_NOT_FOUND, ESP_ERR_INVALID_VERSION, ESP_ERR_INVALID_STATE,
       NVS_READONLY, NVS_READWRITE };
#include "microlink.h"
#include "rr_microlink.h"
struct netif { char name[2]; uint8_t num; };
struct microlink_s {
    microlink_config_t config;
    microlink_state_t state;
    uint32_t vpn_ip;
    uint8_t rr_coord_stage;
    uint32_t rr_self_expiry;
    uint8_t rr_derp_stage;
    uint16_t rr_catalog_region;
    double rr_catalog_id;
    char rr_catalog_key[65];
    rr_ml_relay_t rr_relay;
    rr_ml_relay_t *rr_relay_map;
    size_t rr_region_count;
    bool rr_keys_saved, rr_scoped, rr_peer_installed, rr_was_authorized, started;
    uint8_t rr_expiry_mode;
    int rr_expiry_result;
    char auth_url[MICROLINK_AUTH_URL_MAX];
    uint8_t machine_private_key[32], machine_public_key[32], wg_private_key[32], wg_public_key[32];
    uint8_t disco_private_key[32], disco_public_key[32];
    void *wg_netif;
};
struct microlink_tcp_socket {
    microlink_t *ml;
    int fd;
    uint32_t peer_ip;
    uint16_t peer_port;
    bool connected;
};
typedef struct { bool configured; } ml_filter_stats_t;
typedef int nvs_handle_t;
typedef unsigned TickType_t;
#define ML_PEER_REQ_HANDSHAKE 1
#define pdMS_TO_TICKS(ms) (ms)
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) ((void)(p))
#define portEXIT_CRITICAL(p) ((void)(p))
#define taskENTER_CRITICAL(p) portENTER_CRITICAL(p)
#define taskEXIT_CRITICAL(p) portEXIT_CRITICAL(p)
#ifdef __cplusplus
class Clock {
public:
    static bool valid(time_t);
};
namespace ReaderPaths { extern bool fixtureProfile; }
extern "C" {
#endif
void vTaskDelay(unsigned ticks);
int64_t esp_timer_get_time(void);
unsigned uxTaskGetStackHighWaterMark(void *);
void esp_fill_random(void *out, size_t len);
void ml_filter_get_stats(ml_filter_stats_t *out);
struct netif *netif_get_by_index(uint8_t index);
bool ml_wg_mgr_peer_is_up(microlink_t *, uint32_t);
int ml_wg_mgr_post_request(microlink_t *, int, uint32_t);
uint32_t ml_tasks_alive(const microlink_t *ml);
esp_err_t nvs_open(const char *, int, nvs_handle_t *);
esp_err_t nvs_get_blob(nvs_handle_t, const char *, void *, size_t *);
esp_err_t nvs_set_blob(nvs_handle_t, const char *, const void *, size_t);
esp_err_t nvs_erase_key(nvs_handle_t, const char *);
esp_err_t nvs_commit(nvs_handle_t);
void nvs_close(nvs_handle_t);
static inline void mbedtls_platform_zeroize(void *s, size_t n) { OPENSSL_cleanse(s, n); }
static inline void *ml_psram_calloc(size_t n, size_t size) { return calloc(n, size); }
static inline void *ml_psram_malloc(size_t n) { return malloc(n); }
static inline int mbedtls_sha256(const uint8_t *s, size_t n, uint8_t out[32], int sha224) {
    return !sha224 && SHA256(s, n, out) ? 0 : -1;
}
#ifdef __cplusplus
}
#endif
