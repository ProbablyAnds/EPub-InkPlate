#pragma once
// Host equivalents of the small IDF transport vtable, clock and hardware RNG.
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <sys/random.h>
struct esp_transport_item_t;
using esp_transport_handle_t = esp_transport_item_t *;
using Connect = int (*)(esp_transport_handle_t, const char *, int, int);
using Read = int (*)(esp_transport_handle_t, char *, int, int);
using Write = int (*)(esp_transport_handle_t, const char *, int, int);
using Close = int (*)(esp_transport_handle_t);
using Poll = int (*)(esp_transport_handle_t, int);
struct esp_transport_item_t {
  void *data{};
  Connect connect{};
  Read read{};
  Write write{};
  Close close{};
};
inline auto esp_transport_init() { return new esp_transport_item_t; }
inline void esp_transport_destroy(esp_transport_handle_t t) { delete t; }
inline void *esp_transport_get_context_data(esp_transport_handle_t t) { return t->data; }
inline void esp_transport_set_context_data(esp_transport_handle_t t, void *data) { t->data = data; }
inline void esp_transport_set_default_port(esp_transport_handle_t, int) {}
inline void esp_transport_set_func(esp_transport_handle_t t, Connect c, Read r, Write w, Close end, Poll, Poll, Close) {
  t->connect = c; t->read = r; t->write = w; t->close = end;
}
constexpr int ERR_TCP_TRANSPORT_CONNECTION_FAILED = -2;
constexpr int ERR_TCP_TRANSPORT_CONNECTION_CLOSED_BY_FIN = -1;
inline int64_t esp_timer_get_time() {
  using namespace std::chrono;
  return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}
inline void esp_fill_random(void *out, size_t size) {
  if (getrandom(out, size, 0) != static_cast<ssize_t>(size)) std::abort();
}
