// Included inside the physical reader's isolated USB fixture.
constexpr char nativeBookDigest[] = "48f332ccdea6ca5fd20521f6862bd74f7968123069454b4420a8a8831d5d182a";

bool receiveStationField(std::string &decoded, unsigned maxBytes) {
  std::string hex;
  if (!line(hex, 2 * maxBytes, 5000)) return false;
  if (hex == "-") return true;
  if (hex.size() % 2) return false;
  for (size_t i = 0; i < hex.size(); i += 2) {
    const int a = hexValue(hex[i]), b = hexValue(hex[i + 1]);
    if (a < 0 || b < 0 || !(a | b)) return false;
    decoded.push_back(char(a * 16 + b));
  }
  return true;
}

Catalog::Profile receiveNativeProfile(bool preflight = false, std::string *revocationKey = nullptr) {
  event(preflight ? "preflight-params" : "native-params", "READY");
  Catalog::Profile profile;
  std::string clock, nas, station, password, display, acceptedOwner;
  if (!line(clock, 24, 10000)) bootFailure("native-params");
  if (clock.starts_with("NP2 ")) {
    acceptedOwner = clock.substr(4);
    if ((mode != Mode::Native && mode != Mode::NativeSleep) || acceptedOwner.size() != 16 ||
        acceptedOwner.find_first_not_of("0123456789abcdef") != acceptedOwner.npos ||
        !line(clock, 10, 5000)) bootFailure("native-owner-reference");
  }
  if (clock.size() != 10 || clock.find_first_not_of("0123456789") != clock.npos ||
      (!preflight && !line(profile.url, Opds::MAX_URL, 5000)) || !line(profile.peer, 15, 5000) ||
      !line(nas, 15, 5000) || !receiveStationField(station, 32) || !receiveStationField(password, 64) ||
      (!preflight && (!line(fixtureAuthKey, 159, 5000) || !revocationKey || !line(*revocationKey, 159, 5000) ||
                      !line(display, 1, 5000) ||
                      (display != "0" && display != "1"))))
    bootFailure("native-params");
  if (fixtureAuthKey == "-") fixtureAuthKey.clear();
  if (revocationKey && *revocationKey == "-") revocationKey->clear();
  timeval tv{static_cast<time_t>(std::strtoll(clock.c_str(), nullptr, 10)), 0};
  if (tv.tv_sec < 1704067200 || settimeofday(&tv, nullptr) != 0) bootFailure("native-clock");
  privateLoginDisplay = display == "1";
  profile.label = "Private catalog";
  profile.native = true;
  if (!acceptedOwner.empty()) {
    if (!fixtureAuthKey.empty() || !NativeTunnel::useQualifiedOwner(acceptedOwner.c_str(), profile.peer.c_str()))
      bootFailure("native-owner-reference");
    event("native-owner-bound", "OBSERVED", acceptedOwner.c_str());
  }
  if (!preflight && (!SettingsStore::claimFixture() || !Catalog::saveNative(profile))) bootFailure("native-profile");
  if ((!station.empty() && !wifi.setTestStation(station, password)) ||
      !wifi.configureNativeFixtureEgress(nas.c_str())) bootFailure("native-station");
  std::fill(password.begin(), password.end(), '\0');
  return profile;
}

void nativeFailure(const char *reason) {
  if (mode == Mode::Native) {
    const auto snapshot = NativeTunnel::snapshot();
    char pathInfo[80];
    snprintf(pathInfo, sizeof(pathInfo), "%lx,%lx,%x,%lx",
             static_cast<unsigned long>(snapshot.handshakeTx), static_cast<unsigned long>(snapshot.handshakeRx),
             unsigned(snapshot.relayStage), static_cast<unsigned long>(static_cast<uint32_t>(snapshot.socketError)));
    event("native-path", "OBSERVED", pathInfo);
  }
  const size_t size = strlen(reason);
  const bool fixed = size > 0 && size < 80 &&
                     strspn(reason, "abcdefghijklmnopqrstuvwxyz0123456789-_.") == size;
  event("native-operation", "FAIL", fixed ? reason : "native-failed");
  if (NativeTunnel::stop()) wifi.stop();
  returnToOwner();
}

