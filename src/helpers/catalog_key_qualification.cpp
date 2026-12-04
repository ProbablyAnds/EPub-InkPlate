#include "helpers/catalog_key_qualification.hpp"

#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS && RR_HAS_MICROLINK
#include "controllers/catalog_profile.hpp"
#include "controllers/native_catalog_target.hpp"
#include "controllers/native_catalog_tls.hpp"
#include "controllers/native_tunnel.hpp"
#include "reader_paths.hpp"
#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mbedtls/platform_util.h"
#include <chrono>
#include <cstring>
#include <ctime>
#include <memory>
#include <string_view>
#include <strings.h>

namespace {
void wipeJson(cJSON *node) {
  for (auto *n = node; n; n = n->next) {
    if (n->valuestring)
      mbedtls_platform_zeroize(n->valuestring, strlen(n->valuestring));
    if (n->child)
      wipeJson(n->child);
  }
}
void deleteJson(cJSON *node) {
  wipeJson(node);
  cJSON_Delete(node);
}
using Json = std::unique_ptr<cJSON, decltype(&deleteJson)>;
struct Wipe {
  std::string &value;
  ~Wipe() { mbedtls_platform_zeroize(value.data(), value.size()); }
};
using Client =
    std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>, decltype(&esp_http_client_cleanup)>;

struct Reply {
  std::string data;
  bool overflow = false;
  ~Reply() { mbedtls_platform_zeroize(data.data(), data.size()); }
  Json parse() const { return Json(cJSON_ParseWithLength(data.c_str(), data.size() + 1), deleteJson); }
};

esp_err_t collect(esp_http_client_event_t *e) {
  if (e->event_id == HTTP_EVENT_ON_DATA && e->user_data && e->data_len > 0) {
    auto &r = *static_cast<Reply *>(e->user_data);
    if (r.overflow || static_cast<size_t>(e->data_len) > 32768 - r.data.size())
      r.overflow = true;
    else
      r.data.append(static_cast<const char *>(e->data), e->data_len);
  }
  return ESP_OK;
}

class Service {
public:
  Service(std::string name, const char *ca) : hostname(std::move(name)), pem(ca) {
    esp_log_level_set("HTTP_CLIENT", ESP_LOG_NONE);
  }
  ~Service() {
    mbedtls_platform_zeroize(bearer.data(), bearer.size());
    esp_log_level_set("HTTP_CLIENT", previous);
  }
  std::string bearer;

