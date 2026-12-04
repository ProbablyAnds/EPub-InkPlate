#pragma once
#include <stddef.h>
#include "microlink.h"

#ifdef __cplusplus
extern "C" {
#endif
struct cJSON;
struct netif;
typedef struct {
    uint64_t direct_tx, direct_rx, derp_tx, derp_rx;
    uint32_t min_stack;
    uint32_t handshake_tx, handshake_rx;
    uint8_t relay_stage;
    int socket_error;
} rr_ml_counts_t;

// All state is for a single client. Shutdown joins every worker before reset.
void rr_ml_reset_counts(void);
void rr_ml_counts(rr_ml_counts_t *out);
void rr_ml_sent(bool relay, size_t bytes);
void rr_ml_received(bool relay, size_t bytes);
void rr_ml_handshake_sent(uint8_t message_type, size_t bytes);
void rr_ml_handshake_received(void);
void rr_ml_relay_stage(microlink_t *ml, uint8_t stage);
void rr_ml_socket_error(int error);
void rr_ml_stack_sample(void);
bool rr_ml_register_accepted(const struct cJSON *response, bool complete_ok);
void rr_ml_update_tag(microlink_t *ml, const struct cJSON *self);
typedef struct {
    uint16_t region, port;
    char host[96];
} rr_ml_relay_t;
// The coordinator owns the compact map. The relay worker takes a copy of
// the selected endpoint under a short lock before dialing or verifying TLS.
bool rr_ml_update_relays(microlink_t *ml, const struct cJSON *map);
bool rr_ml_relay_endpoint(microlink_t *ml, rr_ml_relay_t *out);
void rr_ml_free_relays(microlink_t *ml);
bool rr_ml_server_info(const uint8_t reader_key[32], const uint8_t server_key[32],
                       const uint8_t *frame, size_t len);
const char *rr_ml_peer_wait_reason(microlink_t *ml);
bool rr_ml_policy_ready(microlink_t *ml);
const char *rr_ml_wait_reason(microlink_t *ml);
bool rr_ml_peer_up(microlink_t *ml);
void rr_ml_handshake(microlink_t *ml);

esp_err_t rr_ml_load_keys(microlink_t *ml);
bool rr_ml_accept_keys(microlink_t *ml, uint8_t fingerprint[8]);
bool rr_ml_forget(bool fixture);
bool rr_ml_promote_fixture(const char *expected_node);
bool rr_ml_owner_matches(const char *expected_node);
enum { RR_ML_EXPIRY_REQUEST = 1, RR_ML_EXPIRY_CONFIRM = 2 };
bool rr_ml_prepare_expiry(microlink_t *ml, const char *node, unsigned mode);
int rr_ml_expiry_status(microlink_t *ml);
bool rr_ml_headers_ok(const uint8_t *block, size_t len, uint8_t flags);
void rr_ml_expiry_response(microlink_t *ml, const struct cJSON *reply, bool complete_ok);

// Nonblocking variants on the pinned client's WireGuard interface.
bool rr_ml_assign_netif_number(struct netif *wg); // tcpip_thread, before insertion
microlink_tcp_socket_t *rr_ml_open(microlink_t *ml, const char **reason);
int rr_ml_poll_open(microlink_tcp_socket_t *sock, uint32_t wait_ms);
int rr_ml_read(microlink_tcp_socket_t *sock, void *buf, size_t len, uint32_t wait_ms);
int rr_ml_write(microlink_tcp_socket_t *sock, const void *buf, size_t len, uint32_t wait_ms);
#ifdef __cplusplus
}
#endif
