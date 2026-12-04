#pragma once
#include <string>
namespace Catalog {
bool validCa(const std::string &pem);
struct Profile {
  std::string url, ca;
  std::string label = "Home catalog";
  std::string gateway, key, peer;
  bool native = false;
};
Profile homeProfile();
Profile nativeProfile();
Profile selectedProfile();
bool saveNative(const Profile &profile);
bool selectNative(bool selected);
bool nativeQualified();
bool ownerQualifiedForPeer(const char *peerIpv4);
bool qualifyNativeImage();
bool clearFixtureSettings();
bool saveHome(const Profile &profile);
const char *receiveHomeProfile(Profile &draft, bool uartAlreadyOpen = false);
} // namespace Catalog
