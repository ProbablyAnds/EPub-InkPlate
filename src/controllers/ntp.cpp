#if DATE_TIME_RTC
#define __NTP__ 1
#include "controllers/ntp.hpp"
#if EPUB_INKPLATE_BUILD
#include "config.hpp"
#include "controllers/clock.hpp"
#include "controllers/wifi.hpp"
#include "esp_random.h"
#include "lwip/sockets.h"
#include <lwip/netdb.h>
#endif

bool NTP::getAndSetTime(const std::function<bool()> &cancel) {
#if EPUB_INKPLATE_BUILD
  const bool owned = !wifi.running();
  struct Close {
    bool radio;
    int fd = -1;
    ~Close() {
      if (fd >= 0)
        close(fd);
      if (radio)
        wifi.stop();
    }
  } session{owned};
  if (!wifi.connected() && (!owned || !wifi.startSta(cancel)))
    return false;
  HimemString host;
  config.get(Config::Ident::NTP_SERVER, host);
  if (host.empty() || (cancel && cancel()))
    return false;
  addrinfo hints{}, *answer = nullptr;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  if (getaddrinfo(host.c_str(), "123", &hints, &answer) || !answer)
    return false;
  session.fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  bool connected = session.fd >= 0 &&
                   !connect(session.fd, answer->ai_addr, answer->ai_addrlen);
  freeaddrinfo(answer);
  if (!connected || (cancel && cancel()))
    return false;
  timeval timeout{0, 250000};
  if (setsockopt(session.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                 sizeof(timeout)))
    return false;
  NTPPacket request{}, reply{};
  request.li_vn_mode = 0x23;
  request.txTm_s = esp_random();
  request.txTm_f = esp_random();
  if (send(session.fd, &request, sizeof(request), 0) != sizeof(request))
    return false;
  for (int i = 0; i < 20 && !(cancel && cancel()); ++i) {
    ssize_t received = recv(session.fd, &reply, sizeof(reply), 0);
    if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (received != sizeof(reply) || (reply.li_vn_mode & 7) != 4 ||
        (reply.li_vn_mode >> 6) == 3 || ((reply.li_vn_mode >> 3) & 7) < 3 ||
        reply.stratum == 0 || reply.stratum > 15 ||
        reply.origTm_s != request.txTm_s || reply.origTm_f != request.txTm_f)
      return false;
    int64_t unixTime = int64_t(ntohl(reply.txTm_s)) - 2208988800LL;
    if (unixTime < 0)
      unixTime += 1LL << 32;
    return !(cancel && cancel()) &&
           Clock::setDateTime(static_cast<time_t>(unixTime));
  }
#endif
  return false;
}
#endif
