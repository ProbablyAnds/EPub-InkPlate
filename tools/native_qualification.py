"""Physical reader-owned catalog qualification. Persist only typed observations."""
import ipaddress
import os
from pathlib import Path
import re
import stat
import time

from native_profile import load_native_profile


FIXTURE = Path(__file__).resolve().parents[1] / "test/fixtures/minimal.epub"
KNOWN_SHA256 = "48f332ccdea6ca5fd20521f6862bd74f7968123069454b4420a8a8831d5d182a"
DIRECTIONS = ("direct_tx", "direct_rx", "derp_tx", "derp_rx")
RESOURCE_SAMPLES = {"ready-resources", "native-station", "native-map", "native-http-ready", "native-tcp-ready",
                    "native-tls-start", "native-tls-rejected", "native-tls", "native-body",
                    "native-validate", "native-index", "native-stopped", "preflight-challenge"}
REQUIRED_GATES = {"direct", "derp", "ten_cycles", "offline_resume", "resources", "underlay",
                  "teardown", "cancel", "interruption_retry", "duplicate", "bad_certificate",
                  "expired_challenge", "node_revocation", "catalog_revocation", "sleep"}
PUBLIC_RESULTS = {"-", "err-rte", "bad-certificate", "cancel", "interruption", "enrollment-unverified",
                  "catalog-unverified", "expiry-unverified", "same-keys-rejected", "revoked-original-works",
                  "unverified", "radio-and-tunnel-off", "power-on", "external", "same-passage-radio-off",
                  "timer-radio-off", "reader-ttl-expired-radio-off", "real-challenge-cancel-radio-off","deferred"}
CATALOG_HTTP = {"catalog-key-create":(200,), "catalog-key-before":(200,), "catalog-key-rotate":(200,),
                "catalog-key-after":(401,), "catalog-key-primary":(200,), "catalog-key-delete":(200,204)}


def catalog_http(events, require):
    observed=[e for e in events if e["boot"]=="native" and e["step"] in CATALOG_HTTP]
    require([e["step"] for e in observed]==list(CATALOG_HTTP) and
            all(e["status"]=="OBSERVED" and e["value"] in {str(code) for code in CATALOG_HTTP[e["step"]]}
                for e in observed), "catalog-key-http", "physical catalog rotation, denial, primary access or deletion unverified")
    return {e["step"]:int(e["value"]) for e in observed}


