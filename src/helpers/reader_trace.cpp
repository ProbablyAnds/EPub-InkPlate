#include "global.hpp"
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
#include "reader_trace.hpp"
#include "reader_paths.hpp"
#include "screen.hpp"
#include "esp_attr.h"
#include "esp_rom_crc.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include <cstdio>
#include <cstring>

namespace ReaderTrace {
namespace {
// Only the foreground application task writes these breadcrumbs. RTC memory
// keeps the preceding operations available after an ESP software or panic reset.
struct Crumb { uint32_t ms; int32_t point, value, detail; };
constexpr unsigned capacity = 12;
constexpr uint32_t signature = 0x52525232;
RTC_NOINIT_ATTR struct Journal {
  uint32_t magic, next;
  Crumb entries[capacity];
} journal;
}

void boot() {
  const auto reset = esp_reset_reason();
  if (reset != ESP_RST_POWERON && journal.magic == signature) {
    const unsigned count = journal.next < capacity ? journal.next : capacity;
    for (unsigned i = 0; i < count; ++i) {
      const auto &c = journal.entries[(journal.next - count + i) % capacity];
      std::printf("RRTRACE prior %lu,%ld,%ld,%ld\n", (unsigned long)c.ms,
                  (long)c.point, (long)c.value, (long)c.detail);
    }
  }
  journal.magic = signature;
  journal.next = 0;
  mark(Point::Boot, reset, esp_sleep_get_wakeup_cause());
}

void mark(Point point, int value, int detail) {
  const auto ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
  journal.entries[journal.next % capacity] = {ms, int(point), value, detail};
  ++journal.next;
  std::printf("RRTRACE app %lu,%d,%d,%d\n", (unsigned long)ms, int(point), value, detail);
}

void captureFixtureScreen(const char *label, const uint8_t *snapshot) {
  if (!ReaderPaths::fixtureProfile || !label) return;
  bool allowed = false;
  for (const char *name : {"book", "book-menu", "shelf", "find", "results", "busy-wait", "download-source", "download-restored"})
    if (std::strcmp(label, name) == 0) allowed = true;
  if (!allowed) return;
  const char *dir = std::strrchr(ReaderPaths::root(), '/');
  if (!dir || std::strncmp(dir, "/rr-test-", 9)) return;
  const char *run = dir + 9;
  if (std::strlen(run) != 24 || std::strspn(run, "0123456789abcdef") != 24) return;
  const auto *data = snapshot ? snapshot : screen.fixturePortraitPixels();
  if (!data) return;
  const unsigned width = Screen::getWidth(), height = Screen::getHeight();
  const size_t size = width * (height / 8);
  std::printf("RRFRAME %s BEGIN %s %u %u\n", run, label, width, height);
  // Encode repeat-count / byte pairs into bounded serial lines.
  static constexpr char digits[] = "0123456789abcdef";
  char line[417];
  unsigned used = 0, sequence = 0;
  for (size_t i = 0; i < size;) {
    const uint8_t value = data[i++];
    unsigned repeat = 1;
    while (repeat < 255 && i < size && data[i] == value) { ++repeat; ++i; }
    line[used++] = digits[repeat >> 4]; line[used++] = digits[repeat & 15];
    line[used++] = digits[value >> 4]; line[used++] = digits[value & 15];
    if (used == sizeof(line) - 1 || i == size) {
      line[used] = 0;
      std::printf("RRFRAME %s DATA %u %s\n", run, sequence++, line);
      used = 0;
    }
  }
  std::printf("RRFRAME %s END %08lx\n", run, (unsigned long)esp_rom_crc32_le(0, data, size));
  std::fflush(stdout);
}
}
#endif