  int call(esp_http_client_method_t method, const std::string &path, Reply *reply = nullptr,
           const std::string &body = {}) {
    auto state = NativeTunnel::snapshot();
    if (!state.active || !state.policyReady)
      return -1;
    Opds::Cancel cancel = [] { return false; };
    Catalog::NativeHttps tls(hostname, pem, cancel, esp_timer_get_time() + 35000000);
    esp_http_client_config_t cfg{};
    auto url = "https://" + hostname + path;
    Wipe clearUrl{url};
    cfg.url = url.c_str();
    cfg.method = method;
    cfg.timeout_ms = 12000;
    cfg.disable_auto_redirect = true;
    cfg.transport = tls.transport();
    cfg.event_handler = collect;
    cfg.user_data = reply;
    if (!cfg.transport)
      return -1;
    Client http(esp_http_client_init(&cfg), esp_http_client_cleanup);
    if (!http ||
        (!bearer.empty() && esp_http_client_set_header(http.get(), "Authorization", bearer.c_str()) != ESP_OK))
      return -1;
    if (!body.empty() && (esp_http_client_set_header(http.get(), "Content-Type", "application/json") != ESP_OK ||
                          esp_http_client_set_post_field(http.get(), body.data(), body.size()) != ESP_OK))
      return -1;
    // IDF perform() negotiates authentication on 401 and can replace the
    // verified server status with an unsupported-auth error. Only the
    // credential-only OPDS probe uses this one-response headers path.
    if (method == HTTP_METHOD_GET && !reply && bearer.empty() && body.empty()) {
      if (esp_http_client_open(http.get(), 0) != ESP_OK || esp_http_client_fetch_headers(http.get()) < 0)
        return -1;
      return esp_http_client_get_status_code(http.get());
    }
    if (esp_http_client_perform(http.get()) != ESP_OK || (reply && reply->overflow))
      return -1;
    return esp_http_client_get_status_code(http.get());
  }

private:
  const std::string hostname;
  const char *pem;
  const esp_log_level_t previous = esp_log_level_get("HTTP_CLIENT");
};

const char *field(const cJSON *object, const char *name) {
  return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
}
bool validKey(const std::string &key) {
  return key.size() >= 6 && key.size() <= 32 &&
         key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == key.npos;
}
bool readerLogin(Service &server, const std::string &key) {
  Reply reply;
  // Kavita supports API-key login for its restricted reader account.
  std::string login = R"({"username":"ribbitreader","password":"","apiKey":")" + key + "\"}";
  int code = server.call(HTTP_METHOD_POST, "/api/Account/login", &reply, login);
  mbedtls_platform_zeroize(login.data(), login.size());
  auto user = reply.parse();
  const char *name = field(user.get(), "username"), *token = field(user.get(), "token");
  if (code != 200 || !name || strcmp(name, "ribbitreader") || !token || strlen(token) > 8192 || !*token ||
      strspn(token, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") != strlen(token))
    return false;
  const auto *roles = cJSON_GetObjectItemCaseSensitive(user.get(), "roles");
  bool download = false, loginRole = false, pleb = false;
  if (!cJSON_IsArray(roles))
    return false;
  for (auto *role = roles->child; role; role = role->next) {
    const char *value = cJSON_GetStringValue(role);
    if (!value || (strcasecmp(value, "Login") && strcasecmp(value, "Pleb") && strcasecmp(value, "Download")))
      return false;
    if (!strcasecmp(value, "Download"))
      download = true;
    if (!strcasecmp(value, "Login"))
      loginRole = true;
    if (!strcasecmp(value, "Pleb"))
      pleb = true;
  }
  if (!download || !loginRole || !pleb)
    return false;
  server.bearer = std::string("Bearer ") + token;
  return true;
}
int64_t utcStamp(const char *text) {
  if (!text)
    return -1;
  const std::string_view s(text);
  if (s.size() < 19 || s.size() > 40 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':')
    return -1;
  auto number = [&](size_t at, unsigned n) {
    int value = 0;
    for (unsigned i = 0; i < n; ++i) {
      if (at + i >= s.size() || s[at + i] < '0' || s[at + i] > '9')
        return -1;
      value = value * 10 + s[at + i] - '0';
    }
    return value;
  };
  const int y = number(0, 4), m = number(5, 2), d = number(8, 2), h = number(11, 2), minute = number(14, 2),
            sec = number(17, 2);
  const auto date = std::chrono::year(y) / unsigned(m) / unsigned(d);
  if (y < 2024 || !date.ok() || h < 0 || h > 23 || minute < 0 || minute > 59 || sec < 0 || sec > 59)
    return -1;
  size_t i = 19;
  if (i < s.size() && s[i] == '.') {
    const size_t start = ++i;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9')
      ++i;
    if (i == start || i - start > 9)
      return -1;
  }
  int offset = 0;
  if (i < s.size() && s[i] != 'Z') {
    if ((s[i] != '+' && s[i] != '-') || s.size() - i != 6 || s[i + 3] != ':')
      return -1;
    const int zh = number(i + 1, 2), zm = number(i + 4, 2);
    if (zh < 0 || zh > 14 || zm < 0 || zm > 59)
      return -1;
    offset = (s[i] == '-' ? -1 : 1) * (3600 * zh + 60 * zm);
  } else if (i < s.size() && i + 1 != s.size())
    return -1;
  return int64_t(std::chrono::sys_days(date).time_since_epoch().count()) * 86400 + 3600 * h + 60 * minute + sec -
         offset;
}

constexpr int lifetimeSeconds = 900;
constexpr int clockTolerance = 120;
struct Record {
  int id = 0;
  std::string key;
  int64_t created = -1, expires = -1;
  ~Record() { mbedtls_platform_zeroize(key.data(), key.size()); }
};
int recordId(const cJSON *row) {
  const auto *id = cJSON_GetObjectItemCaseSensitive(row, "id");
  return cJSON_IsNumber(id) && id->valueint > 0 && id->valuedouble == id->valueint ? id->valueint : 0;
}
bool readRecord(const cJSON *row, const std::string &name, Record &record) {
  const char *n = field(row, "name"), *k = field(row, "key");
  const auto *provider = cJSON_GetObjectItemCaseSensitive(row, "provider");
  const bool user = cJSON_IsNumber(provider) ? provider->valuedouble == 0
                                             : cJSON_IsString(provider) && provider->valuestring &&
                                                   !strcmp(provider->valuestring, "User");
  if (!user || !n || name != n || !k || strlen(k) != 32 || !recordId(row))
    return false;
  record.key = k;
  if (!validKey(record.key))
    return false;
  record.id = recordId(row);
  record.created = utcStamp(field(row, "createdAtUtc"));
  record.expires = utcStamp(field(row, "expiresAtUtc"));
  return true;
}
enum class Match { Missing, Exact, Conflict, Unreadable };
Match lookup(Service &s, const std::string &name, const Record *expected = nullptr, bool compareDates = true) {
  Reply reply;
  if (s.call(HTTP_METHOD_GET, "/api/Account/auth-keys", &reply) != 200)
    return Match::Unreadable;
  auto rows = reply.parse();
  if (!cJSON_IsArray(rows.get()))
    return Match::Unreadable;
  bool found = false;
  for (const cJSON *row = rows->child; row; row = row->next) {
    const char *n = field(row, "name"), *k = field(row, "key");
    const int id = recordId(row);
    if (!n || !k || !id)
      return Match::Unreadable;
    if (strcasecmp(n, name.c_str()) && (!expected || (id != expected->id && expected->key != k)))
      continue;
    Record actual;
    if (found || !expected || !readRecord(row, name, actual) || id != expected->id ||
        actual.key != expected->key ||
        (compareDates && (actual.created != expected->created || actual.expires != expected->expires)))
      return Match::Conflict;
    found = true;
  }
  return found ? Match::Exact : Match::Missing;
}
int opdsStatus(Service &s, const std::string &key) {
  std::string session;
  s.bearer.swap(session);
  std::string path = "/api/opds/" + key;
  Wipe clearPath{path};
  const int code = s.call(HTTP_METHOD_GET, path);
  s.bearer.swap(session);
  return code;
}
bool near(int64_t value, int64_t expected) {
  return value >= expected - clockTolerance && value <= expected + clockTolerance;
}
} // namespace

namespace CatalogKeyQualification {
const char *check(const Catalog::Profile &profile, const char *run, ObserveStatus observe) {
  if (!ReaderPaths::fixtureProfile || !profile.native || !NativeTunnel::matchesPeer(profile.peer.c_str()) ||
      !run || strlen(run) != 24 || strspn(run, "0123456789abcdef") != 24)
    return "native.key.scope";
  const auto host = Catalog::nativeHostname(profile.url, "");
  constexpr char prefix[] = "/api/opds/";
  const auto at = profile.url.find('/', 8);
  if (host.empty() || at == profile.url.npos || profile.url.compare(at, sizeof(prefix) - 1, prefix))
    return "native.key.profile";
  std::string primary = profile.url.substr(at + sizeof(prefix) - 1);
  Wipe clearPrimary{primary};
  if (!validKey(primary))
    return "native.key.profile";
  Service service(host, profile.ca.c_str());
  if (!readerLogin(service, primary))
    return "native.key.login";
  const std::string name = std::string("rr-check-") + run;
  if (lookup(service, name) != Match::Missing)
    return "native.key.record";
  const time_t now = time(nullptr), deadline = now + lifetimeSeconds;
  struct tm utc{};
  char stamp[24]{};
  // Kavita's SQLite DateTime mapping stores wall-clock digits. An offset-free
  // UTC value makes the persisted and enforced expiry agree in its local TZ.
  if (!gmtime_r(&deadline, &utc) || !strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &utc))
    return "native.key.clock";
  const std::string request = "{\"keyLength\":32,\"name\":\"" + name + "\",\"expiresUtc\":\"" + stamp + "\"}";
  auto observed = [&](const char *step, int code) {
    if (observe)
      observe(step, code);
    return code;
  };
  Record initial, rotated;
  {
    Reply reply;
    if (observed("catalog-key-create",
                 service.call(HTTP_METHOD_POST, "/api/Account/create-auth-key", &reply, request)) != 200)
      return "native.key.create";
    auto row = reply.parse();
    if (!readRecord(row.get(), name, initial) || initial.key == primary)
      return "native.key.created-record";
  }
  const auto target = "?authKeyId=" + std::to_string(initial.id);
  auto cleanup = [&](const Record &current, const char *result) -> const char * {
    // A transport error on mutation can leave ambiguous state. Delete only
    // when the server confirms the same name, ID, provider and actual key.
    if (lookup(service, name, &current, false) != Match::Exact)
      return "native.key.cleanup";
    const int code =
        observed("catalog-key-delete", service.call(HTTP_METHOD_DELETE, "/api/Account/auth-key" + target));
    return (code == 200 || code == 204) && lookup(service, name, &current) == Match::Missing
               ? result
               : "native.key.cleanup";
  };
  if (!near(initial.created, now) || !near(initial.expires, deadline) ||
      !near(initial.expires - initial.created, lifetimeSeconds) || lookup(service, name, &initial) != Match::Exact)
    return cleanup(initial, "native.key.expiry");
  if (observed("catalog-key-before", opdsStatus(service, initial.key)) != 200)
    return cleanup(initial, "native.key.before");
  const time_t rotateStart = time(nullptr);
  {
    Reply reply;
    const int code =
        observed("catalog-key-rotate",
                 service.call(HTTP_METHOD_POST, "/api/Account/rotate-auth-key" + target, &reply, request));
    if (code != 200)
      return cleanup(initial, "native.key.rotate");
    auto row = reply.parse();
    if (!readRecord(row.get(), name, rotated) || initial.id != rotated.id || initial.key == rotated.key ||
        rotated.key == primary)
      return "native.key.rotated-record";
  }
  const int64_t duration = initial.expires - initial.created;
  if (rotated.created != initial.created || rotated.expires < rotateStart + duration - clockTolerance ||
      rotated.expires > time(nullptr) + duration + clockTolerance ||
      lookup(service, name, &rotated) != Match::Exact)
    return cleanup(rotated, "native.key.expiry");
  const int oldStatus = observed("catalog-key-after", opdsStatus(service, initial.key));
  const int primaryStatus = observed("catalog-key-primary", opdsStatus(service, primary));
  return cleanup(rotated, oldStatus == 401 && primaryStatus == 200 ? nullptr : "native.key.independence");
}
} // namespace CatalogKeyQualification

#else
namespace CatalogKeyQualification {
const char *check(const Catalog::Profile &, const char *, ObserveStatus) { return "native.key.unavailable"; }
} // namespace CatalogKeyQualification
#endif
