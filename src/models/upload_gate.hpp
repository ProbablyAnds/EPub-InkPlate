#pragma once
#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace UploadSession {
constexpr size_t FILE_LIMIT = 25 * 1024 * 1024;
constexpr uint32_t SESSION_SECONDS = 15 * 60;
// A hard upper bound on finishing a file already admitted at natural expiry.
constexpr uint32_t FILE_GRACE_SECONDS = 30;

// Times are monotonic seconds. All decisions share the same revocable session,
// including the worker which might still be receiving when the reader taps End.
class Gate {
  mutable std::mutex lock;
  std::string code, bearer;
  uint64_t deadline = 0, pausedUntil = 0;
  unsigned failures = 0;
  bool paired = false, receiving = false;
  static void clear(std::string &value) {
    std::fill(value.begin(), value.end(), '\0');
    value.clear();
  }
  static bool equal(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
      return false;
    unsigned diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
      diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
  }

public:
  void open(std::string challenge, std::string token, uint64_t now) {
    std::lock_guard guard(lock);
    code = std::move(challenge);
    bearer = std::move(token);
    deadline = now + SESSION_SECONDS;
    paired = receiving = false;
    failures = 0;
    pausedUntil = 0;
  }
  void revoke() {
    std::lock_guard guard(lock);
    deadline = 0;
    paired = receiving = false;
    clear(code);
    clear(bearer);
  }
  std::string displayCode() const {
    std::lock_guard guard(lock);
    return code;
  }
  bool authorized(uint64_t now, std::string_view token) const {
    std::lock_guard guard(lock);
    return deadline && now < deadline && paired && equal(token, bearer);
  }
  bool alive(uint64_t now) const {
    std::lock_guard guard(lock);
    return deadline && (now < deadline || (receiving && now < deadline + FILE_GRACE_SECONDS));
  }
  uint64_t remaining(uint64_t now) const {
    std::lock_guard guard(lock);
    return deadline > now ? deadline - now : 0;
  }
  bool hasClient() const {
    std::lock_guard guard(lock);
    return paired;
  }
  bool extend(uint64_t now) {
    std::lock_guard guard(lock);
    if (!deadline || now >= deadline)
      return false;
    deadline = now + SESSION_SECONDS;
    return true;
  }
  unsigned pair(uint64_t now, std::string_view supplied, std::string &token) {
    std::lock_guard guard(lock);
    if (!deadline || now >= deadline)
      return 410;
    if (paired)
      return 409;
    if (now < pausedUntil)
      return 429;
    if (!equal(supplied, code)) {
      if (++failures >= 5) {
        failures = 0;
        pausedUntil = now + 60;
        return 429;
      }
      return 403;
    }
    paired = true;
    token = bearer;
    clear(code);
    return 200;
  }
  bool admit(uint64_t now, std::string_view token) {
    std::lock_guard guard(lock);
    if (!deadline || now >= deadline || receiving || !paired || !equal(token, bearer))
      return false;
    receiving = true;
    return true;
  }
  void finish() {
    std::lock_guard guard(lock);
    receiving = false;
  }
};
} // namespace UploadSession
