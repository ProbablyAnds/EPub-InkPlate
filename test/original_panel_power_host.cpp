#include "original_panel_power.hpp"

#include <deque>
#include <iostream>
#include <stdexcept>
#include <vector>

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
  bool lampMatches{true};
  bool firstFrame{};
};

static Scenario *script;
static bool locked, readingInterrupts;
static unsigned starts, stops, inputBlocks;
static int64_t nowUs, lastStartUs, lastInterruptsUs;
EInk e_ink;
IOExpander io_expander_int;
FrontLight front_light;

struct Lamp {
  bool enabled{}, vendorEnabled{}, readFault{};
  uint8_t raw{63};
  uint8_t gpioA{}, pg{};
  bool pgFault{};
  unsigned droppedWrites{}, enableRepairs{}, disableRepairs{};
  std::vector<unsigned> writes;
} lamp;

static void require(bool ok, const char *message) {
  if (!ok) throw std::runtime_error(message);
}

int64_t esp_timer_get_time() { return nowUs; }
void vTaskDelay(int64_t ticks) { nowUs += ticks * 1000; }
void Wire::enter() { require(!locked,"unbalanced bus lock"); locked = true; }
void Wire::leave() { require(locked,"unlock without bus lock"); locked = false; }
int i2c_master_get_bus_handle(int index,i2c_master_bus_handle_t *bus) {
  static int handle;
  require(locked && index==I2C_NUM_1,"incorrect lamp bus");
  *bus=&handle;
  return ESP_OK;
}
int i2c_master_bus_add_device(i2c_master_bus_handle_t bus,const i2c_device_config_t *cfg,i2c_master_dev_handle_t *dev) {
  static constexpr uint8_t mcp=0x20, dac=0x2e, pmic=0x48;
  require(locked && bus,"incorrect lamp bus");
  if (cfg->device_address==mcp) *dev=&mcp;
  else if (cfg->device_address==dac) *dev=&dac;
  else if (cfg->device_address==pmic) *dev=&pmic;
  else throw std::runtime_error("incorrect lamp address");
  return ESP_OK;
}
int i2c_master_transmit_receive(i2c_master_dev_handle_t dev,const uint8_t *reg,size_t tx,uint8_t *out,size_t rx,int) {
  require(locked && tx==1 && rx==1,"invalid lamp read");
  if (lamp.readFault) return -1;
  if (*dev==0x20 && *reg==0x12) *out=lamp.gpioA;
  else if (*dev==0x20 && *reg==0x13) *out=lamp.enabled ? 8 : 0;
  else if (*dev==0x48 && *reg==0x0f) {
    if (lamp.pgFault) return -1;
    *out=lamp.pg;
  }
  else if (*dev==0x2e && *reg==0) {
    require(lamp.enabled,"read disabled DAC");
    *out=lamp.raw;
  } else throw std::runtime_error("unexpected lamp register");
  return ESP_OK;
}
void IOExpander::digital_write(Pin pin,SignalLevel state) {
  require(locked && pin==Pin::IOPIN_11,"incorrect lamp repair");
  lamp.enabled=state==SignalLevel::HIGH;
  if (lamp.enabled) ++lamp.enableRepairs; else ++lamp.disableRepairs;
}
void FrontLight::set_level(uint8_t level) {
  require(!locked && level && level<=63,"invalid vendor lamp request");
  lamp.writes.push_back(level);
  if (!lamp.vendorEnabled) lamp.enabled=lamp.vendorEnabled=true;
  if (lamp.droppedWrites) --lamp.droppedWrites; else lamp.raw=63-level;
}
void FrontLight::disable() {
  require(!locked,"lamp disable while bus locked");
  lamp.writes.push_back(0);
  if (lamp.vendorEnabled) lamp.enabled=lamp.vendorEnabled=false;
}