void nativePreflight() {
  if (!ownsDirectory() || !radioOff()) bootFailure("preflight-entry");
  const auto profile = receiveNativeProfile(true);
  for (bool expire : {false, true}) {
    if (!wifi.startSta() || !wifi.verifyNativeFixtureEgress())
      nativeFailure(wifi.lastJoinStage());
    event("preflight-underlay", "PASS", "err-rte");
    NativeTunnel::Options options{profile.peer.c_str()};
    options.fixture = true;
    options.ephemeral = true;
    options.challengeTtlMs = expire ? 1000 : 0;
    bool received = false;
    const auto *error = NativeTunnel::start(options, [&] { return received && !expire; },
      [&](const char *url) {
        if (url && std::string_view(url).starts_with("https://login.tailscale.com/a/")) {
          received = true;
          measurements("preflight-challenge");
        }
      });
    if (!NativeTunnel::stop()) nativeFailure("preflight.still.draining");
    wifi.stop();
    if (!radioOff() || NativeTunnel::active()) nativeFailure("preflight.radio");
    if (!received || !error || strcmp(error, expire ? "Reader login expired (fixture timer)." : "Download cancelled.")) {
      // Diagnostic names are constants, independent of control-server or profile text.
      struct Stage { const char *source; const char *safe; };
      constexpr Stage stages[] = {
        {"Tunnel endpoint discovery timed out.", "preflight.endpoint.discovery"},
        {"Control server DNS timed out.", "preflight.control.dns"},
        {"Control server TCP or TLS timed out.", "preflight.control.tcp.tls"},
        {"Control server Noise handshake timed out.", "preflight.control.noise"},
        {"Control server HTTP/2 setup timed out.", "preflight.control.http2"},
        {"Reader registration timed out.", "preflight.registration"},
        {"Reader network map timed out.", "preflight.network.map"},
        {"Reader tag approval is required.", "preflight.tag"},
        {"Reader packet filter has not arrived.", "preflight.filter"},
        {"Catalog peer is absent from the reader network map.", "preflight.peer"}
      };
      for (auto &stage : stages)
        if (error && !strcmp(error, stage.source)) nativeFailure(stage.safe);
      if (error && strstr(error, "memory")) nativeFailure("preflight.memory");
      if (error && strstr(error, "clock")) nativeFailure("preflight.clock");
      if (error && strstr(error, "timed out")) nativeFailure("preflight.timeout");
      if (error && strstr(error, "rejected")) nativeFailure("preflight.rejected");
      nativeFailure(received ? "preflight.outcome" : "preflight.no.challenge");
    }
    event("preflight-result", "PASS", expire ? "reader-ttl-expired-radio-off" : "real-challenge-cancel-radio-off");
  }
  event("preflight-complete", "PASS");
  returnToOwner();
}

void nativeSleep() {
  if (!ownsDirectory() || !radioOff() || NativeTunnel::active()) bootFailure("native-sleep-entry");
  const auto profile = receiveNativeProfile(true); // Only WAN station and peer need renewal after reset.
  if (Catalog::nativeProfile().peer != profile.peer) bootFailure("native-sleep-profile");
  reachShelf();
  if (const char *why = catalogController.selectNativeFixtureTitle(false)) nativeFailure(why);
  const auto live = NativeTunnel::snapshot();
  if (!live.active || !live.policyReady || !wifi.verifyNativeFixtureEgress() ||
      esp_sleep_enable_timer_wakeup(2500000) != ESP_OK) nativeFailure("native.sleep.connection");
  event("native-sleep-live", "PASS", live.node);
  gotoDeepSleep(0);
  bootFailure("native-sleep-returned");
}

bool fixtureImportClean() {
  if (!ownsDirectory()) return false;
  const std::string dir = path("rr-import-v1");
  DIR *d = opendir(dir.c_str());
  if (!d) return errno == ENOENT;
  bool clean = true;
  while (auto *entry = readdir(d)) {
    std::string_view n(entry->d_name);
    if (n.ends_with(".part") || n.ends_with(".txn")) clean = false;
  }
  closedir(d);
  return clean;
}

