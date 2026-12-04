#pragma once
#include "models/opds.hpp"
#include "controllers/native_tunnel_policy.hpp"
#include <string_view>

namespace Catalog {
// Accept only a canonical overlay IPv4, separately provisioned from the TLS name.
inline bool overlayPeer(const std::string &ip) {
  return ip.find('\0') == ip.npos && NativeTunnel::peerAddress(ip.c_str()) != 0;
}

// OPDS resolves links against the provisioned HTTPS origin and normalizes :443.
// Only a full DNS hostname can be used as the TLS identity and HTTP Host.
inline std::string nativeHostname(const std::string &base, const std::string &requested) {
  const auto url = Opds::resolve(base, requested);
  if (url.empty())
    return {};
  const auto end = url.find('/', 8);
  const auto host = url.substr(8, end - 8);
  if (host.find('.') == host.npos || host.find_first_not_of("0123456789.") == host.npos)
    return {};
  size_t start = 0;
  while (start < host.size()) {
    auto dot = host.find('.', start);
    auto label = std::string_view(host).substr(start, dot - start);
    if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
        label.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != label.npos)
      return {};
    if (dot == host.npos)
      break;
    start = dot + 1;
  }
  return host;
}
} // namespace Catalog
