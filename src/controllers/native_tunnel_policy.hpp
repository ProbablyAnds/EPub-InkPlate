#pragma once
#include <cstdint>
#include <cstring>

namespace NativeTunnel {
inline uint32_t peerAddress(const char *ip) {
  if (!ip) return 0;
  uint32_t value = 0;
  for (unsigned part = 0; part < 4; ++part) {
    const char *first = ip;
    unsigned octet = 0;
    while (*ip >= '0' && *ip <= '9') {
      if (ip - first == 3) return 0;
      octet = octet * 10 + static_cast<unsigned>(*ip++ - '0');
    }
    if (ip == first || octet > 255 || (*first == '0' && ip - first > 1)) return 0;
    value = (value << 8) | octet;
    if (part != 3 && *ip++ != '.') return 0;
  }
  return *ip == '\0' && value >> 22 == 0x191 && value != 0x64646464 ? value : 0;
}

inline bool trustedLogin(const char *url) {
  constexpr char prefix[] = "https://login.tailscale.com/a/";
  if (!url || std::strncmp(url, prefix, sizeof(prefix) - 1)) return false;
  const char *p = url + sizeof(prefix) - 1;
  if (!*p) return false;
  for (; *p; ++p) {
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
          (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')) return false;
  }
  return true;
}
} // namespace NativeTunnel
