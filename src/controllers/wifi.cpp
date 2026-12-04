#define __WIFI__ 1
#include "controllers/wifi.hpp"

#if EPUB_INKPLATE_BUILD
#include <atomic>
#include "models/private_route.hpp"
#include "models/qualification_egress.hpp"
#include <mutex>
#include <algorithm>
#include "esp_random.h"
#include <cstring>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi_default.h"
#include "freertos/event_groups.h"
#include "mdns.h"
#include "nvs.h"
#include "reader_paths.hpp"
#include "controllers/settings_store.hpp"
#if INKPLATE_6PLUS
#include "controllers/native_tunnel.hpp"
#endif
#include "lwip/dns.h"
#include "lwip/netdb.h"
#include "lwip/inet.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "esp_netif_net_stack.h"
#include "lwip/tcpip.h"

namespace {
EventGroupHandle_t events;
esp_netif_t *interface;
bool driver, started, registeredWifi, registeredIp;
std::atomic<bool> stopping, leaseReady;
std::mutex apLock;
unsigned verifiedJoins = 0;
std::atomic<const char *> joinStage{"wifi_idle"};
unsigned retries; // Only accessed on the default event loop while registered.
constexpr unsigned CONNECTED = BIT0, FAILED = BIT1, SCANNED = BIT2;
std::atomic<bool> scanOnly;
std::string apName, apKey, joinedName;
struct Profile {
  char ssid[33], password[65];
};

Profile temporary{}, demoProfile{}, sessionProfile{};
#if INKPLATE_6PLUS
uint32_t fixtureNas{}; // host-order, selected before the native fixture joins
netif_output_fn fixtureOutput{};
netif_input_fn fixtureInput{};
uint32_t fixtureStation{}, fixtureMask{}, fixtureDns[DNS_MAX_SERVERS]{};

bool fixtureIpAllowed(pbuf *packet, unsigned offset, bool inbound) {
  uint8_t header[20]{}, ports[4]{};
  if (!packet || pbuf_copy_partial(packet, header, sizeof(header), offset) != sizeof(header) ||
      (header[0] >> 4) != 4 || (header[0] & 15) < 5) return false;
  uint32_t remote;
  memcpy(&remote, header + (inbound ? 12 : 16), sizeof(remote));
  remote = lwip_ntohl(remote);
  // Only the initial IPv4 fragment can authorize a DHCP/DNS port exception.
  uint16_t source = 0, dest = 0;
  if (!(header[6] & 0x1f) && !header[7] &&
      pbuf_copy_partial(packet, ports, sizeof(ports), offset + (header[0] & 15) * 4) == sizeof(ports)) {
    source = uint16_t(ports[0]) << 8 | ports[1];
    dest = uint16_t(ports[2]) << 8 | ports[3];
  }
  bool dns = remote && std::find(std::begin(fixtureDns), std::end(fixtureDns), remote) != std::end(fixtureDns);
  return QualificationEgress::allowed(remote, fixtureNas, fixtureStation, fixtureMask, dns, header[9],
                                      inbound ? source : dest, inbound, dest);
}
err_t wanFixtureOutput(netif *iface, pbuf *packet, const ip4_addr_t *next) {
  return next && fixtureOutput && fixtureIpAllowed(packet, 0, false) ? fixtureOutput(iface, packet, next) : ERR_RTE;
}
err_t wanFixtureInput(pbuf *packet, netif *iface) {
  uint8_t eth[14]{};
  if (!fixtureInput || !packet || pbuf_copy_partial(packet, eth, sizeof(eth), 0) != sizeof(eth)) return ERR_RTE;
  const uint16_t type = uint16_t(eth[12]) << 8 | eth[13];
  // ARP is required for the default gateway. Only matched IPv4 traffic may
  // carry UDP/TCP. This excludes a peer sending WireGuard from the bench LAN.
  if (type != 0x0806 && (type != 0x0800 || !fixtureIpAllowed(packet, sizeof(eth), true))) return ERR_RTE;
  return fixtureInput(packet, iface);
}
#if LWIP_IPV6
err_t wanFixtureNoIPv6(netif *, pbuf *, const ip6_addr_t *) { return ERR_RTE; }
#endif
#endif
bool demoActive = false;
bool readStation(nvs_handle_t handle, Profile &out, bool *claimed = nullptr) {
  size_t size = sizeof(out);
  const auto err = nvs_get_blob(handle, "station", &out, &size);
  nvs_close(handle);
  if (claimed)
    *claimed = err == ESP_OK && size == sizeof(out);
  return err == ESP_OK && size == sizeof(out) && !out.ssid[32] && !out.password[64] && out.ssid[0];
}
bool loadProfile(Profile &out, bool allowConfiguredStation = false, bool allowSession = true) {
#if INKPLATE_6PLUS
  if (allowSession && ReaderPaths::fixtureProfile && temporary.ssid[0]) {
    out = temporary;
    return true;
  }
#endif
  if (allowSession && demoActive && demoProfile.ssid[0]) {
    out = demoProfile;
    return true;
  }
  if (allowSession && sessionProfile.ssid[0]) {
    out = sessionProfile;
    return true;
  }
  nvs_handle_t handle;
  if (SettingsStore::open("rr_wifi_v1", NVS_READONLY, &handle) == ESP_OK) {
    uint8_t forgotten = 0;
    nvs_get_u8(handle, "forget", &forgotten);
    bool claimed = false;
    if (readStation(handle, out, &claimed))
      return true;
    if (claimed || forgotten)
      return false;
  }
#if INKPLATE_6PLUS
  if (ReaderPaths::fixtureProfile) {
    // The transfer suite can use the reader's configured station when the
    // host supplies none. Fixture setup screens never load owner credentials.
    if (!allowConfiguredStation)
      return false;
    if (nvs_open("rr_wifi_v1", NVS_READONLY, &handle) == ESP_OK && readStation(handle, out))
      return true;
  }
#endif
  HimemString ssid, password;
  config.get(Config::Ident::SSID, ssid);
  config.get(Config::Ident::PWD, password);
  if (ssid.empty() || ssid == "NONE" || ssid.size() > 32 || password.size() > 64)
    return false;
  memcpy(out.ssid, ssid.c_str(), ssid.size() + 1);
  memcpy(out.password, password.c_str(), password.size() + 1);
  return true;
}
} // namespace
bool WIFI::saveStation(const std::string &ssid, const std::string &password) {
  if (ssid.empty() || ssid.size() > 32 || password.size() < 8 || password.size() > 63)
    return false;
  Profile p{};
  memcpy(p.ssid, ssid.data(), ssid.size());
  memcpy(p.password, password.data(), password.size());
  nvs_handle_t h;
  if (SettingsStore::open("rr_wifi_v1", NVS_READWRITE, &h) != ESP_OK)
    return false;
  bool ok = nvs_set_blob(h, "station", &p, sizeof(p)) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  Profile check{};
  return ok && SettingsStore::open("rr_wifi_v1", NVS_READONLY, &h) == ESP_OK && readStation(h, check) &&
         !memcmp(&p, &check, sizeof(p));
}
#if INKPLATE_6PLUS
bool WIFI::configureNativeFixtureEgress(const char *nasAddress) {
  ip4_addr_t ip{};
  if (!ReaderPaths::fixtureProfile || running() || !nasAddress || !ip4addr_aton(nasAddress, &ip) ||
      !PrivateRoute::localAddress(lwip_ntohl(ip.addr))) return false;
  fixtureNas = lwip_ntohl(ip.addr);
  return true;
}

