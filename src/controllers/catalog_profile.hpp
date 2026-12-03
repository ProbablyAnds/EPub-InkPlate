#pragma once
#include <string>
namespace Catalog {
bool validCa(const std::string &pem);
struct Profile {
  std::string url, ca;
  std::string label = "Home catalog";
  std::string gateway, key;
};
Profile homeProfile();
bool clearFixtureSettings();
bool saveHome(const Profile &profile);
const char *receiveHomeProfile(Profile &draft);
} // namespace Catalog
