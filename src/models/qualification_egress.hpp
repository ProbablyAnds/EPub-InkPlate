#pragma once
#include <cstdint>

namespace QualificationEgress {
// Host-order IPv4. Native qualification keeps ordinary LAN traffic off the Wi-Fi
// interface, even when the bench and the catalog are on the same physical LAN.
constexpr bool publicDestination(uint32_t ip) {
  return (ip >> 24) != 0 && (ip >> 24) != 10 && (ip >> 22) != 0x191 &&
         (ip >> 24) != 127 && (ip >> 16) != 0xa9fe && (ip >> 20) != 0xac1 &&
         (ip >> 16) != 0xc0a8 && (ip >> 8) != 0xc00000 && (ip >> 8) != 0xc00002 &&
         (ip >> 15) != 0x18c24 && (ip >> 8) != 0xc63364 && (ip >> 8) != 0xcb0071 &&
         (ip >> 28) < 14;
}
constexpr bool allowed(uint32_t ip, uint32_t nas, uint32_t station, uint32_t mask,
                       bool leaseDns, uint8_t protocol, uint16_t port, bool inbound = false,
                       uint16_t destinationPort = 0) {
  if (!nas || ip == nas) return false;
  if (protocol == 17 && port == 67 &&
      (inbound ? destinationPort == 68 : ip == UINT32_MAX)) return true;
  bool privateDns = ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8;
  if (leaseDns && privateDns && (protocol == 6 || protocol == 17) && port == 53) return true;
  return publicDestination(ip) && mask && (ip & mask) != (station & mask);
}
} // namespace QualificationEgress