void emitNativeCounters(const char *step, const NativeTunnel::Snapshot &s, const char *status = "PASS") {
  char data[100];
  snprintf(data, sizeof(data), "%llu,%llu,%llu,%llu",
           static_cast<unsigned long long>(s.directTx), static_cast<unsigned long long>(s.directRx),
           static_cast<unsigned long long>(s.derpTx), static_cast<unsigned long long>(s.derpRx));
  event(step, status, data);
}

bool qualifyNodeRevocation(const Catalog::Profile &profile, std::string &key) {
  // The sacrificial device uses its own freshly generated RAM-only keys. A
  // failure here is kept in the report while positive transfer tests continue.
  const auto until = esp_timer_get_time() + 360000000;
  auto cancel = [&] { return esp_timer_get_time() >= until; };
  NativeTunnel::Options options{profile.peer.c_str()};
  options.fixture = options.ephemeral = true;
  options.authKey = key.empty() ? nullptr : key.c_str();
  if (!wifi.startSta(cancel) || !wifi.verifyNativeFixtureEgress()) nativeFailure("native.revoke.underlay");
  if (standaloneNodeRevocation) {
    event("node-disposable-underlay", "PASS", "err-rte");
    nativeResourceSample("station");
  }
  const char *error = NativeTunnel::start(options, cancel, [](const char *url) {
    if (standaloneNodeRevocation && !privateLoginDisplay) return;
    catalogController.fixtureApproval(url);
    nativeFixtureLogin(url);
  });
  std::fill(key.begin(), key.end(), '\0');
  key.clear();
  const char *outcome = "enrollment-unverified";
  if (!error) {
    outcome = "catalog-unverified";
    if (standaloneNodeRevocation) nativeResourceSample("map");
    const auto before = NativeTunnel::snapshot();
    Opds::Feed feed;
    auto get = Catalog::transport(profile.ca.c_str(), cancel, [](size_t){}, {}, &profile);
    error = Opds::fetchFeed(get, profile.url, 0, feed);
    bool catalog = std::any_of(feed.rows.begin(), feed.rows.end(), [](const Opds::Entry &e) {
      return e.title == "All Libraries" && !e.navigation.empty();
    });
    const auto after = NativeTunnel::snapshot();
    const bool traffic = before.active && before.policyReady && after.active && after.policyReady &&
      !strncmp(before.node, after.node, sizeof(before.node)) &&
      after.directTx + after.derpTx > before.directTx + before.derpTx &&
      after.directRx + after.derpRx > before.directRx + before.derpRx;
    if (!error && catalog && traffic) {
      event("revoke-node", "OBSERVED", before.node);
      emitNativeCounters("revoke-before", before, "OBSERVED");
      emitNativeCounters("revoke-after", after, "OBSERVED");
      error = NativeTunnel::expireEphemeral(before.node, cancel);
      outcome = error ? "expiry-unverified" : "same-keys-rejected";
    } else if (!error) {
      error = "disposable traffic unverified";
    }
  }
  if (!NativeTunnel::stop()) nativeFailure("native.revoke.teardown");
  wifi.stop();
  if (!radioOff()) nativeFailure("native.revoke.radio");
  event("revoke-result", "OBSERVED", outcome);
  return !strcmp(outcome, "same-keys-rejected");
}

void nativeTransferFaults(const Catalog::Profile &trusted, std::string &revocationKey) {
  auto bad = trusted;
  bad.ca = fixturePublicCa;
  if (!Catalog::saveNative(bad)) nativeFailure("native.badca.setup");
  reachShelf();
  const char *reason = catalogController.selectNativeFixtureTitle(false);
  if (!reason || !strstr(reason, ".certificate.") || !radioOff() || NativeTunnel::active())
    nativeFailure(reason ? reason : "native.badca.accepted");
  event("native-fault", "PASS", "bad-certificate");
  std::fill(fixtureAuthKey.begin(), fixtureAuthKey.end(), '\0');
  fixtureAuthKey.clear();
  if (!Catalog::saveNative(trusted)) nativeFailure("native.profile.restore");
  // Consecutive enrollments keep both owner approvals at the start of the
  // private session, before the repetitions and offline reading checks.
  if (deferNodeRevocation) event("revoke-result", "OBSERVED", "deferred");
  else qualifyNodeRevocation(trusted, revocationKey);
  for (auto fault : {NativeFault::Cancel, NativeFault::Short}) {
    reachShelf();
    const char *scope = fault == NativeFault::Cancel ? "cancel" : "short";
    beginOnline(scope);
    if (const char *error = catalogController.selectNativeFixtureTitle(false)) nativeFailure(error);
    const int count = booksDir.getBookCount();
    nativeFault = fault;
    bool existed = false;
    std::string name;
    reason = catalogController.saveNativeFixtureTitle(name, existed);
    endOnline(scope);
    nativeFault = NativeFault::None;
    const char *kind = fault == NativeFault::Cancel ? ".cancel." : ".short.";
    if (!reason || !strstr(reason, kind) || existed || !name.empty() || !radioOff() ||
        NativeTunnel::active() || booksDir.getBookCount() != count || !fixtureImportClean())
      nativeFailure(reason ? reason : "native.fault.accepted");
    event("native-fault", "PASS", fault == NativeFault::Cancel ? "cancel" : "interruption");
  }
}

