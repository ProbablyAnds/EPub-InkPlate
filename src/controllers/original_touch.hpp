#pragma once
#include "controllers/event_mgr.hpp"

namespace OriginalTouch {
bool startController(bool settlePower);
bool setup();
uint16_t resolutionX();
uint16_t resolutionY();
bool waiting();
void setBusy(bool blocked);
void cancelSlider();
bool receive(EventMgr::Event &event, unsigned timeoutMs = 15000);
bool fixtureBoundary();
bool sleepUntilInput(int8_t timeoutMinutes);
}
