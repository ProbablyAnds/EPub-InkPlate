#include "original_panel_power.hpp"

#include <deque>
#include <iostream>
#include <stdexcept>

// Each sample is one status read from the PMIC. A negative byte pair or PG
// models an I2C read failure. The scripted rails state catches a supposed
// active confirmation which accidentally reads while the panel is still off.
struct Sample { bool powered; int pg, interrupts; };
struct Scenario {
  const char *name;
  std::deque<bool> powerGood;
  std::deque<Sample> samples;
  bool accepted;
  unsigned shutdowns;
};

static Scenario *script;
static bool locked, readingInterrupts;
static unsigned starts, stops, inputBlocks;
static int64_t nowUs, lastStartUs, lastInterruptsUs;
EInk e_ink;

static void require(bool ok, const char *message) {
  if (!ok) throw std::runtime_error(message);
}

int64_t esp_timer_get_time() { return nowUs; }
void vTaskDelay(int64_t ticks) { nowUs += ticks * 1000; }
void Wire::enter() { require(!locked,"unbalanced bus lock"); locked = true; }
void Wire::leave() { require(locked,"unlock without bus lock"); locked = false; }
bool PanelFrontlight::reduce() { return true; }
bool PanelFrontlight::prepare() { return true; }

bool EInk::turn_on() {
  require(locked && !script->powerGood.empty(),"unexpected panel startup");
  if (starts++) require(nowUs - lastStartUs >= 100000,"retried before panel discharge");
  lastStartUs = nowUs;
  const bool good = script->powerGood.front();
  script->powerGood.pop_front();
  state = good ? PanelState::ON : PanelState::OFF;
  return good;
}

void EInk::turn_off() {
  require(locked && state == PanelState::ON,"shutdown without active rails");
  ++stops;
  state = PanelState::OFF;
}

WireDevice::WireDevice(uint8_t address) { require(address == 0x48,"wrong PMIC address"); }
bool WireDevice::cmd_read(uint8_t reg, uint8_t *data, size_t size, int) {
  require(locked && !script->samples.empty(),"unexpected PMIC register read");
  const auto sample = script->samples.front();
  require(sample.powered == (e_ink.state == EInk::PanelState::ON),"wrong rails state during read");
  if (sample.powered) require(nowUs - lastStartUs >= 10000,"active status sampled before settling");
  if (reg == 0x0f) {
    require(size == 1 && !readingInterrupts,"expected one PG byte");
    if (!sample.powered && lastInterruptsUs)
      require(nowUs - lastInterruptsUs > 32,"standby status read before fault reassertion interval elapsed");
    if (sample.pg < 0) { script->samples.pop_front(); return false; }
    data[0] = static_cast<uint8_t>(sample.pg);
    readingInterrupts = true;
    return true;
  }
  require(reg == 0x07 && size == 2 && readingInterrupts,"expected INT1 and INT2 after PG");
  readingInterrupts = false;
  lastInterruptsUs = nowUs;
  script->samples.pop_front();
  if (sample.interrupts < 0) return false;
  data[0] = static_cast<uint8_t>(sample.interrupts >> 8);
  data[1] = static_cast<uint8_t>(sample.interrupts);
  return true;
}

static void exercise(Scenario &test) {
  script = &test;
  nowUs = 1000000;
  lastInterruptsUs = 0;
  starts = stops = inputBlocks = 0;
  locked = readingInterrupts = false;
  e_ink.state = EInk::PanelState::OFF;
  OriginalPanelPower::lastShutdownUs = 0;
  const unsigned expectedBlocks = test.powerGood.front() ? 0 : 1;
  const bool readyForWaveform = OriginalPanelPower::start([] { ++inputBlocks; });
  require(readyForWaveform == test.accepted,"wrong frame admission");
  require((e_ink.state == EInk::PanelState::ON) == test.accepted,"unsafe final rail state");
  require(test.powerGood.empty() && test.samples.empty(),"required hardware confirmation was skipped");
  require(!locked && !readingInterrupts && stops == test.shutdowns && inputBlocks == expectedBlocks,
          "incorrect cleanup or input barrier");
}

int main() {
  const Sample vcom{false,0,0x0004}, clear{false,0,0}, live{true,0xfa,0};
  Scenario cases[]{
    {"normal driver power-good",{true},{},true,0},
    {"cleared latched VCOMF and verified live PG",{false,true},{vcom,clear,live},true,0},
    {"persistent standby VCOMF",{false},{vcom,vcom},false,0},
    {"initial PG nonzero with panel off",{false},{{false,0x08,0x0004}},false,0},
    {"standby PG becomes nonzero before retry",{false},{vcom,{false,0x02,0}},false,0},
    {"supply undervoltage reasserts in standby",{false},{vcom,{false,0,0x0400}},false,0},
    {"standby thermal warning",{false},{{false,0,0x2000}},false,0},
    {"standby thermal shutdown",{false},{{false,0,0x4000}},false,0},
    {"driver rejects the second power-up",{false,false},{vcom,clear},false,0},
    {"missing active PG rail",{false,true},{vcom,clear,{true,0xf8,0}},false,1},
    {"VCOMF reasserts with live PG high",{false,true},{vcom,clear,{true,0xfa,0x0004}},false,1},
    {"VB_UV reasserts with live PG high",{false,true},{vcom,clear,{true,0xfa,0x0080}},false,1},
    {"VN_UV reasserts with live PG high",{false,true},{vcom,clear,{true,0xfa,0x0020}},false,1},
    {"thermal warning after power-up",{false,true},{vcom,clear,{true,0xfa,0x2000}},false,1},
    {"initial PG bus read fails",{false},{{false,-1,0}},false,0},
    {"standby interrupt bus read fails",{false},{vcom,{false,0,-1}},false,0},
    {"active PG bus read fails",{false,true},{vcom,clear,{true,-1,0}},false,1},
    {"active interrupt bus read fails",{false,true},{vcom,clear,{true,0xfa,-1}},false,1},
  };
  for (auto &test : cases) {
    try { exercise(test); }
    catch (const std::exception &error) {
      std::cerr << "FAIL " << test.name << " – " << error.what() << '\n';
      return 1;
    }
    std::cout << "PASS " << test.name << '\n';
  }
}
