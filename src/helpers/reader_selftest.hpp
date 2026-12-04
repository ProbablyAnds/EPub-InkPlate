#pragma once
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
#include <cstdint>
#include <cstddef>
#include <functional>
namespace ReaderSelfTest {
  void selectBootProfile();
  bool fixtureProfile();
  void cardMounted();
  bool prepareStorage();
  bool resetFixturePositions();
  void configureDisplay();
  void beforeLibrary();
  void catalogStage(const char *phase);
  void onlineUx(const char *kind, const char *label);
  void onlineBenchWork(bool begin);
  const char *nativeFixtureAuthKey();
  bool nativeRouteProbe();
  void nativeFixtureLogin(const char *url);
  size_t nativeFixtureReadSize(size_t delivered, size_t capacity);
  void nativeFixtureBody(const std::function<bool()> &cancelled);
  void nativeSleepPrepared();
  void nativeResourceSample(const char *stage);
  void ready();
  void loopIteration();
  void busyPresented();
  bool idleLightStarting(int8_t minutes, uint64_t durationUs);
  bool shortIdleSample();
  void idleInputs(bool timer, bool released, bool irqHigh, unsigned events, unsigned requests);
  void idleLightResult(bool expired);
  void idleShutdownPrepared(int8_t minutes);
  void idleShutdownReturned();
  void bootFailure(const char *step);
}
#endif