static void selectPhysical(unsigned level) {
  lamp=Lamp{};
  lamp.enabled=lamp.vendorEnabled=level!=0;
  lamp.raw=63-level;
  PanelFrontlight::onSelectionVerified=nullptr;
  PanelFrontlight::firstFrameOff=true;
  PanelFrontlight::selected=level;
}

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
  selectPhysical(test.firstFrame ? 0 : 55);
  if (test.firstFrame) {
    PanelFrontlight::firstFrameOff=false;
    require(PanelFrontlight::request(63),"could not stage a saved high lamp");
  }
  if (!test.lampMatches) lamp.raw=9;
  OriginalPanelPower::lastShutdownUs = 0;
  const unsigned expectedBlocks = test.powerGood.front() ? 0 : 1;
  const bool readyForWaveform = OriginalPanelPower::start([] { ++inputBlocks; });
  require(readyForWaveform == test.accepted,"wrong frame admission");
  require((e_ink.state == EInk::PanelState::ON) == test.accepted,"unsafe final rail state");
  require(test.powerGood.empty() && test.samples.empty(),"required hardware confirmation was skipped");
  require(!locked && !readingInterrupts && stops == test.shutdowns && inputBlocks == expectedBlocks,
          "incorrect cleanup or input barrier");
  require(lamp.writes.empty() && !lamp.enableRepairs && !lamp.disableRepairs,"PMIC recovery rewrote the selected lamp");
  if (test.firstFrame) require(!PanelFrontlight::firstFrameOff && !lamp.enabled && PanelFrontlight::selected==63,
                               "starting or failing to start the PMIC consumed the dark-frame gate");
}

static void testLamp() {
  auto check=[](bool ok,const char *name) { require(ok,name);std::cout<<"PASS "<<name<<'\n'; };
  for (unsigned selected = 0; selected <= 63; ++selected) {
    selectPhysical(selected);
    const auto before=nowUs;
    require(PanelFrontlight::request(selected) && PanelFrontlight::matchesSelected() &&
            PanelFrontlight::afterFrame([]{ require(false,"matching selection blocked input"); }) &&
            lamp.writes.empty() && !lamp.enableRepairs && !lamp.disableRepairs && nowUs==before,
            "matching selection changed during a completed menu frame");
  }
  std::cout << "PASS all 64 selected levels survive a menu frame without a lamp write or delay\n";
  selectPhysical(55);
  check(PanelFrontlight::request(46) && lamp.enabled && lamp.raw==17 && lamp.writes==std::vector<unsigned>{46},
        "user preview applies the exact new wiper directly");
  check(PanelFrontlight::request(64)==false && PanelFrontlight::selected==46 && lamp.writes.size()==1,
        "invalid input preserves the previous selection");
  selectPhysical(46);
  lamp.droppedWrites=1;
  check(PanelFrontlight::request(63) && lamp.writes==std::vector<unsigned>{63,63} && lamp.raw==0,
        "failed preview write retries only the selected level");
  selectPhysical(55);
  lamp.enabled=false;
  check(PanelFrontlight::request(55) && lamp.enabled && lamp.enableRepairs==1 && lamp.writes==std::vector<unsigned>{55,55},
        "stale enabled cache repairs the actual pin at the exact selected level");
  selectPhysical(0);
  lamp.enabled=true;
  check(PanelFrontlight::request(0) && !lamp.enabled && lamp.disableRepairs==1 && !lamp.enableRepairs &&
        lamp.writes==std::vector<unsigned>{0,0},"stale disabled cache repairs the pin without enabling the lamp");
  selectPhysical(63);
  lamp.readFault=true;
  check(!PanelFrontlight::request(63) && lamp.writes==std::vector<unsigned>{63,63},
        "persistent read failure cannot confirm a physically unchanged bright lamp");
  lamp.readFault=false;
  check(PanelFrontlight::request(63) && lamp.writes.size()==2,"recovered readback needs no further lamp write");
  selectPhysical(32);
  lamp.droppedWrites=2;
  check(!PanelFrontlight::request(55) && lamp.raw==31 && lamp.writes==std::vector<unsigned>{55,55},
        "unapplied new setting fails verification after one retry");
  selectPhysical(46);
  check(PanelFrontlight::request(0) && !lamp.enabled && lamp.writes==std::vector<unsigned>{0},
        "explicit off request disables the selected lamp");
}

static unsigned reconciled{}, reconciledLevel{};
static void recordSelection(uint8_t level) { ++reconciled;reconciledLevel=level; }

