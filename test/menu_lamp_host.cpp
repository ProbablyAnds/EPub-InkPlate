#include "ribbit_lamp_observation.hpp"
#include <cstdio>
#include <cstdlib>

namespace {
struct Trace {
  FixtureLampObservation observation;
  int64_t us{1000};
  void read(int level, uint8_t pins=0, bool enabled=true, bool valid=true) {
    observation.sample(us,us+900,valid,pins,enabled?8:0,static_cast<uint8_t>(63-level));
    us+=10000;
  }
  void wave(int level, unsigned count=4, uint8_t pins=0x11) {
    for (unsigned i=0; i<count; ++i) read(level,pins);
  }
  bool stable(unsigned level=55,unsigned full=1,unsigned partial=0) const {
    return observation.stable(level,full,partial);
  }
};

unsigned passed;
void check(bool result, const char *name) {
  if (!result) { std::fprintf(stderr,"FAIL %s\n",name); std::exit(1); }
  ++passed;
}
}

int main() {
  constexpr int64_t previous = 1000;
  check(FixtureLampObservation::transferTimeoutMs(previous, previous + 10000, 10) == 40,
        "next MCP read can use time left in the 50 ms interval");
  check(FixtureLampObservation::transferTimeoutMs(previous, previous + 31450, 10) == 20,
        "later DAC read uses only the remaining tick-rounded budget");
  check(FixtureLampObservation::transferTimeoutMs(previous, previous + 50001, 10) == 10,
        "an already late interval still attempts a real bounded read");
  for (int late = 0; late <= 1; ++late) {
    FixtureLampObservation waited;
    waited.sample(previous, previous + 18000, true, 0, 8, 8);
    waited.sample(previous + 20000, previous + 50000 + late, true, 0x11, 8, 8);
    waited.sample(53000, 53750, true, 0x11, 8, 8);
    waited.sample(63000, 63750, true, 0x11, 8, 8);
    waited.sample(73000, 73750, true, 0, 8, 8);
    check(waited.gapUs == 50000 + late && waited.stable(55,1,0) == !late,
          "actual previous start through current completion controls the inclusive limit");
  }
  Trace steady;
  steady.read(55);steady.wave(55);steady.read(55);
  check(steady.stable() && steady.observation.shortest==4 && steady.observation.powered==4,
        "stable high light across a full waveform");
  Trace max;
  max.read(63);max.wave(63);max.read(63);max.wave(63,3);max.read(63);
  check(max.stable(63,1,1) && max.observation.shortest==3,"zero wiper at max during two independent waveforms");
  check(!max.stable(63,1,0),"unreported second waveform");
  check(!steady.stable(55,1,1),"unobserved second waveform");
  check(!steady.stable(55,0,0),"renderer recorded no completion");

  Trace mid;
  mid.read(55);mid.wave(55,2);mid.read(12,0x11);mid.wave(55,2);mid.read(55);
  check(mid.observation.first==55 && mid.observation.last==55 && mid.observation.minimum==12 && !mid.stable(),
        "equal endpoints conceal a dip inside the enabled waveform");
  Trace before;
  before.read(55);before.read(12);before.wave(55);before.read(55);
  check(!before.stable(),"dip during preparation before rails came up");
  Trace after=steady;
  after.read(12);after.read(55);
  check(!after.stable(),"dip during restoration after rails went down");
  Trace disabled;
  disabled.read(55);disabled.wave(55,3);disabled.read(55,0x11,false);disabled.read(55);
  check(!disabled.stable() && disabled.observation.disabled==1,"momentary physical disable");

  Trace noWave;
  for (int i=0;i<6;++i) noWave.read(55);
  check(!noWave.stable(),"endpoint-only samples without powered rails");
  Trace wrongRail;
  wrongRail.read(55);wrongRail.wave(55,4,0x10);wrongRail.wave(55,4,0x01);wrongRail.read(55);
  check(!wrongRail.stable(),"PWRUP alone and OE alone cannot certify panel drive");
  Trace shortSecond=steady;
  shortSecond.wave(55,2);shortSecond.read(55);
  check(!shortSecond.stable(55,1,1) && shortSecond.observation.shortest==2,"shortest individual waveform undersampled");
  Trace startsPowered;
  startsPowered.wave(55);startsPowered.read(55);
  check(!startsPowered.stable(),"observation started after power on");
  Trace endsPowered;
  endsPowered.read(55);endsPowered.wave(55);
  check(!endsPowered.stable(),"observation stopped before power off");
  Trace gaps=steady;
  gaps.us+=40000;gaps.read(55);
  check(!gaps.stable() && gaps.observation.gapUs==50900,"long blind interval including transaction uncertainty");
  Trace error=steady;
  error.read(55,0,true,false);error.read(55);
  check(!error.stable() && error.observation.errors==1 && error.observation.disabled==0,"bus failure remains unknown");
  Trace malformed=steady;
  malformed.observation.sample(malformed.us,malformed.us+800,true,0,8,64);
  check(!malformed.stable(),"out-of-range DAC read");
  Trace backwards=steady;
  backwards.observation.sample(0,100,true,0,8,8);
  check(!backwards.stable(),"non-monotonic read times");

  Trace control;
  control.read(55);control.read(20);control.read(20);control.read(55);control.read(55);
  check(control.observation.sawIdleDip(55,20),"known actual-register dip with matching endpoints");
  check(!noWave.observation.sawIdleDip(55,20),"silent or cached idle observer cannot qualify");
  check(!mid.observation.sawIdleDip(55,12),"idle control rejects a live panel");
  check(!control.observation.sawIdleDip(55,19),"missed depth of known dip");
  Trace zero;
  zero.read(0,0,false);for (int i=0;i<4;++i) zero.read(0,0x11,false);zero.read(0,0,false);
  check(zero.stable(0),"zero preference requires lamp physically disabled throughout");
  zero.read(0);
  check(!zero.stable(0),"enabled zero output cannot represent verified disable");
  std::printf("%u lamp observation checks passed\n",passed);
}