void qualifyNative() {
  if (!ownsDirectory() || !radioOff() || NativeTunnel::active()) bootFailure("native-entry");
  std::string revocationKey;
  const auto profile = receiveNativeProfile(false, &revocationKey);
  const bool diagnostic = probeRoute != ProbeRoute::None;
  if (deferNodeRevocation && (!fixtureAuthKey.empty() || !revocationKey.empty() || privateLoginDisplay))
    bootFailure("native-probe-enrollment");
  if (standaloneNodeRevocation) {
    if (!fixtureAuthKey.empty() || (revocationKey.empty() && !privateLoginDisplay))
      bootFailure("native-probe-enrollment");
    reachShelf();
    if (const char *reason = catalogController.selectNativeFixtureTitle(false)) nativeFailure(reason);
    const auto primary = NativeTunnel::snapshot();
    if (!wifi.verifyNativeFixtureEgress() || !primary.active || !primary.policyReady ||
        strnlen(primary.node, sizeof(primary.node)) != 16 || strspn(primary.node, "0123456789abcdef") != 16)
      nativeFailure("native.revoke.scope");
    event("node-primary", "PASS", primary.node);
    reachShelf();
    if (NativeTunnel::active() || !radioOff()) nativeFailure("native.revoke.radio");
    event("node-primary-off", "PASS", "radio-and-tunnel-off");
    std::string authorization;
    if (!line(authorization, 48, 10000) || authorization != std::string("NODE ") + runId + " " + primary.node)
      nativeFailure("native.revoke.scope");
    if (!qualifyNodeRevocation(profile, revocationKey)) nativeFailure("native.revoke.rejected");
    event("node-complete", "PASS", "radio-and-tunnel-off");
    returnToOwner();
  }
  if (diagnostic && (!fixtureAuthKey.empty() || !revocationKey.empty() || privateLoginDisplay))
    bootFailure("native-probe-enrollment");
  if (!diagnostic) nativeTransferFaults(profile, revocationKey);
  const unsigned first = probeRoute == ProbeRoute::RelayOnly ? 2 : 1;
  const unsigned last = diagnostic ? first : 10;
  for (unsigned cycle = first; cycle <= last; ++cycle) {
    char number[20];
    snprintf(number, sizeof(number), "%u", cycle);
    event("native-cycle", "PASS", number);
    reachShelf();
    beginOnline("native");
    if (const char *why = catalogController.selectNativeFixtureTitle(cycle == 2)) nativeFailure(why);
    if (!wifi.verifyNativeFixtureEgress()) nativeFailure("native.underlay");
    event("native-underlay", "PASS", "err-rte");
    if (cycle == 1 && !diagnostic) {
      onlineBenchWork(true);
      const auto *keyError = CatalogKeyQualification::check(profile, runId, [](const char *step, int code) {
        for (const char *known : {"catalog-key-create","catalog-key-before","catalog-key-rotate",
                                  "catalog-key-after","catalog-key-primary","catalog-key-delete"}) {
          if (step && !strcmp(known, step) && code >= 0 && code <= 599) {
            char value[8];
            snprintf(value, sizeof(value), "%d", code);
            event(known, "OBSERVED", value);
            break;
          }
        }
      });
      onlineBenchWork(false);
      event("native-key-revocation", "OBSERVED", keyError ? "unverified" : "revoked-original-works");
    }
    const auto before = NativeTunnel::snapshot();
    if (!before.active || !before.policyReady || strnlen(before.node, sizeof(before.node)) != 16 ||
        strspn(before.node, "0123456789abcdef") != 16) nativeFailure("native.node");
    event("native-node", "PASS", before.node);
    emitNativeCounters("native-before", before);
    bool existing = false;
    std::string name;
    if (const char *why = catalogController.saveNativeFixtureTitle(name, existing)) nativeFailure(why);
    endOnline("native");
    const auto after = NativeTunnel::snapshot();
    if (existing || strncmp(before.node, after.node, sizeof(before.node))) nativeFailure("native.fresh");
    emitNativeCounters("native-after", after);
    snprintf(number, sizeof(number), "%lu", static_cast<unsigned long>(after.minTaskStack));
    event("native-worker", "PASS", number);
    if (!radioOff() || NativeTunnel::active() || after.active) nativeFailure("native.teardown");
    event("native-off", "PASS", "radio-and-tunnel-off");
    measurements("native-stopped");
    if (name.size() < 6 || !name.ends_with(".epub") || name.find_first_of("/\\") != name.npos ||
        booksDir.findByFilename(name.c_str()) < 0) nativeFailure("native.index");
    const auto digest = Opds::fileDigest(path(("books/" + name).c_str()));
    if (digest != nativeBookDigest) nativeFailure("native.card.digest");
    event("native-card", "PASS", digest.c_str());
    if (cycle == 1 && !diagnostic) {
      const int count = booksDir.getBookCount();
      reachShelf();
      if (const char *why = catalogController.selectNativeFixtureTitle(false)) nativeFailure(why);
      std::string duplicate;
      bool already = false;
      const char *why = catalogController.saveNativeFixtureTitle(duplicate, already);
      if (!why || strcmp(why, "native.ui_already_imported") || !already || duplicate != name ||
          booksDir.getBookCount() != count || Opds::fileDigest(path(("books/" + name).c_str())) != digest)
        nativeFailure("native.duplicate");
      reachShelf();
      if (!radioOff() || NativeTunnel::active()) nativeFailure("native.duplicate.radio");
      event("native-duplicate", "PASS", digest.c_str());
    }
    if (cycle == 10) saveDownloadedPassage(name, digest, "native.rr");
    if (const char *why = ribbitDiscardFixtureDownload(name, digest)) nativeFailure(why);
  }
  if (diagnostic) {
    event("native-probe-complete", "PASS");
    returnToOwner();
  }
}

