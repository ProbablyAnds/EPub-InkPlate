#include <algorithm>
#include <cassert>
#include <cctype>
#include <climits>
#include <chrono>
#include <string_view>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "cJSON.h"
#include "helpers/catalog_key_qualification.hpp"
constexpr int HTTP_METHOD_GET = 0, HTTP_METHOD_POST = 1, HTTP_METHOD_DELETE = 2;
void mbedtls_platform_zeroize(void *p, size_t n) {
  if (n)
    memset(p, 0, n);
}
namespace NativeTunnel {
bool live = true;
bool matchesPeer(const char *peer) { return live && !strcmp(peer, "100.64.0.1"); }
}
namespace ReaderPaths {
bool fixtureProfile = true;
}
namespace Catalog {
struct Profile {
  bool native = true;
  std::string peer = "100.64.0.1", url, ca;
};
std::string nativeHostname(const std::string &, const char *) { return "fixture.test"; }
}
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
struct Reply {
  std::string data;
  Json parse() const { return Json(cJSON_Parse(data.c_str()), cJSON_Delete); }
};
struct Wipe {
  std::string &text;
  ~Wipe() { mbedtls_platform_zeroize(text.data(), text.size()); }
};
struct Row {
  int id;
  std::string name, key, expiry;
  int provider = 0;
  std::string created;
};
const std::string primary(32, 'A'), other(32, 'B');
std::string role = "Download", loginName = "ribbitreader";
std::vector<Row> rows;
int serial = 10, rotationCalls = 0, deletionCalls = 0;
bool retainedRevoked = false;
bool badRotationRecord = false;
int returnedExpiryOffset = 0;
std::vector<std::pair<std::string, int>> stages;
void report(const char *s, int status) { stages.emplace_back(s, status); }
std::string json(const Row &r) {
  return "{\"id\":" + std::to_string(r.id) + ",\"name\":\"" + r.name + "\",\"key\":\"" + r.key +
         "\",\"expiresAtUtc\":\"" + r.expiry + "\",\"createdAtUtc\":\"" + r.created +
         "\",\"provider\":" + std::to_string(r.provider) + "}";
}
std::string stamp(time_t at) {
  char out[24]{};
  struct tm utc{};
  assert(gmtime_r(&at, &utc));
  assert(strftime(out, sizeof(out), "%Y-%m-%dT%H:%M:%S", &utc));
  return out;
}
time_t unixTime(const std::string &text) {
  struct tm utc{};
  const char *end = strptime(text.c_str(), "%Y-%m-%dT%H:%M:%S", &utc);
  assert(end && !*end);
  return timegm(&utc);
}
class Service {
public:
  std::string bearer;
  Service(const std::string &, const char *) {}
  int call(int method, const std::string &path, Reply *reply = nullptr, const std::string &body = {}) {
    if (path.starts_with("/api/opds/")) {
      assert(method == HTTP_METHOD_GET && bearer.empty());
      auto key = path.substr(strlen("/api/opds/"));
      if (retainedRevoked && key != primary)
        return 200;
      return std::any_of(rows.begin(), rows.end(), [&](const auto &r) { return r.key == key; }) ? 200 : 401;
    }
    if (path == "/api/Account/login") {
      assert(method == HTTP_METHOD_POST && reply && body.find(primary) != body.npos);
      reply->data = "{\"username\":\"" + loginName +
                    "\",\"token\":\"synthetic.token\",\"roles\":[\"Login\",\"Pleb\",\"" + role + "\"]}";
      return 200;
    }
    assert(bearer == "Bearer synthetic.token");
    if (path == "/api/Account/auth-keys") {
      assert(method == HTTP_METHOD_GET && reply);
      reply->data = "[";
      for (auto &r : rows) {
        if (reply->data.size() > 1)
          reply->data += ",";
        reply->data += json(r);
      }
      reply->data += "]";
      return 200;
    }
    if (path == "/api/Account/create-auth-key") {
      assert(method == HTTP_METHOD_POST && reply);
      Json j(cJSON_Parse(body.c_str()), cJSON_Delete);
      auto *n = cJSON_GetObjectItem(j.get(), "name"), *e = cJSON_GetObjectItem(j.get(), "expiresUtc");
      assert(n && e);
      const auto now = time(nullptr);
      assert(std::abs(unixTime(e->valuestring) - now - 900) <= 2);
      const int id = ++serial;
      rows.push_back({id, n->valuestring, std::string(32, char('C' + id - 11)), e->valuestring, 0, stamp(now)});
      Row response = rows.back();
      response.created += "Z";
      reply->data = json(response);
      return 200;
    }
    const int id = std::stoi(path.substr(path.find("authKeyId=") + 10));
    auto it = std::find_if(rows.begin(), rows.end(), [&](auto &r) { return r.id == id; });
    if (it == rows.end())
      return 400;
    assert(it->id > 2 && it->name.starts_with("rr-check-") && it->provider == 0);
    if (path.starts_with("/api/Account/rotate-auth-key")) {
      assert(method == HTTP_METHOD_POST && reply);
      ++rotationCalls;
      it->key = std::string(32, 'Z');
      // From AccountController.RotateAuthKey: SQLite reads the original two
      // wall-clock digits, and Kavita adds their difference to current UTC.
      const auto life = unixTime(it->expiry) - unixTime(it->created);
      const auto deadline = time(nullptr) + life;
      it->expiry = stamp(deadline);
      Row response = *it;
      response.expiry = stamp(deadline + returnedExpiryOffset) + "Z";
      if (badRotationRecord)
        response.id = 2;
      reply->data = json(response);
      return 200;
    }
    assert(method == HTTP_METHOD_DELETE && path.starts_with("/api/Account/auth-key?"));
    ++deletionCalls;
    rows.erase(it);
    return 200;
  }
};