static void testBootLamp() {
  auto check=[](bool ok,const char *name) { require(ok,name);std::cout<<"PASS "<<name<<'\n'; };
  auto cold=[](unsigned physical) {
    selectPhysical(physical);
    PanelFrontlight::firstFrameOff=false;
    PanelFrontlight::selected=0;
    e_ink.state=EInk::PanelState::OFF;
    reconciled=0;
  };
  auto finish=[] { return PanelFrontlight::afterFrame([]{}); };
  cold(0);
  check(PanelFrontlight::request(63) && PanelFrontlight::selected==63 && PanelFrontlight::frameLevel()==0 &&
        !lamp.enabled && lamp.writes.empty(),"max preference staged with the physical lamp disabled");
  PanelFrontlight::onSelectionVerified=recordSelection;
  e_ink.state=EInk::PanelState::ON;
  check(!finish() && !lamp.enabled && !reconciled,"driver still active cannot release the startup lamp");
  e_ink.state=EInk::PanelState::OFF;
  for (const uint8_t output : {0x10,0x01}) {
    lamp.gpioA=output;
    check(!finish() && !lamp.enabled && !PanelFrontlight::firstFrameOff && !reconciled,
          "physical panel control still asserted despite the driver reporting OFF");
  }
  lamp.gpioA=0;
  lamp.pg=0x08;
  check(!finish() && !lamp.enabled,"residual physical PG rejects early lighting");
  lamp.pg=0;lamp.pgFault=true;
  check(!finish() && !lamp.enabled && !reconciled,"unknown physical PG rejects early lighting");
  lamp.pgFault=false;
  check(finish() && PanelFrontlight::firstFrameOff && lamp.enabled && lamp.raw==0 && lamp.writes==std::vector<unsigned>{63} &&
        reconciled==1 && reconciledLevel==63,"verified dark waveform and OFF restore the exact max and reconcile only the saved value");
  lamp.pgFault=true;
  check(PanelFrontlight::frameLevel()==63 && finish() && finish() && lamp.writes==std::vector<unsigned>{63} &&
        reconciled==1,"later completed menu frames leave the selected max untouched");

  cold(0);
  check(finish() && !lamp.enabled && lamp.writes.empty() && PanelFrontlight::request(46) && lamp.raw==17,
        "a cold splash or early error frame can finish before settings load");
  cold(55);
  lamp.vendorEnabled=false;
  check(PanelFrontlight::request(63) && !lamp.enabled && lamp.disableRepairs==1 && !lamp.enableRepairs &&
        PanelFrontlight::selected==63,"stale raw enable at boot is repaired to off while preserving the requested max");
  lamp.enabled=true;
  check(!finish() && !lamp.enabled && !PanelFrontlight::firstFrameOff && !lamp.enableRepairs,
        "unexpected lamp state at the end rejects the dark waveform and repairs off");
  check(finish() && lamp.enabled && lamp.raw==0,"a later successfully completed dark frame releases the pending choice");

  cold(0);
  PanelFrontlight::request(55);
  PanelFrontlight::onSelectionVerified=recordSelection;
  lamp.droppedWrites=2;
  check(!finish() && PanelFrontlight::firstFrameOff && !reconciled && lamp.writes==std::vector<unsigned>{55,55},
        "failed selected DAC confirmation leaves the first frame unacknowledged and RTC untouched");
  check(finish() && reconciled==1 && reconciledLevel==55 && lamp.writes==std::vector<unsigned>{55,55,55},
        "a later verified target succeeds without a second forced-off interval");
  cold(0);
  PanelFrontlight::request(55);
  PanelFrontlight::onSelectionVerified=recordSelection;
  check(PanelFrontlight::request(46) && !lamp.enabled && finish() && lamp.raw==17 && !reconciled,
        "superseded staged selection cannot overwrite RTC");
  cold(0);
  check(PanelFrontlight::request(0) && finish() && finish() && !lamp.enabled && lamp.writes.empty(),
        "a saved zero stays physically disabled during and after the first waveform");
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
    {"lamp no longer matches after PMIC fault",{false},{vcom},false,0,false},
    {"first waveform startup fault keeps selected max staged",{false},{{false,0,0x2000}},false,0,true,true},
    {"PMIC retry checks the physical dark lamp on the first waveform",{false,true},{vcom,clear,live},true,0,true,true},
  };
  for (auto &test : cases) {
    try { exercise(test); }
    catch (const std::exception &error) {
      std::cerr << "FAIL " << test.name << " – " << error.what() << '\n';
      return 1;
    }
    std::cout << "PASS " << test.name << '\n';
  }
  testLamp();
  testBootLamp();
}
