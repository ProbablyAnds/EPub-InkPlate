// Included in ml_tcp.c so the reader can use the pinned client's opaque TCP
// socket, close routine and WireGuard session while bounding each I/O call.
#include "rr_microlink.h"
#include "lwip/netif.h"
#include <fcntl.h>
#include <errno.h>

// MicroLink initializes its WireGuard device on its own worker before
// linking it into lwIP. Preserve netif_add's unique numeric identity here.
// SO_BINDTODEVICE stores just this index on the TCP PCB, even though the
// application binds by name. lwIP reserves index zero for "unbound".
bool rr_ml_assign_netif_number(struct netif *wg) {
    if (!wg) return false;
    for (unsigned index = 1; index <= UINT8_MAX; ++index) {
        if (!netif_get_by_index((uint8_t)index)) {
            wg->num = (uint8_t)(index - 1);
            return true;
        }
    }
    return false;
}

microlink_tcp_socket_t *rr_ml_open(microlink_t *ml, const char **reason) {
    rr_ml_socket_error(0);
    *reason = "Reader tunnel authorization changed.";
    if (!rr_ml_peer_up(ml) || !ml->wg_netif) return NULL;
    const struct netif *wg = ml->wg_netif;
    struct ifreq iface = {0};
    *reason = "Cannot bind the catalog WireGuard interface.";
    if (wg->name[0] != 'w' || wg->name[1] != 'g') return NULL;
    snprintf(iface.ifr_name, sizeof(iface.ifr_name), "wg%u", (unsigned)wg->num);
    struct sockaddr_in src = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(ml->vpn_ip)};
    struct sockaddr_in dst = {
        .sin_family = AF_INET, .sin_port = htons(443),
        .sin_addr.s_addr = htonl(ml->config.priority_peer_ip)
    };
    *reason = "Cannot create the catalog TCP socket.";
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) { rr_ml_socket_error(errno); return NULL; }
    // Both bindings are required. IDF 5.5.4's SO_BINDTODEVICE pins the lwIP
    // TCP PCB to this interface, even if the station also routes 100.64/10.
    *reason = "Cannot bind the catalog WireGuard interface.";
    if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &iface, sizeof(iface)) != 0) goto failed;
    *reason = "Cannot bind the reader overlay address.";
    if (bind(fd, (struct sockaddr *)&src, sizeof(src)) != 0) goto failed;
    *reason = "Cannot configure the catalog TCP socket.";
    if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) goto failed;
    *reason = "Cannot connect to the catalog peer.";
    int rc = connect(fd, (struct sockaddr *)&dst, sizeof(dst));
    if (rc < 0 && errno != EINPROGRESS && errno != EWOULDBLOCK) goto failed;
    microlink_tcp_socket_t *sock = calloc(1, sizeof(*sock));
    if (!sock) {
        *reason = "Cannot create the catalog TCP socket.";
        errno = ENOMEM;
        goto failed;
    }
    sock->ml = ml;
    sock->fd = fd;
    sock->peer_ip = ml->config.priority_peer_ip;
    sock->peer_port = 443;
    sock->connected = rc == 0;
    *reason = NULL;
    return sock;
failed:
    rr_ml_socket_error(errno);
    close(fd);
    return NULL;
}

static int rr_ready(microlink_tcp_socket_t *sock, bool writing, uint32_t wait_ms) {
    if (!sock || !rr_ml_policy_ready(sock->ml)) { errno = EACCES; return -1; }
    struct timeval tv = {.tv_sec = wait_ms / 1000, .tv_usec = (wait_ms % 1000) * 1000};
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(sock->fd, &ready);
    int rc = select(sock->fd + 1, writing ? NULL : &ready, writing ? &ready : NULL, NULL, &tv);
    if (rc < 0) return errno == EINTR ? -2 : -1;
    return rc == 0 ? -2 : 1;
}

int rr_ml_poll_open(microlink_tcp_socket_t *sock, uint32_t wait_ms) {
    if (sock && sock->connected) return 1;
    int rc = rr_ready(sock, true, wait_ms);
    if (rc < 0 && rc != -2) rr_ml_socket_error(errno);
    if (rc <= 0) return rc;
    int error = 0;
    socklen_t len = sizeof(error);
    if (getsockopt(sock->fd, SOL_SOCKET, SO_ERROR, &error, &len) != 0) error = errno;
    if (error) { rr_ml_socket_error(error); return -1; }
    sock->connected = true;
    return 1;
}

static int rr_io_result(int rc) {
    if (rc >= 0) return rc;
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? -2 : -1;
}

int rr_ml_read(microlink_tcp_socket_t *sock, void *buf, size_t len, uint32_t wait_ms) {
    if (!buf || !len) return -1;
    int rc = rr_ready(sock, false, wait_ms);
    return rc <= 0 ? rc : rr_io_result(recv(sock->fd, buf, len, 0));
}

int rr_ml_write(microlink_tcp_socket_t *sock, const void *buf, size_t len, uint32_t wait_ms) {
    if (!buf || !len) return -1;
    int rc = rr_ready(sock, true, wait_ms);
    return rc <= 0 ? rc : rr_io_result(send(sock->fd, buf, len, 0));
}
