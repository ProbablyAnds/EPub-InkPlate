#pragma once
#include "controllers/event_mgr.hpp"

namespace OriginalTouch {
bool setup();
uint16_t resolutionX();
uint16_t resolutionY();
bool waiting();
bool receive(EventMgr::Event &event, unsigned timeoutMs = 15000);
bool fixtureBoundary();
bool sleepUntilInput(int8_t timeoutMinutes);
}