def public_observation(name, outcome, value, expected, require):
    """Keep malformed USB events from copying credential text into saved output."""
    require(outcome in {"PASS", "READY", "OBSERVED", "METRIC", "FAIL", "BLOCKED"},
            "native-protocol", "invalid private event status")
    observations = {"revoke-node", "revoke-before", "revoke-after", "download-resume-sha256",
                    "native-map-stack", "native-map-node", "native-path", "native-owner-bound"}
    if name in CATALOG_HTTP:
        require(outcome=="OBSERVED" and re.fullmatch("[0-5]?[0-9]{1,2}",value),
                "catalog-key-http","invalid public HTTP observation")
        return name,value
    if outcome in ("FAIL", "BLOCKED"):
        if name != expected and name not in {"native-operation", "identity", "board-identity", "platform-card",
                "touch-driver", "touch-ready", "native-entry", "native-clock", "native-station", "native-profile",
                "native-params", "native-sleep-radio", "native-sleep-profile", "native-sleep-returned",
                "native-cold-reset", "native-shelf-search", "native-shelf-detail", "native-shelf-passage"}:
            name = "native-device"
        # Firmware diagnostics contain fixed identifiers and numeric SDK/TLS codes.
        words = {"native", "preflight", "native-failed", "control", "dns", "tcp", "tls", "http2", "noise",
                 "endpoint", "discovery", "map", "network", "registration", "tag", "peer", "filter", "timeout",
                 "memory", "clock", "rejected", "still", "draining", "no", "challenge", "outcome", "radio",
                 "badca", "accepted", "setup", "fault", "fresh", "cleanup", "scope", "file", "receipt", "index",
                 "teardown", "sleep", "connection", "revoke", "duplicate", "card", "digest", "node", "underlay",
                 "profile", "restore", "ui_entry", "ui_profile", "ui_online", "ui_route", "ui_verify", "ui_browse",
                 "ui_missing", "ui_next", "ui_ambiguous", "ui_publication", "ui_detail", "ui_download",
                 "ui_already_imported", "ui_receipt_library", "ui_library_return", "unavailable", "heap",
                 "epub", "certificate", "connect", "enrollment", "auth", "cancel", "short", "denied", "limit",
                 "response", "format", "lan_route", "wifi_netif", "wifi_loop", "wifi_iface", "wifi_init",
                 "wifi_storage", "wifi_events", "wifi_start", "wifi_associate", "wifi_dhcp", "wifi_route",
                 "wifi_native_egress", "wifi_auth", "wifi_profile", "wifi_tunnel_busy", "peer_absent", "policy_changed",
                 "relay_map", "relay_dial", "relay_tls", "relay_auth", "wg_handshake", "socket_create", "bind_interface",
                 "bind_source", "socket_mode", "tcp_connect", "tcp_timeout", "http_init", "http_host", "http_open",
                 "peer_open", "peer_timeout", "tls_setup", "trust_setup", "tls_handshake", "tls_timeout"}
        if value != "-" and not all(part in words or re.fullmatch(r"[hetsf]-?[a-f0-9]{1,8}", part)
                                    for part in value.split(".")):
            value = "device-assertion"
        return name, value
    require(name == expected or (outcome == "METRIC" and name in RESOURCE_SAMPLES) or
            (outcome == "OBSERVED" and name in observations),
            "native-protocol", "unexpected event in private session")
    require(value in PUBLIC_RESULTS or re.fullmatch(r"[0-9a-f]{1,64}(?:,[0-9a-f]{1,20}){0,7}", value),
            "native-protocol", "unexpected data in private event")
    if name == "native-path":
        require(re.fullmatch(r"[0-9a-f]{1,8},[0-9a-f]{1,8},[0-4],[0-9a-f]{1,8}", value),
                "native-path", "invalid native peer diagnostics")
    if name == "native-map-stack":
        require(re.fullmatch("[0-9]{1,7}", value), "native-map-stack", "invalid native worker measurement")
    if name == "native-map-node":
        require(re.fullmatch("(?!0{16}$)[0-9a-f]{16}", value), name, "invalid control-map fingerprint")
    if name == "native-reset-cause":
        require(outcome == "OBSERVED" and re.fullmatch("[0-9]{1,2}", value),
                "native-cold-reset", "invalid isolated SDK reset observation")
    return name, value


def counters(value, require):
    require(re.fullmatch(r"[0-9]{1,20}(?:,[0-9]{1,20}){3}", value), "native-counters",
            "malformed directional counters")
    numbers = [int(part) for part in value.split(",")]
    require(all(n < 2**64 for n in numbers), "native-counters", "directional counter out of range")
    return numbers


def acquisition_route(before, after, cycle, size, require):
    delta = [end - start for start, end in zip(before, after, strict=True)]
    require(all(n >= 0 for n in delta), "native-counters", "acquisition counters reset during the transfer")
    dt, dr, rt, rr = delta
    require(dt + rt > 0 and dr + rr >= size, "native-counters", "insufficient reader-owned transfer bytes")
    route = "direct" if not (rt or rr) else "derp" if not (dt or dr) else "mixed"
    require(cycle != 2 or route == "derp", "native-route", "forced relay acquisition contained direct traffic")
    return route, dict(zip(DIRECTIONS, delta))


def observe_revocation(result, step, value, require):
    record = result.setdefault("revocation_test", {})
    key = step.removeprefix("revoke-")
    require(key not in record, "revoke-evidence", "duplicate disposable-node observation")
    if key == "node":
        require(re.fullmatch(r"(?!0{16}$)[a-f0-9]{16}", value), "revoke-node",
                "invalid disposable node fingerprint")
        record[key] = value
    else:
        record[key] = counters(value, require)


def read_auth_key(path):
    if path is None:
        return "-"
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), "rb") as key_file:
        info = os.fstat(key_file.fileno())
        if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077
                or info.st_size > 257):
            raise ValueError("Use an owner-only scoped enrollment file")
        key = key_file.read(257).strip()
    if not re.fullmatch(rb"tskey-auth-[A-Za-z0-9_-]{1,148}", key):
        raise ValueError("Invalid scoped enrollment file")
    return key.decode("ascii")


