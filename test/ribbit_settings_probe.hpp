#pragma once
#include "ribbit_fixture_ca.hpp"

const char *CatalogController::settingsProbe(bool beforeSleep) {
  constexpr char station[]="rr", password[]="bookpond";
  constexpr char url[]="https://catalog.test/";
  if(!ReaderPaths::fixtureProfile || appController.current()!=AppController::Ctrl::BOOK || wifi.connected()) return "settings-context";
  if(beforeSleep && (!SettingsStore::claimFixture() || !Catalog::saveHome({url,fixturePublicCa}) || !wifi.saveStation(station,password))) return "settings-fixture";
  showNetworkSettings(); appController.finishTransitions();
  if(view!=View::SETTINGS || !wifi.fixtureStationMatches(station,password))return "settings-persistence";
  if(!tapFixture(Action::Profile) || view!=View::PROFILE || draft.url!=url || draft.ca!=fixturePublicCa) return "settings-profile";
  if(!tapFixture(Action::EditAddress) || view!=View::EDIT || field!=Field::Address) return "settings-url-screen";
  // Cancel through the real keyboard; a private draft never replaces its verified profile on cancellation.
  appController.inputEvent({EventMgr::EventKind::TAP, uint16_t(ReaderShell::x(184)), uint16_t(ReaderShell::y(964)), 0});
  if(view!=View::PROFILE || Catalog::homeProfile().url!=url)return "settings-url-cancel";
  if(!beforeSleep){
    if(!tapFixture(Action::Back)||view!=View::SETTINGS||!tapFixture(Action::ForgetCatalog)||view!=View::CONFIRM||
       !tapFixture(Action::Confirm)||!Catalog::homeProfile().url.empty() || !wifi.fixtureStationMatches(station,password))return "settings-forget-catalog";
    if(!tapFixture(Action::ForgetWifi)||view!=View::CONFIRM||!tapFixture(Action::Confirm)||wifi.fixtureStationMatches(station,password)||
       !Catalog::clearFixtureSettings())return "settings-forget-station";
  }
  if(wifi.connected())return "settings-radio";
  appController.setController(AppController::Ctrl::BOOK);appController.finishTransitions();return nullptr;
}
