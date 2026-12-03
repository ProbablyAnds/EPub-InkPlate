#include "reader_health.hpp"
#include "reader_paths.hpp"
#if EPUB_INKPLATE_BUILD
#include "esp_attr.h"
#else
#define RTC_DATA_ATTR
#endif

namespace ReaderHealth {
namespace {
RTC_DATA_ATTR uint32_t saved = 0;
constexpr uint32_t signature = 0x52524800;
}
void record(Fault fault) {
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
  if (ReaderPaths::fixtureProfile) return;
#endif
  saved = signature | static_cast<uint8_t>(fault);
}
const char *lastProblem() {
  if ((saved & 0xffffff00u) != signature) return "";
  switch (static_cast<Fault>(saved & 0xff)) {
    case Fault::Card: return "Card unavailable";
    case Fault::Fonts: return "Required fonts missing";
    case Fault::Input: return "Touch unavailable";
    case Fault::Settings: return "Settings write failed";
    case Fault::ReadPosition: return "Reading position save failed";
    case Fault::Network: return "Connection or transfer failed";
    case Fault::Index: return "Library index needs a rescan";
    default: return "";
  }
}
}