bool WIFI::verifyNativeFixtureEgress() const {
  if (!ReaderPaths::fixtureProfile || !fixtureNas || !interface || !connected()) return false;
  struct Probe { netif *iface; bool denied; } check{static_cast<netif *>(esp_netif_get_netif_impl(interface)), false};
  if (!check.iface) return false;
  // Submit an IPv4 header addressed to the NAS to the installed output path.
  // The test checks the interface's own ERR_RTE with a non-empty packet. Test
  // signals never go on the wire: this protocol has no transport payload.
  return tcpip_callback_wait([](void *ctx) {
    auto &p = *static_cast<Probe *>(ctx);
    if (p.iface->output != wanFixtureOutput || p.iface->input != wanFixtureInput || !fixtureOutput || !fixtureInput)
      return;
#if LWIP_IPV6
    if (p.iface->output_ip6 != wanFixtureNoIPv6) return;
#endif
    ip4_addr_t nas{lwip_htonl(fixtureNas)};
    uint8_t sample[34]{};
    sample[12] = 8; // Ethernet IPv4
    sample[14] = 0x45;
    sample[17] = 20;
    sample[23] = 253; // no UDP/TCP payload
    memcpy(sample + 26, &nas.addr, sizeof(nas.addr));
    memcpy(sample + 30, &nas.addr, sizeof(nas.addr));
    pbuf *tx = pbuf_alloc(PBUF_RAW, 20, PBUF_RAM);
    if (!tx) return;
    bool noTx = pbuf_take(tx, sample + 14, 20) == ERR_OK && p.iface->output(p.iface, tx, &nas) == ERR_RTE;
    pbuf_free(tx);
    if (!noTx) return;
    pbuf *rx = pbuf_alloc(PBUF_RAW, sizeof(sample), PBUF_RAM);
    if (!rx) return;
    err_t code = ERR_BUF;
    if (pbuf_take(rx, sample, sizeof(sample)) == ERR_OK) code = p.iface->input(rx, p.iface);
    // As in wlanif_input, ownership transfers to lwIP only on ERR_OK.
    if (code != ERR_OK) pbuf_free(rx);
    p.denied = code == ERR_RTE;
  }, &check) == ERR_OK && check.denied;
}
bool WIFI::fixtureStationMatches(const char *ssid, const char *password) {
  if (!ReaderPaths::fixtureProfile)
    return false;
  Profile p{};
  nvs_handle_t h;
  return SettingsStore::open("rr_wifi_v1", NVS_READONLY, &h) == ESP_OK && readStation(h, p) &&
         !strcmp(p.ssid, ssid) && !strcmp(p.password, password);
}
#endif
bool WIFI::setDemoStation(const std::string &ssid, const std::string &pwd) {
  if (ssid.size() > 32 || pwd.size() > 63)
    return false;
  demoProfile = {};
  memcpy(demoProfile.ssid, ssid.data(), ssid.size());
  memcpy(demoProfile.password, pwd.data(), pwd.size());
  return true;
}
void WIFI::useDemo(bool enable) { demoActive = enable; }
bool WIFI::setTestStation(const std::string &ssid, const std::string &pwd) {
#if INKPLATE_6PLUS
  if (!ReaderPaths::fixtureProfile || ssid.size() > 32 || pwd.size() > 63)
    return false;
  temporary = {};
  memcpy(temporary.ssid, ssid.data(), ssid.size());
  memcpy(temporary.password, pwd.data(), pwd.size());
  return true;
#else
  return false;
#endif
}
bool WIFI::joinSaved(const std::string &ssid, const std::function<bool()> &cancel) {
  Profile stored{};
  return loadProfile(stored, false, false) && ssid == stored.ssid && join(ssid, stored.password, false, cancel);
}
bool WIFI::forgetStation() {
  nvs_handle_t h;
  if (SettingsStore::open("rr_wifi_v1", NVS_READWRITE, &h) != ESP_OK)
    return false;
  // A same-sized empty station is an atomic tombstone. It also suppresses
  // fallback to any pre-migration SSID still present in legacy configuration.
  Profile empty{};
  bool ok = nvs_set_blob(h, "station", &empty, sizeof(empty)) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  if (ok)
    stop();
  return ok;
}
std::string WIFI::savedName() {
  Profile stored{};
  return loadProfile(stored, false, false) ? stored.ssid : "";
}
bool WIFI::join(const std::string &ssid, const std::string &password, bool remember,
                const std::function<bool()> &cancel) {
  if (ssid.empty() || ssid.size() > 32 || password.size() < 8 || password.size() > 63 ||
      ssid.find('\0') != ssid.npos || password.find('\0') != password.npos)
    return false;
  stop();
  memcpy(sessionProfile.ssid, ssid.data(), ssid.size());
  memcpy(sessionProfile.password, password.data(), password.size());
  if (!startSta(cancel))
    return false;
  if (!remember || saveStation(ssid, password))
    return true;
  joinStage = "wifi_save";
  stop();
  return false;
}
bool WIFI::hasStation() {
  Profile p{};
  return loadProfile(p);
}
void wifi_sta_event_handler(void *, esp_event_base_t base, int32_t id, void *data) {
  if (stopping.load() || !events)
    return;
  if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    wifi.setIpAddress(static_cast<ip_event_got_ip_t *>(data)->ip_info.ip);
    leaseReady = true;
    retries = 0;
    xEventGroupSetBits(events, CONNECTED);
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
    xEventGroupSetBits(events, SCANNED);
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    if (!scanOnly.load())
      esp_wifi_connect();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
    joinStage = "wifi_dhcp";
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    if (scanOnly.load())
      return;
    auto reason = static_cast<wifi_event_sta_disconnected_t *>(data)->reason;
    joinStage = (reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
                 reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT)
                    ? "wifi_auth"
                    : "wifi_associate";
    leaseReady = false;
    xEventGroupClearBits(events, CONNECTED);
    if (++retries <= 3)
      esp_wifi_connect();
    else
      xEventGroupSetBits(events, FAILED);
  }
}
bool WIFI::connected() const { return staRunning.load() && leaseReady.load(); }
const char *WIFI::lastJoinStage() const { return joinStage.load(); }
bool WIFI::fixtureLanOnly() const {
#if INKPLATE_6PLUS
  if (!ReaderPaths::fixtureProfile || !interface || !connected())
    return false;
  esp_netif_ip_info_t info{};
  if (esp_netif_get_ip_info(interface, &info) != ESP_OK || info.gw.addr != 0 || !info.netmask.addr ||
      !info.ip.addr)
    return false;
  for (int i = 0; i < DNS_MAX_SERVERS; ++i) {
    esp_netif_dns_info_t dns{};
    if (esp_netif_get_dns_info(interface, static_cast<esp_netif_dns_type_t>(i), &dns) != ESP_OK ||
        !ESP_IP_IS_ANY(dns.ip))
      return false;
  }
  return true;
#else
  return false;
#endif
}
unsigned WIFI::verifiedLanJoins() const { return verifiedJoins; }
bool WIFI::fixtureDestination(const std::string &url) const {
#if INKPLATE_6PLUS
  if (!ReaderPaths::fixtureProfile)
    return true;
  if (!fixtureLanOnly() || !url.starts_with("https://"))
    return false;
  const auto end = url.find_first_of(":/?", 8);
  auto host = url.substr(8, end == url.npos ? end : end - 8);
  ip4_addr_t addr{};
  esp_netif_ip_info_t info{};
  return ip4addr_aton(host.c_str(), &addr) == 1 && esp_netif_get_ip_info(interface, &info) == ESP_OK &&
         (addr.addr & info.netmask.addr) == (info.ip.addr & info.netmask.addr);
#else
  return true;
#endif
}
bool WIFI::begin(bool asStation, wifi_config_t &cfg, const std::function<bool()> &cancel) {
#if INKPLATE_6PLUS
  if (NativeTunnel::active()) {
    joinStage = "wifi_tunnel_busy";
    return false;
  }
#endif
  esp_log_level_set("wifi", ESP_LOG_WARN);
  stopping = false;
  retries = 0;
  joinStage = "wifi_netif";
  if (esp_netif_init() != ESP_OK)
    return false;
  joinStage = "wifi_loop";
  auto loop = esp_event_loop_create_default();
  if (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE)
    return false;
  joinStage = "wifi_iface";
  interface = asStation ? esp_netif_create_default_wifi_sta() : esp_netif_create_default_wifi_ap();
  if (!interface)
    return false;
  wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
  joinStage = "wifi_init";
  if (esp_wifi_init(&init) != ESP_OK)
    return false;
  driver = true;
  joinStage = "wifi_storage";
  if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK)
    return false;
  if (asStation) {
    joinStage = "wifi_events";
    events = xEventGroupCreate();
    if (!events ||
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_sta_event_handler, nullptr) != ESP_OK)
      return false;
    registeredWifi = true;
    if (esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_sta_event_handler, nullptr) != ESP_OK)
      return false;
    registeredIp = true;
  }
  joinStage = "wifi_start";
  if (esp_wifi_set_mode(asStation ? WIFI_MODE_STA : WIFI_MODE_AP) != ESP_OK ||
      esp_wifi_set_config(asStation ? WIFI_IF_STA : WIFI_IF_AP, &cfg) != ESP_OK || esp_wifi_start() != ESP_OK)
    return false;
  started = true;
  if (asStation && scanOnly.load())
    return true;
  if (asStation) {
    joinStage = "wifi_associate";
    const TickType_t beginTime = xTaskGetTickCount();
    while (!cancel || !cancel()) {
      auto bits = xEventGroupWaitBits(events, CONNECTED | FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(200));
      if (bits & CONNECTED)
        break;
      if ((bits & FAILED) || xTaskGetTickCount() - beginTime >= pdMS_TO_TICKS(20000))
        return false;
    }
    if (!(xEventGroupGetBits(events) & CONNECTED))
      return false;
    // Keep the station awake for bounded, user-initiated transfers. The
    // session shuts down at Library return, download completion or idle.
    if (esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK)
      return false;
    staRunning = true;
#if INKPLATE_6PLUS
    if (ReaderPaths::fixtureProfile && fixtureNas) {
      joinStage = "wifi_native_egress";
      auto *net = static_cast<netif *>(esp_netif_get_netif_impl(interface));
      if (!net || tcpip_callback_wait([](void *ctx) {
            auto *n = static_cast<netif *>(ctx);
            fixtureStation = lwip_ntohl(netif_ip4_addr(n)->addr);
            fixtureMask = lwip_ntohl(netif_ip4_netmask(n)->addr);
            for (unsigned i = 0; i < DNS_MAX_SERVERS; ++i) {
              const auto *dns = dns_getserver(i);
              fixtureDns[i] = dns && IP_IS_V4(dns) ? lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(dns))) : 0;
            }
            fixtureOutput = n->output;
            fixtureInput = n->input;
            n->output = wanFixtureOutput;
            n->input = wanFixtureInput;
#if LWIP_IPV6
            n->output_ip6 = wanFixtureNoIPv6;
#endif
          }, net) != ERR_OK || !verifyNativeFixtureEgress()) return false;
    } else if (ReaderPaths::fixtureProfile) {
      // DHCP stop sends RELEASE in this SDK. Retain the valid lease and clear
      // its off-link routing fields on the TCP/IP thread. Every test request
      // rechecks the effective gateway, DNS and numeric subnet.
      joinStage = "wifi_route";
      auto *net = static_cast<struct netif *>(esp_netif_get_netif_impl(interface));
      if (!net ||
          tcpip_callback_wait(
              [](void *ctx) {
                auto *n = static_cast<struct netif *>(ctx);
                netif_set_gw(n, IP4_ADDR_ANY4);
                for (int i = 0; i < DNS_MAX_SERVERS; ++i)
                  dns_setserver(i, nullptr);
              },
              net) != ERR_OK ||
          !fixtureLanOnly())
        return false;
      ++verifiedJoins;
    }
