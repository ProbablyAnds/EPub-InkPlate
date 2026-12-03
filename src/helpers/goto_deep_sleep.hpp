#if EPUB_INKPLATE_BUILD

  #pragma once

  #include "global.hpp"

#if INKPLATE_6PLUS
bool prepareReaderShutdown(bool sleep);
#endif
void gotoDeepSleep(int8_t lightSleepDuration);

#endif