#pragma once

#if __WEB_SERVER__
  #define PUBLIC
#else
  #define PUBLIC extern
#endif

#include <cstdint>
#include <string>

enum class WebServerMode : uint8_t {
  STA, AP
};

PUBLIC auto startWebServer(WebServerMode serverMode = WebServerMode::STA) -> bool;
PUBLIC auto startWebServerHeadless(WebServerMode serverMode = WebServerMode::STA) -> bool;
PUBLIC void stopWebServer();

#undef PUBLIC
#if INKPLATE_6PLUS && EPUB_INKPLATE_BUILD
namespace UploadSession {
struct Status { bool active, paired, receiving; unsigned remaining, completed; size_t bytes; std::string message; };
std::string displayCode();
std::string address();
Status status();
bool extend();
bool advanceFixtureTime(unsigned seconds);
}
#endif