#endif
  } else {
    esp_netif_ip_info_t ip{};
    if (esp_netif_get_ip_info(interface, &ip) != ESP_OK)
      return false;
    ipAddress = ip.ip.addr;
    apRunning = true;
  }
  return true;
}
bool WIFI::startSta(const std::function<bool()> &cancel) {
  if (connected())
    return true;
  if (apRunning)
    return false;
  if (staRunning)
    stop();
  Profile p{};
  joinStage = "wifi_profile";
  if (!loadProfile(p, true))
    return false;
  wifi_config_t cfg{};
  memcpy(cfg.sta.ssid, p.ssid, strlen(p.ssid));
  memcpy(cfg.sta.password, p.password, strlen(p.password));
  cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
  cfg.sta.pmf_cfg.capable = true;
  if (!begin(true, cfg, cancel)) {
    stop();
    return false;
  }
  {
    std::lock_guard guard(apLock);
    joinedName = p.ssid;
  }
#if !INKPLATE_6PLUS
  HimemString dns;
  config.get(Config::Ident::DNS_NAME, dns);
  startMdnsService(dns);
#endif
  return true;
}
void WIFI::startMdnsService(const HimemString &hostname) {
  if (mdns_init() != ESP_OK)
    return;
  mdnsRunning = true;
  mdns_hostname_set(hostname.c_str());
  mdns_instance_name_set("Inkplate EPub Reader");
}
bool WIFI::scan(std::vector<Network> &out, const std::function<bool()> &cancel) {
  out.clear();
  if (apRunning)
    return false;
  const bool temporaryScan = !connected();
  if (temporaryScan) {
    stop();
    scanOnly = true;
    wifi_config_t empty{};
    if (!begin(true, empty, cancel)) {
      stop();
      return false;
    }
  }
  xEventGroupClearBits(events, SCANNED);
  wifi_scan_config_t cfg{};
  bool ok = esp_wifi_scan_start(&cfg, false) == ESP_OK;
  const auto start = xTaskGetTickCount();
  while (ok && !(xEventGroupWaitBits(events, SCANNED, pdFALSE, pdFALSE, pdMS_TO_TICKS(150)) & SCANNED)) {
    if ((cancel && cancel()) || xTaskGetTickCount() - start > pdMS_TO_TICKS(14000)) {
      esp_wifi_scan_stop();
      ok = false;
    }
  }
  uint16_t count = 20;
  std::vector<wifi_ap_record_t> records(count);
  if (ok)
    ok = esp_wifi_scan_get_ap_records(&count, records.data()) == ESP_OK;
  if (ok)
    for (unsigned i = 0; i < count; ++i) {
      const auto &r = records[i];
      if (r.authmode != WIFI_AUTH_WPA2_PSK && r.authmode != WIFI_AUTH_WPA_WPA2_PSK &&
          r.authmode != WIFI_AUTH_WPA2_WPA3_PSK)
        continue;
      std::string name(reinterpret_cast<const char *>(r.ssid),
                       strnlen(reinterpret_cast<const char *>(r.ssid), 32));
      if (std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; }))
        continue;
      if (!name.empty() &&
          std::none_of(out.begin(), out.end(), [&](const auto &item) { return item.name == name; }))
        out.push_back({name, r.rssi});
    }
  if (temporaryScan)
    stop();
  return ok;
}
bool WIFI::localPeer(uint32_t address) const {
  esp_netif_ip_info_t info{};
  return interface && esp_netif_get_ip_info(interface, &info) == ESP_OK && info.netmask.addr &&
         (address & info.netmask.addr) == (info.ip.addr & info.netmask.addr);
}
std::string WIFI::connectedName() const {
  std::lock_guard guard(apLock);
  return connected() ? joinedName : "";
}
std::string WIFI::gateway() const {
  esp_netif_ip_info_t info{};
  if (!interface || esp_netif_get_ip_info(interface, &info) != ESP_OK || !info.gw.addr)
    return {};
  char text[16];
  snprintf(text, sizeof(text), IPSTR, IP2STR(&info.gw));
  return text;
}
const char *WIFI::pinCatalog(const std::string &url, const std::string &assistedGateway,
                             std::string &numericUrl, std::string &hostHeader, std::string &tlsName,
                             bool &routed) const {
  if (!connected() || !url.starts_with("https://"))
    return "Connect to a trusted Wi-Fi network.";
  auto end = url.find_first_of("/?#", 8);
  hostHeader = url.substr(8, end == url.npos ? end : end - 8);
  auto colon = hostHeader.find(':');
  tlsName = hostHeader.substr(0, colon);
  if (tlsName.empty() || (colon != hostHeader.npos && hostHeader.find(':', colon + 1) != hostHeader.npos))
    return "This route requires an IPv4 address or hostname.";
  if (!assistedGateway.empty() && assistedGateway != gateway())
    return "Selected gateway is unavailable on this network.";
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *options = nullptr;
  if (getaddrinfo(tlsName.c_str(), nullptr, &hints, &options) != 0 || !options)
    return "DNS could not resolve the configured server.";
  bool ok = false;
  for (auto *p = options; p; p = p->ai_next) {
    auto &ip = reinterpret_cast<sockaddr_in *>(p->ai_addr)->sin_addr;
    auto v = ntohl(ip.s_addr);
    bool onLink = localPeer(ip.s_addr);
    if (!PrivateRoute::catalogDestination(v, onLink, !assistedGateway.empty()))
      continue;
    routed = !onLink;
    char numeric[16];
    if (!inet_ntop(AF_INET, &ip, numeric, sizeof(numeric)))
      continue;
    numericUrl = "https://" + std::string(numeric) +
                 (colon == hostHeader.npos ? "" : hostHeader.substr(colon)) +
                 (end == url.npos ? "/" : url.substr(end));
    ok = true;
    break;
  }
  freeaddrinfo(options);
  return ok ? nullptr : "Private service is outside the selected route.";
}
std::string WIFI::temporaryApName() const {
  std::lock_guard guard(apLock);
  return apName;
}
std::string WIFI::temporaryApPassword() const {
  std::lock_guard guard(apLock);
  return apKey;
}
bool WIFI::startAp() {
  if (apRunning)
    return true;
  if (staRunning)
    return false;
  // Enable the RF entropy source before generating a fresh protected AP key.
  stop();
  scanOnly = true;
  wifi_config_t seed{};
  if (!begin(true, seed)) {
    stop();
    return false;
  }
  uint8_t random[20];
  esp_fill_random(random, sizeof(random));
  stop();
  constexpr char letters[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  wifi_config_t cfg{};
  {
    std::lock_guard guard(apLock);
    for (unsigned i = 0; i < 16; ++i)
      apKey += letters[random[i] & 31];
    apName = "Reader-";
    for (unsigned i = 16; i < sizeof(random); ++i)
      apName += letters[random[i] & 31];
    memcpy(cfg.ap.ssid, apName.data(), apName.size());
    memcpy(cfg.ap.password, apKey.data(), apKey.size());
    cfg.ap.ssid_len = apName.size();
  }
  cfg.ap.channel = 11;
  cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
  cfg.ap.max_connection = 1;
  if (!begin(false, cfg)) {
    stop();
    return false;
  }
  return true;
}
void WIFI::stop() {
#if INKPLATE_6PLUS
  // Catalog/shutdown must quiesce the client before its Wi-Fi interface dies.
  if (NativeTunnel::active()) return;
#endif
  stopping = true;
  if (mdnsRunning) {
    mdns_free();
    mdnsRunning = false;
  }
  if (started) {
    esp_wifi_stop();
    started = false;
  }
  if (registeredIp) {
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_sta_event_handler);
    registeredIp = false;
  }
  if (registeredWifi) {
    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_sta_event_handler);
    registeredWifi = false;
  }
  if (driver) {
    esp_wifi_deinit();
    driver = false;
  }
  if (interface) {
    esp_netif_destroy_default_wifi(interface);
    interface = nullptr;
  }
  // esp_netif and other board services share the default event loop. Keep
  // that loop for the boot lifetime; only the radio/netif belong to this session.
  if (events) {
    vEventGroupDelete(events);
    events = nullptr;
  }
  leaseReady = false;
  ipAddress = 0;
  scanOnly = false;
  sessionProfile = {};
  {
    std::lock_guard guard(apLock);
    std::fill(apKey.begin(), apKey.end(), 0);
    apKey.clear();
    apName.clear();
    joinedName.clear();
  }
  staRunning = apRunning = false;
}
#endif
