#pragma once
#include "global.hpp"
#if DATE_TIME_RTC
#include <cstdio>
#include <ctime>
#include <sys/time.h>
#if EPUB_INKPLATE_BUILD
#include "inkplate_platform.hpp"
#include "timegm.hpp"
#endif

class Clock {
#if !EPUB_INKPLATE_BUILD
  static inline time_t offset = 0;
#endif
public:
  static bool valid(time_t value) {
    return value >= 1704067200LL && value < 4102444800LL;
  }
  static bool setDateTime(const time_t &value) {
    if (!valid(value))
      return false;
#if EPUB_INKPLATE_BUILD
    timeval tv{value, 0};
    if (settimeofday(&tv, nullptr))
      return false;
    if (rtc.is_present())
      rtc.set_date_time(&value);
#else
    offset = value - time(nullptr);
#endif
    return true;
  }

  // At boot, check the oscillator-stop flag and each BCD field before trusting
  // the RTC for TLS.
  static bool restore() {
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
    if (!rtc.is_present())
      return false;
    static WireDevice device(0x51);
    uint8_t regs[7]{};
    if (!device.is_initialized() || !device.cmd_read(0x04, regs, 7) ||
        (regs[0] & 0x80))
      return false;
    int fields[7]{};
    for (size_t i = 0; i < 7; ++i) {
      if ((regs[i] & 15) > 9 || (regs[i] >> 4) > 9)
        return false;
      fields[i] = (regs[i] >> 4) * 10 + (regs[i] & 15);
    }
    struct tm stamp{};
    stamp.tm_sec = fields[0];
    stamp.tm_min = fields[1];
    stamp.tm_hour = fields[2];
    stamp.tm_mday = fields[3];
    stamp.tm_mon = fields[5] - 1;
    stamp.tm_year = fields[6] + 100;
    const time_t value = timegm(&stamp);
    struct tm check{};
    if (!valid(value) || !gmtime_r(&value, &check) ||
        check.tm_mday != fields[3] || check.tm_mon + 1 != fields[5] ||
        check.tm_hour != fields[2] || check.tm_min != fields[1] ||
        check.tm_sec != fields[0])
      return false;
    timeval tv{value, 0};
    return settimeofday(&tv, nullptr) == 0;
#else
    return false;
#endif
  }
  static void getDateTime(time_t &value) {
    value = time(nullptr);
#if !EPUB_INKPLATE_BUILD
    value += offset;
#elif !INKPLATE_6PLUS
    if (rtc.is_present())
      rtc.get_date_time(&value);
#endif
  }
  static void localStatus(char *buf, size_t cap) {
    time_t value;
    getDateTime(value);
    struct tm local{};
    if (!valid(value) || !localtime_r(&value, &local) ||
        !strftime(buf, cap, "%H:%M", &local))
      snprintf(buf, cap, "--:--");
  }
  static bool parseLocal(const std::string &text, time_t &value) {
    int y, m, d, h, n;
    char extra;
    if (text.size() != 16 || sscanf(text.c_str(), "%4d-%2d-%2d %2d:%2d%c", &y,
                                    &m, &d, &h, &n, &extra) != 5)
      return false;
    struct tm local{};
    local.tm_year = y - 1900;
    local.tm_mon = m - 1;
    local.tm_mday = d;
    local.tm_hour = h;
    local.tm_min = n;
    time_t found = -1;
    for (int dst : {0, 1}) {
      auto attempt = local;
      attempt.tm_isdst = dst;
      time_t t = mktime(&attempt);
      char formatted[20]{};
      struct tm roundtrip{};
      if (!valid(t) || !localtime_r(&t, &roundtrip) ||
          !strftime(formatted, sizeof(formatted), "%Y-%m-%d %H:%M",
                    &roundtrip) ||
          text != formatted)
        continue;
      if (found != -1 && found != t)
        return false;
      found = t;
    }
    value = found;
    return value != -1;
  }
};
#endif
