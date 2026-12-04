#pragma once

#include "global.hpp"

#if EPUB_INKPLATE_BUILD

#include "config.hpp"

#include "esp_wifi.h"
#include <functional>
#include <atomic>
#include <vector>

class WIFI {
protected:
  static constexpr char const *TAG = "WiFi";

  friend void wifi_sta_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id,
                                     void *event_data);

  friend void wifi_ap_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
  std::atomic<uint32_t> ipAddress{};
  std::atomic<bool> staRunning{}, apRunning{};
  bool mdnsRunning{false};

  bool begin(bool asStation, wifi_config_t &cfg, const std::function<bool()> &cancel = {});
  auto startMdnsService(const HimemString &hostname) -> void;
  inline auto setIpAddress(esp_ip4_addr_t addr) -> void { ipAddress.store(addr.addr); }

public:
  WIFI() = default;
  ~WIFI() = default;

  bool setDemoStation(const std::string &ssid, const std::string &pwd);
  void useDemo(bool enable);
  bool setTestStation(const std::string &ssid, const std::string &pwd);
  const char *lastJoinStage() const;
  bool connected() const;
  bool running() const { return staRunning || apRunning; }
  bool apActive() const { return apRunning.load(); }
  bool fixtureLanOnly() const;
  unsigned verifiedLanJoins() const;
  bool fixtureDestination(const std::string &url) const;
  bool hasStation();
  struct Network {
    std::string name;
    int signal;
  };
  bool scan(std::vector<Network> &out, const std::function<bool()> &cancel);
  bool join(const std::string &ssid, const std::string &password, bool remember,
            const std::function<bool()> &cancel = {});
  bool joinSaved(const std::string &ssid, const std::function<bool()> &cancel);
  bool forgetStation();
  std::string savedName();
  bool localPeer(uint32_t address) const;
  std::string gateway() const;
  std::string connectedName() const;
  const char *pinCatalog(const std::string &url, const std::string &assistedGateway, std::string &numericUrl,
                         std::string &hostHeader, std::string &tlsName, bool &routed) const;
  std::string temporaryApName() const;
  std::string temporaryApPassword() const;
#if INKPLATE_6PLUS
  bool fixtureStationMatches(const char *ssid, const char *password);
  bool configureNativeFixtureEgress(const char *nasAddress);
  bool verifyNativeFixtureEgress() const;
#endif
  bool saveStation(const std::string &ssid, const std::string &password);
  auto startSta(const std::function<bool()> &cancel = {}) -> bool;
  auto startAp() -> bool;
  auto stop() -> void;

  inline esp_ip4_addr_t getIpAddress() { return {ipAddress.load()}; }
};

#if __WIFI__
WIFI wifi;
#else
extern WIFI wifi;
#endif

#endif