namespace {
#include "qualification.inc"

int main() {
  rows = {{1, "RibbitReader", primary, ""}, {2, "Unrelated", other, ""}};
  const std::string nonce(24, 'a');
  Catalog::Profile profile;
  profile.url = "https://fixture.test/api/opds/" + primary;
  auto run = [&] { return CatalogKeyQualification::check(profile, nonce.c_str(), report); };
  ReaderPaths::fixtureProfile = false;
  assert(run() && stages.empty());
  ReaderPaths::fixtureProfile = true;
  role = "Admin";
  assert(run() && rows.size() == 2 && stages.empty());
  role = "Download";
  assert(!run());
  const decltype(stages) wanted = {{"catalog-key-create", 200},  {"catalog-key-before", 200},
                                   {"catalog-key-rotate", 200},  {"catalog-key-after", 401},
                                   {"catalog-key-primary", 200}, {"catalog-key-delete", 200}};
  assert(stages == wanted && deletionCalls == 1 && rotationCalls == 1 && rows.size() == 2);
  assert(rows[0].key == primary && rows[1].key == other);
  std::cout << "PASS restricted account creates one 15-minute key, proves 200/401/200 without a bearer, verifies "
               "exact removal\n";
  stages.clear();
  retainedRevoked = true;
  assert(std::string(run()) == "native.key.independence" && rows.size() == 2 && deletionCalls == 2);
  assert(stages[3].second == 200 && stages[4].second == 200 && stages[5].second == 200);
  retainedRevoked = false;
  std::cout << "PASS accepting the old key fails independence, still tests the primary and removes only the "
               "temporary key\n";
  stages.clear();
  returnedExpiryOffset = 3600;
  assert(std::string(run()) == "native.key.expiry" && rows.size() == 2 && deletionCalls == 3);
  returnedExpiryOffset = 0;
  stages.clear();
  badRotationRecord = true;
  assert(std::string(run()) == "native.key.rotated-record" && rows.size() == 3 && deletionCalls == 3);
  assert(rows[0].key == primary && rows[1].key == other);
  std::cout << "PASS unexpected expiry is rejected; different returned ID cannot authorize deletion\n";
}