void qualifyKeyboardShift() {
  if (!ownsDirectory() || !radioOff()) bootFailure("keyshift-profile");
  reachShelf();
  tap(379,164); // Search
  tap(212,955); // full keyboard
  tap(142,407); // alphabet
  if (!booksDirController.showingKeyboard()) bootFailure("keyshift-view");
  auto glyphs = []() {
    std::array<uint32_t, 26> result{};
    const uint8_t *frame = screen.fixturePortraitPixels();
    if (!frame) return result;
    unsigned i = 0;
    int row = 0;
    for (int count : {10,9,7}) {
      for (int k = 0; k < count; ++k) {
        const int left = (758-count*68)/2 + k*68, top = 464 + row*76;
        uint32_t hash = 2166136261u;
        for (int x = left+15; x < left+49; ++x) {
          for (int y = top+10; y < top+58; ++y) {
            const uint8_t bit = (frame[x*128 + 127-y/8] >> (7-y%8)) & 1;
            hash = (hash ^ bit) * 16777619u;
          }
        }
        result[i++] = hash;
      }
      ++row;
    }
    return result;
  };
  const auto lower = glyphs();
  tap(60,727);
  const auto upper = glyphs();
  tap(60,727);
  if (lower != glyphs()) bootFailure("keyshift-restore");
  for (size_t i = 0; i < lower.size(); ++i) {
    if (!lower[i] || lower[i] == upper[i]) bootFailure("keyshift-letter");
  }
  event("keyshift-letters", "PASS", "26");
  returnToOwner();
}
