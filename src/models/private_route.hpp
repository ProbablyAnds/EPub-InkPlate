#pragma once
#include <cstdint>

namespace PrivateRoute {
// Addresses are host-order IPv4. Assisted traffic also requires the explicit
// configured gateway to match DHCP on the current interface before admission.
constexpr bool localAddress(uint32_t ip) {
  return ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8 || ip >> 16 == 0xa9fe;
}
constexpr bool catalogDestination(uint32_t ip, bool sameSubnet, bool assisted) {
  return (localAddress(ip) && (sameSubnet || assisted)) || (assisted && ip >> 22 == 0x191);
}
} // namespace PrivateRoute
