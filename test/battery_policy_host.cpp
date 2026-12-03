#include "helpers/battery_policy.hpp"
#include "models/card_writer.hpp"
#include "models/edition_state.hpp"
#include <cassert>
#include <barrier>
#include <iostream>
#include <string>
#include <thread>

int main(int argc,char **argv) {
  assert(argc==2);
  using namespace ReaderBattery;
  static_assert(!productionCalibration.qualified());
  static_assert(chargeState(false,true)==Charging::Unknown && chargeState(false,false)==Charging::Unknown);
  static_assert(chargeState(true,std::nullopt)==Charging::Unknown);
  static_assert(chargeState(true,true)==Charging::Charging && chargeState(true,false)==Charging::NotCharging);
  std::cout<<"PASS charging status requires a qualified live signal and never derives from voltage\n";
  Policy production(productionCalibration);
  for (int v: {-1,0,999,3000,4100,9999}) production.observe(v,10000U*(v+2));
  assert(production.level()==Level::Unknown && !production.warning() && !CardWriter::powerPaused());
  std::cout<<"PASS unqualified hardware profile never classifies or closes the writer\n";

  // Arbitrary synthetic input scale, deliberately outside the reader ADC's valid pack range.
  constexpr Calibration fixture{700,800,900,3,10,40};
  static_assert(fixture.qualified());
  Policy policy(fixture);
  uint64_t t=0;
  auto sample=[&](int mv,unsigned advance=10) {
    t+=advance;
    policy.observe(mv,t);
    CardWriter::pauseForPower(policy.level()==Level::Critical);
  };
  sample(750); sample(750,0); sample(750,4); sample(-1,10); sample(750); sample(750,55); sample(750);
  policy.observe(650,t-1);
  assert(policy.level()==Level::Unknown);
  sample(750);
  assert(policy.level()==Level::Low && policy.warning());
  std::cout<<"PASS duplicate, stale and invalid samples cannot create a low warning\n";

  const std::string root=argv[1], digest(64,'a');
  EditionState::Record current;
  current.basename="power-fixture.epub";
  current.anchor={1,120};
  assert(EditionState::save(root,digest,current));
  current.anchor={1,350};
  unsigned checkpoints=0;
  auto checkpoint=[&] { ++checkpoints; return EditionState::save(root,digest,current); };
  assert(policy.saveWarning(checkpoint) && policy.saveWarning(checkpoint) && checkpoints==1);
  policy.dismiss();
  sample(850);sample(898);sample(804);
  assert(!policy.warning() && policy.level()==Level::Low && EditionState::lookup(root,digest)->anchor==current.anchor);
  std::cout<<"PASS one low checkpoint, dismissal and hysteresis preserve the reading position\n";

  bool slept=false,interrupted=false;
  unsigned preparations=0;
  auto reject=[&] { ++preparations; return false; };
  auto sleep=[&] { slept=true; };
  {
    std::barrier step(2);
    std::thread receiver([&] {
      CardWriter::Lease receiving;
      assert(receiving);
      step.arrive_and_wait();
      step.arrive_and_wait();
      interrupted=CardWriter::powerPaused();
    });
    step.arrive_and_wait();
    sample(650);sample(650);sample(850);sample(650);sample(650);
    assert(!CardWriter::powerPaused());
    sample(650);
    assert(policy.level()==Level::Critical && CardWriter::powerPaused() && CardWriter::busy());
    CardWriter::Lease another;
    assert(!another);
    assert(!policy.attemptSleep(CardWriter::busy(),reject,sleep) && !preparations);
    step.arrive_and_wait();
    receiver.join();
  }
  assert(interrupted && !CardWriter::busy() && CardWriter::powerPaused());
  assert(!policy.attemptSleep(false,reject,sleep) && !policy.attemptSleep(false,reject,sleep));
  assert(preparations==1 && !slept && EditionState::lookup(root,digest)->anchor==current.anchor);
  sample(-1);
  assert(!policy.attemptSleep(false,checkpoint,sleep) && !slept);
  sample(880);
  current.anchor={2,11};
  assert(policy.attemptSleep(false,checkpoint,sleep) && slept && checkpoints==2);
  std::cout<<"PASS critical closes admission, awaits the active writer and sleeps only after a successful checkpoint\n";

  sample(910);sample(910);sample(860);sample(910);sample(910);
  assert(CardWriter::powerPaused());
  sample(910);
  CardWriter::Lease reconnected;
  assert(reconnected && policy.level()==Level::Normal && !CardWriter::powerPaused());
  assert(EditionState::lookup(root,digest)->anchor==current.anchor);
  sample(770);sample(770);sample(770);
  assert(policy.warning());
  std::cout<<"PASS confirmed recovery restores writer admission, the saved passage and a subsequent warning episode\n";
}
