#pragma once
// Used by the isolated USB sleep/wake fixture in the installed reader application.
namespace {
inline constexpr char fixturePublicCa[] = R"PEM(-----BEGIN CERTIFICATE-----
MIIBqDCCAU+gAwIBAgIUDhQMVtuLwWg5uhdCXBALbNpF9/gwCgYIKoZIzj0EAwIw
KjEoMCYGA1UEAwwfUmliYml0UmVhZGVyIFJUQyByZXRlbnRpb24gdGVzdDAeFw0y
NjEyMDIxNTU3MThaFw0zNjExMjkxNTU3MThaMCoxKDAmBgNVBAMMH1JpYmJpdFJl
YWRlciBSVEMgcmV0ZW50aW9uIHRlc3QwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNC
AAR1nAv4HjuysYFC0SjSZbX6dz5Nd48P0oom7l1nA3TDP1r7j86/dxwmRclTuwuL
1juq4EKgVuUrc4z5r8wbyqHno1MwUTAdBgNVHQ4EFgQUfBK/wQfRTdbnfNPSzCUr
Qf32GNowHwYDVR0jBBgwFoAUfBK/wQfRTdbnfNPSzCUrQf32GNowDwYDVR0TAQH/
BAUwAwEB/zAKBggqhkjOPQQDAgNHADBEAiA9fhcstxZxR6m9hBFblQn9qj4IJk/L
FC7r8tHAljUHAQIgPKv0dUua3t8Skjw2WufPDCCQ/8keTocJG8rIsGmsCfw=
-----END CERTIFICATE-----
)PEM";
}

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
