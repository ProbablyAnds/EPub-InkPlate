#pragma once
#include <cstdint>

namespace ReaderHealth {
enum class Fault : uint8_t { None, Card, Fonts, Input, Settings, ReadPosition, Network, Index };
void record(Fault fault);
const char *lastProblem();
}