def private_login(link, length, require):
    require(getattr(link, "private_login_display", False) and
            (link.stage == "native" or (link.stage == "nativenode" and getattr(link,"node_authorized",False))) and
            re.fullmatch(r"[1-9][0-9]{1,2}", length) and 30 < int(length) <= 320,
            "native-login", "unexpected private display request")
    from private_login import show_login
    link.send("PRIVATE " + link.run)
    prefix = f"RRPRIVATE {link.run} ".encode()
    deadline = time.monotonic() + 7
    while time.monotonic() < deadline:
        try:
            line = link.s.read_until(b"\n", 512)
        except OSError:
            link.disconnected = True
            require(False, "native-login", "registered USB connection lost during private display exchange")
        if not line.startswith(prefix): continue
        value = line[len(prefix):].removesuffix(b"\n")
        require(len(value) == int(length) and
                re.fullmatch(rb"https://login\.tailscale\.com/a/[A-Za-z0-9_-]+", value),
                "native-login", "invalid private challenge frame")
        try:
            show_login(value)
            display = "desktop and reader"
        except Exception:
            # The same challenge has already been supplied to the local reader
            # renderer. Keep its deadline alive when a desktop launcher fails.
            display = "reader"
        link.report.setdefault("private_approval_displays", []).append(display)
        if link.live:
            print(f"Private reader approval ready on the {display}", flush=True)
        return
    require(False, "native-login", "private challenge frame timed out")


def inputs(args, runner):
    require = runner.require
    profile = load_native_profile(args.native_profile)
    nas = ipaddress.IPv4Address(args.nas_lan_address)
    require(any(nas in ipaddress.IPv4Network(network) for network in
                ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "169.254.0.0/16")),
            "native-egress", "expected the registered NAS LAN IPv4")
    station = runner.load_station(args.travel_station)
    return profile, nas, station


def send_travel_params(link, args, runner):
    profile, nas, station = inputs(args, runner)
    link.wait("preflight-params", status="READY")
    from native_owner_reference import send_binding
    send_binding(link)
    for value in (str(int(time.time())), profile.peer, str(nas),
                  station.get("ssid", "").encode().hex() or "-",
                  station.get("password", "").encode().hex() or "-"):
        link.send(value)


def qualify_preflight(link, elf, args, runner):
    evidence = {"status": "IN PROGRESS", "scenarios": [], "ephemeral_reader_keys": True}
    link.report["native_preflight"] = evidence
    link.overall += 650
    link.boot("nativeprep", elf)
    link.ready()
    send_travel_params(link, args, runner)
    for outcome in ("real-challenge-cancel-radio-off", "reader-ttl-expired-radio-off"):
        runner.require(link.wait("preflight-underlay") == "err-rte", "preflight-underlay",
                       "native underlay failed to deny NAS LAN destination")
        runner.require(link.wait("preflight-result", timeout=300) == outcome, "preflight-result",
                       "challenge lifecycle or radio teardown unverified")
        evidence["scenarios"].append(outcome)
    link.wait("preflight-complete")
    evidence.update(status="PASS", expiry="reader fixture deadline, 1000 ms")


