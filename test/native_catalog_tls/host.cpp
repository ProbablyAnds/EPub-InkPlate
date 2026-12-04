#include "controllers/native_catalog_tls.hpp"
#include "controllers/native_tunnel.hpp"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <vector>
#include <unistd.h>

namespace {
int port = 0, fd = -1, dials = 0;
bool stall = false;
const std::string name = "catalog.fixture.test";
std::vector<std::string_view> samples;
void recordSample(const char *stage) { samples.emplace_back(stage); }

void check(bool result, const char *label) {
  if (!result) {
    std::cerr << "FAIL " << label << '\n';
    std::exit(1);
  }
  std::cout << "PASS " << label << '\n';
}
std::string load(const char *path) {
  std::ifstream f(path);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
}
namespace NativeTunnel {
const char *open(const Cancel &cancel, uint32_t) {
  if (cancel() || fd >= 0) return "Fixture unavailable.";
  ++dials;
  fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);
  if (fd >= 0 && ::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0)
    return nullptr;
  if (fd >= 0) ::close(fd);
  fd = -1;
  return "Fixture stream failed.";
}
int read(void *out, size_t n, uint32_t ms) {
  if (stall) {
    usleep(ms * 1000);
    return -2;
  }
  pollfd p{fd, POLLIN, 0};
  int ready = poll(&p, 1, ms);
  if (!ready) return -2;
  if (ready < 0) return -1;
  return recv(fd, out, std::min<size_t>(n, 83), 0);
}
int write(const void *data, size_t n, uint32_t ms) {
  pollfd p{fd, POLLOUT, 0};
  int ready = poll(&p, 1, ms);
  if (!ready) return -2;
  if (ready < 0) return -1;
  return send(fd, data, std::min<size_t>(n, 53), MSG_NOSIGNAL);
}
void close() {
  if (fd >= 0) ::close(fd);
  fd = -1;
}
} // namespace NativeTunnel

int main(int argc, char **argv) {
  if (argc != 4) return 2;
  signal(SIGPIPE, SIG_IGN);
  port = std::stoi(argv[1]);
  const auto ca = load(argv[2]);
  const auto other = load(argv[3]);
  const Opds::Cancel active = [] { return false; };
  auto deadline = [] { return esp_timer_get_time() + 3000000; };
  {
    Catalog::NativeHttps https(name, ca.c_str(), active, deadline());
    auto t = https.transport();
    check(t && t->connect(t, name.c_str(), 443, 2000) == 0, "trusted full hostname over fragmented overlay BIO");
    std::string request = "GET /fixture HTTP/1.1\r\nHost: " + name + "\r\nConnection: close\r\n\r\n";
    auto written = t->write(t, request.c_str(), request.size(), 1000);
    check(written == static_cast<int>(request.size()), "authenticated request sent over TLS");
    std::string response;
    char chunk[31];
    int n;
    while ((n = t->read(t, chunk, sizeof(chunk), 1000)) > 0) response.append(chunk, n);
    check(n == ERR_TCP_TRANSPORT_CONNECTION_CLOSED_BY_FIN &&
          response.ends_with("protected fixture"), "verified response received through overlay BIO");
    t->close(t);
  }
  {
    Catalog::NativeHttps https(name, ca.c_str(), active, deadline());
    auto t = https.transport();
    check(t->connect(t, name.c_str(), 443, 2000) == 0, "second TLS connection opens independently");
    const std::string request = "GET /abort HTTP/1.1\r\nHost: " + name + "\r\nConnection: close\r\n\r\n";
    if (t->write(t, request.c_str(), request.size(), 1000) <= 0) return 1;
    char chunk[64];
    int n;
    do { n = t->read(t, chunk, sizeof(chunk), 1000); } while (n > 0);
    check(n == ERR_TCP_TRANSPORT_CONNECTION_FAILED, "raw overlay EOF is not an authenticated TLS end");
  }
  for (const auto &hostname : {std::string("different.fixture.test"), name}) {
    bool wrongHost = hostname != name;
    samples.clear();
    Catalog::NativeHttps https(hostname, wrongHost ? ca.c_str() : other.c_str(), active, deadline(), recordSample);
    auto t = https.transport();
    check(t->connect(t, hostname.c_str(), 443, 2000) < 0 && https.failure() &&
          std::string_view(https.failure()).find("Certificate rejected") != std::string_view::npos,
          wrongHost ? "hostname mismatch rejected" : "untrusted issuer rejected");
    check(https.failureKind() && std::string_view(https.failureKind()) == "certificate" &&
          https.tlsError() == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED &&
          (https.certificateFlags() & (wrongHost ? MBEDTLS_X509_BADCERT_CN_MISMATCH : MBEDTLS_X509_BADCERT_NOT_TRUSTED)) &&
          samples == std::vector<std::string_view>{"tcp-ready", "tls-start", "tls-rejected"},
          "certificate rejection keeps numeric error, exact flags and ordered stage samples");
  }
  const int before = dials;
  {
    Catalog::NativeHttps https(name, ca.c_str(), active, deadline());
    auto t = https.transport();
    check(t->connect(t, "other.fixture.test", 443, 1000) < 0 &&
          t->connect(t, name.c_str(), 8443, 1000) < 0 && dials == before,
          "wrong HTTP destination refused before dial");
  }
  {
    const Opds::Cancel cancelled = [] { return true; };
    Catalog::NativeHttps https(name, ca.c_str(), cancelled, deadline());
    auto t = https.transport();
    check(t->connect(t, name.c_str(), 443, 1000) < 0 && dials == before, "cancel before dial");
  }
  stall = true;
  {
    const auto start = esp_timer_get_time();
    const Opds::Cancel cancelled = [&] { return esp_timer_get_time() - start >= 70000; };
    Catalog::NativeHttps https(name, ca.c_str(), cancelled, deadline());
    auto t = https.transport();
    check(t->connect(t, name.c_str(), 443, 2000) < 0 && https.failure() &&
          std::string_view(https.failure()) == "Download cancelled." && esp_timer_get_time() - start < 600000,
          "cancel during blocked TLS handshake");
  }
  {
    const auto start = esp_timer_get_time();
    Catalog::NativeHttps https(name, ca.c_str(), active, start + 100000);
    auto t = https.transport();
    check(t->connect(t, name.c_str(), 443, 2000) < 0 && esp_timer_get_time() - start < 600000,
          "absolute request deadline bounds stalled TLS handshake");
    check(https.failureKind() && std::string_view(https.failureKind()) == "tls_timeout" &&
          https.tlsError() == MBEDTLS_ERR_SSL_TIMEOUT && https.certificateFlags() == 0,
          "stalled handshake reports TLS timeout without certificate flags");
  }
  check(fd == -1, "all overlay streams closed");
}
