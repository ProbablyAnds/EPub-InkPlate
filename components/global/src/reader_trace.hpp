#pragma once
#include <cstdint>

namespace ReaderTrace {
  enum class Point { Boot = 1, Platform, InputSetup, Library, Controller, Dispatch, Refresh, Sleep, Memory, Loop };
  void boot();
  void mark(Point point, int value = 0, int detail = 0);
  void captureFixtureScreen(const char *label, const uint8_t *snapshot = nullptr);
}