def qualify(link, elf, args, runner):
    require = runner.require
    diagnostic = getattr(args, "native_probe", None)
    deferred = getattr(args,"defer_node_revocation",False)
    link.defer_node_revocation=deferred
    profile, nas, station = inputs(args, runner)
    binding = None
    if getattr(args, "catalog_binding_file", None):
        from catalog_key_evidence import credential_binding
        binding = credential_binding(args.catalog_binding_file, profile.origin, profile.peer, profile.url)
    auth_key = "-" if diagnostic else read_auth_key(args.native_auth_key_file)
    revocation_key = "-" if diagnostic else read_auth_key(args.native_revocation_key_file)
    require(auth_key == "-" or auth_key != revocation_key, "native-credentials",
            "disposable expiry and persistent reader require separate enrollment keys")
    fixture = FIXTURE.read_bytes()
    require(runner.sha(fixture) == KNOWN_SHA256, "native-fixture", "qualification source fixture changed")
    result = {"gates": {}, "cycles": [], "download_verification": {"fixture_sha256": KNOWN_SHA256}}
    if diagnostic:
        link.report["native_route_probe"] = result
        result.update(requested=diagnostic, status="IN PROGRESS")
    else:
        link.report["native_qualification"] = result
        link.report["native"] = "IN PROGRESS"
    gates = result["gates"]
    catalog_proof = None
    if getattr(args, "catalog_key_evidence", None):
        from catalog_key_evidence import catalog_proof as validate_catalog_evidence
        catalog_proof = validate_catalog_evidence(args.catalog_key_evidence,args.catalog_key_evidence_sha256,
                                                  link.report,binding,require)
        result["catalog_credential_binding"] = binding
    prior_revocation = None
    if getattr(args, "native_revocation_report", None):
        from revocation_continuation import load_source
        prior_revocation = load_source(args.native_revocation_report, args.native_revocation_sha256, link.report, require)
    if link.report.get("native_preflight", {}).get("status") == "PASS":
        gates["expired_challenge"] = "PASS"
    link.overall += 650 if diagnostic else 3600
    link.private_login_display = not diagnostic and args.private_login_display
    link.boot({"automatic": "nativeauto", "revoked": "nativeauto", "derp": "nativederp"}.get(diagnostic, "native"), elf)
    link.ready()
    link.wait("native-params", status="READY")
    from native_owner_reference import send_binding
    send_binding(link)
    try:
        for value in (str(int(time.time())), profile.url, profile.peer, str(nas),
                      station.get("ssid", "").encode().hex() or "-",
                      station.get("password", "").encode().hex() or "-", auth_key, revocation_key,
                      "1" if link.private_login_display else "0"):
            link.send(value)
    finally:
        del profile, station, auth_key, revocation_key
    for case in (() if diagnostic else ("bad-certificate", "cancel", "interruption")):
        require(link.wait("native-fault", timeout=600) == case, "native-fault", "missing fixture fault")
        if case == "bad-certificate":
            gates["bad_certificate"] = "PASS"
            outcome = link.wait("revoke-result", status="OBSERVED", timeout=600)
            revoke = result.setdefault("revocation_test", {})
            revoke["outcome"] = outcome
            if deferred:
                require(outcome=="deferred" and set(revoke)=={"outcome"},"revoke-evidence",
                        "reader did not defer the disposable enrollment")
                gates["node_revocation"]="DEFERRED"
            elif outcome == "same-keys-rejected":
                require({"node", "before", "after"} <= revoke.keys(), "revoke-evidence",
                        "missing real disposable-node traffic or identity")
                _, delta = acquisition_route(revoke["before"], revoke["after"], 0, 1, require)
                revoke["tunnel_bytes"] = delta
            else:
                require(outcome in ("enrollment-unverified", "catalog-unverified", "expiry-unverified"),
                        "revoke-evidence", "unexpected disposable-node result")
                gates["node_revocation"] = "BLOCKED"
        if case == "cancel": gates["cancel"] = "PASS"
    cycles = range(1, 11)
    if diagnostic:
        cycles = (2 if diagnostic == "derp" else 1,)
    for cycle in cycles:
        require(link.wait("native-cycle") == str(cycle), "native-cycle", "unexpected acquisition cycle")
        link.native_cycle = cycle
        try:
            underlay = link.wait("native-underlay", timeout=600)
        except runner.Failure as fault:
            from catalog_key_evidence import UNAUTHORIZED, rejected
            if not (diagnostic == "revoked" and fault.step == "native-operation" and fault.status == "FAIL" and
                    fault.reason == UNAUTHORIZED):
                raise
            result["node"] = rejected(link.report,require,require_inventory=False)
            seen = time.time_ns()
            # The unchanged storage fixture adds, removes and counts its own third
            # title, then physically scans the card for exactly the original two.
            link.boot("storage",elf)
            link.ready()
            link.wait("storage-ui",timeout=150)
            require(link.wait("display-mode-cycles",timeout=150)=="1,4","display-mode-cycles","incomplete storage fixture")
            link.wait("display-ui",timeout=120)
            result.update(storage_after_rejection="two-original-books-radio-off",status="PASS")
            result["catalog_credential"] = dict(binding=binding,outcome="http-401-verified",observed_unix_ns=seen)
            return
        require(underlay == "err-rte", "native-underlay", "Wi-Fi interface failed to deny the NAS LAN route")
        if cycle == 1 and not diagnostic:
            key_result = link.wait("native-key-revocation", status="OBSERVED", timeout=240)
            result["embedded_catalog_revocation"] = key_result
            if key_result == "revoked-original-works":
                result["catalog_http"]=catalog_http(link.report["events"],require)
                gates["catalog_revocation"] = "PASS"
            else:
                require(key_result == "unverified", "native-key-revocation", "invalid revocation evidence")
                gates["catalog_revocation"] = "BLOCKED"
        node = link.wait("native-node")
        require(re.fullmatch(r"(?!0{16}$)[a-f0-9]{16}", node) and result.setdefault("node", node) == node,
                "native-node", "reader-owned node fingerprint missing or changed")
        if "native_owner_reference" in link.report:
            stage = link.report.get("native_owner_boots", {}).get(link.stage, {})
            require(node == stage.get("node") == link.report["native_owner_reference"]["node"],
                    "native-owner-reference", "acquisition did not use the verified existing reader identity")
        if catalog_proof and cycle==1 and result["embedded_catalog_revocation"]=="unverified":
            require(catalog_proof["primary_node"]==node,"catalog-key-evidence","live reader differs from catalog key receipts")
            result["catalog_key_evidence"]=catalog_proof
            gates["catalog_revocation"]="PASS"
        if cycle == 1 and not diagnostic and result["revocation_test"]["outcome"] == "same-keys-rejected":
            require(result["revocation_test"]["node"] != node, "revoke-node",
                    "disposable expiry and handoff identity coincide")
            gates["node_revocation"] = "PASS"
        elif cycle == 1 and prior_revocation and result["revocation_test"]["outcome"] == "enrollment-unverified":
            from revocation_continuation import verify_repeat
            verify_repeat(link.report, node, prior_revocation, require)
            result["revocation_continuation"] = prior_revocation
            gates["node_revocation"] = "PASS"
        before = counters(link.wait("native-before"), require)
        after = counters(link.wait("native-after", timeout=240), require)
        route, delta = acquisition_route(before, after, cycle, len(fixture), require)
        worker = link.wait("native-worker")
        require(worker.isdecimal() and int(worker) > 0, "native-worker", "tunnel task stack sample missing")
        require(link.wait("native-off") == "radio-and-tunnel-off", "native-off", "teardown not observed")
        digest = link.wait("native-card")
        require(digest == KNOWN_SHA256, "native-card", "card bytes differ from registered fixture")
        samples = [r for r in link.report.get("resources", []) if r.get("native_cycle") == cycle]
        if prior_revocation or deferred:
            require(any(s["sample"] == "native-map" and s.get("node_fingerprint") == node for s in samples),
                    "native-map-node", "live acquisition has no corresponding mapped reader identity")
        required = {"native-station", "native-map", "native-tls", "native-body", "native-validate",
                    "native-index", "native-stopped"}
        require(required <= {s["sample"] for s in samples} and all(
            all(s[field] > 0 for field in ("internal_low_water", "internal_largest", "psram_low_water",
                                           "psram_largest", "stack_low_water"))
            for s in samples), "native-resources", "missing combined load or teardown measurement")
        result["cycles"].append(dict(cycle=cycle, route=route, tunnel_bytes=delta, card_sha256=digest,
                                     relay_forced=(cycle == 2), worker_stack_low_water_bytes=int(worker),
                                     radio_off=True))
        if diagnostic:
            require(any(s["sample"] == "native-map" and s.get("node_fingerprint") == node for s in samples),
                    "native-map-node", "EPUB acquisition has no corresponding observed control-map identity")
            link.wait("native-probe-complete")
            require(diagnostic != "revoked", "native-revoked", "the challenged credential completed a fresh EPUB acquisition")
            result["download_verification"]["card_sha256"] = digest
            if binding:
                result["catalog_credential"]=dict(binding=binding,outcome="fresh-epub",observed_unix_ns=time.time_ns())
            if getattr(args, "online_ux_checks", False) or "native_owner_reference" in link.report or link.report.get("online_journeys"):
                from online_measurements import verify_suite
                verify_suite(link.report, "probe", require)
            if "native_owner_reference" in link.report:
                from native_owner_reference import verify_bindings
                verify_bindings(link.report, (link.stage,), require)
            result["status"] = "PASS"
            return
        if cycle != 2 and route == "direct":
            gates["direct"] = "PASS"
        if cycle == 1:
            gates["interruption_retry"] = "PASS"
            require(link.wait("native-duplicate", timeout=240) == digest, "native-duplicate",
                    "repeat acquisition changed the saved edition")
            gates["duplicate"] = "PASS"
        if cycle == 2: gates["derp"] = "PASS"
    if "direct" not in gates:
        gates["direct"] = "BLOCKED"
        result["direct_unavailable"] = "No exclusively direct EPUB acquisition in nine automatic connections"
    for gate in ("ten_cycles", "resources", "teardown", "underlay"): gates[gate] = "PASS"
    verification = result["download_verification"]
    verification["card_before_reset_sha256"] = result["cycles"][-1]["card_sha256"]
    saved = link.wait("download-save")
    runner.record_download_frame(link, "download-source", saved)
    link.boot("nativeres", elf)
    link.ready()
    reset = link.wait("native-reset-cause", status="OBSERVED")
    verification["isolated_sdk_reason"] = int(reset)
    require(link.wait("native-shelf-reopen") == "same-passage-radio-off", "native-shelf-reopen",
            "offline Library selection did not reopen the cold-start passage")
    verification["library_reopen"] = "same-passage-radio-off"
    restored = link.wait("download-resume")
    runner.record_download_frame(link, "download-restored", restored)
    runner.verify_download_frames(link, saved, restored)
    require(verification.get("card_after_reset_sha256") == KNOWN_SHA256 and
            set(verification.get("passage_frames", {})) == {"download-source", "download-restored"},
            "native-resume", "missing independently verified post-reset card bytes or passage pixels")
    verification["offline_passage"] = "PASS"
    from cold_reset import classify_physical, physical_observation
    evidence = verification.get("cold_boot_evidence", {})
    require(link.hardware_reset_sent, "native-cold-reset", "registered external EN pulse missing")
    verification["cold_reset"] = classify_physical(evidence, link.run, elf, reset, require)
    verification["physical_reset"] = physical_observation(verification["cold_reset"])
    gates["offline_resume"] = "PASS"
    link.boot("nativesleep", elf)
    link.ready()
    send_travel_params(link, args, runner)
    require(link.wait("native-sleep-live", timeout=240) == result["node"], "native-sleep-live",
            "sleep check did not start from the same active reader peer")
    require(link.wait("native-sleep-quiet") == "radio-and-tunnel-off", "native-sleep-quiet",
            "teardown missing before deep sleep")
    link.boot("nativewake", elf, reset=False)
    link.ready()
    require(link.wait("native-sleep-wake") == "timer-radio-off", "native-sleep-wake",
            "missing real timer wake or unexpected radio activity")
    gates["sleep"] = "PASS"
    if "native_owner_reference" in link.report:
        from native_owner_reference import verify_bindings
        verify_bindings(link.report, ("native", "nativesleep"), require)
    if getattr(args, "online_ux_checks", False) or "native_owner_reference" in link.report or link.report.get("online_journeys"):
        from online_measurements import verify_suite
        verify_suite(link.report, "native", require)
    missing = sorted(REQUIRED_GATES - {gate for gate in gates if gates[gate] == "PASS"})
    if deferred and missing==["node_revocation"] and gates.get("node_revocation")=="DEFERRED":
        result["outstanding_gates"]=missing
        result["core_completed_unix_ns"]=time.time_ns()
        link.report["native"]="PENDING REVOCATION"
        return
    if missing:
        result["outstanding_gates"] = missing
        raise runner.Failure("native-gates", "Unverified physical checks: " + ", ".join(missing), "BLOCKED")
    link.report["native"] = "PASS"
