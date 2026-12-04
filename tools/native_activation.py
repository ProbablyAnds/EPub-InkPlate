"""Enable the qualified native catalog on the installed reader and restore its owner dispatcher."""
import json
import re

from native_profile import load_native_profile
from native_qualification import DIRECTIONS, FIXTURE, KNOWN_SHA256, REQUIRED_GATES, acquisition_route
from provision_catalog import send_draft


def qualification_evidence(offline, lan, live, runner, *, split=None):
    require = runner.require
    if live.get("native_owner_reference"):
        from native_owner_reference import verify_bindings
        from online_measurements import verify_suite
        verify_suite(lan, "lan", require, archived=True)
        verify_suite(live, "native", require, archived=True)
        verify_bindings(live, ("native", "nativesleep"), require)
    for report in (offline, lan):
        require(report.get("status") == "PASS" and report.get("owner_restored") is True and
                report.get("cleanup") == "PASS" and report.get("flash_verified") is True and
                report.get("app_sha256") == live["app_sha256"] and
                report.get("elf_sha256") == live["elf_sha256"],
                "activation-evidence", "physical suite did not pass on this installed image")
    require(offline.get("offline") == "PASS" and offline.get("keyboard_shift") == "PASS" and
            offline.get("sleep_and_controls") == "PASS" and offline.get("storage") == "PASS" and
            offline.get("capacity") == "PASS" and offline.get("touch_loop", {}).get("status") == "PASS" and
            offline.get("publisher_font", {}).get("status") == "PASS" and
            offline.get("interaction_checks", {}).get("status") == "PASS" and
            offline.get("owner_display_check", {}).get("status") == "PASS" and
            offline.get("idle_timers", {}).get("radio_off_after_wake") is True,
            "activation-offline", "complete offline qualification is required")
    hashes = lan.get("download_verification", {})
    require(lan.get("network") == "PASS" and lan.get("network_reconnects") == 10 and
            runner.NETWORK_CHECKS <= set(lan.get("catalog_assertions", {})) and
            bool(lan.get("browser_upload_checks")) and bool(lan.get("temporary_ap")) and
            re.fullmatch("[0-9a-f]{64}", hashes.get("fixture_sha256", "")) and
            hashes["fixture_sha256"] == hashes.get("card_after_reset_sha256") == hashes.get("card_before_reset_sha256"),
            "activation-lan", "complete LAN qualification is required")
    native = live.get("native_qualification", {})
    qualified="PASS" if split is None else "PENDING REVOCATION"
    require(live.get("native") == qualified and live.get("owner_restored") is True and
            live.get("flash_verified") is True and live.get("cleanup") == "PASS" and
            all(native.get("gates", {}).get(k) == ("DEFERRED" if split is not None and k=="node_revocation" else "PASS")
                for k in REQUIRED_GATES) and (split is None or
                split["core_run"]==live["run"] and split["primary_node"]==native.get("node") and
                split["outcome"]=="same-keys-rejected") and
            re.fullmatch("[0-9a-f]{16}", native.get("node", "")),
            "activation-native", "reader-owned native qualification is incomplete")
    return {"offline": "PASS", "network": "PASS", "touch_loop": "PASS",
            "offline_run": offline["run"], "lan_run": lan["run"]}


def activate(link, elf, args, runner):
    saved = getattr(args, "activate_qualified_native", None)
    split=None
    if saved:
        offline, lan, native = (json.loads(p.read_text()) for p in saved)
        revocation_source = getattr(args, "native_revocation_report", None)
        if revocation_source is None and "revocation_continuation" in native.get("native_qualification", {}):
            from revocation_continuation import archived_source_path
            receipt = native["native_qualification"]["revocation_continuation"]
            revocation_source = archived_source_path(saved[-1], receipt, runner.require)
        catalog_source = getattr(args, "catalog_key_evidence", None)
        if catalog_source is None and "catalog_key_evidence" in native.get("native_qualification", {}):
            from catalog_key_evidence import archived_manifest_path
            catalog_source = archived_manifest_path(saved[-1], native["native_qualification"]["catalog_key_evidence"], runner.require)
        split=check_saved_reports(link.report, (offline, lan, native), runner, revocation_source=revocation_source,
                            revocation_sha256=getattr(args, "native_revocation_sha256", None),
                            catalog_source=catalog_source, catalog_sha256=getattr(args,"catalog_key_evidence_sha256",None),
                            core_path=saved[-1],node_source=getattr(args,"native_node_receipt",None),
                            node_sha256=getattr(args,"native_node_receipt_sha256",None))
    else:
        offline, lan = (json.loads(p.read_text()) for p in args.activate_with)
        native = link.report
    evidence = qualification_evidence(offline, lan, native, runner,split=split)
    if split is not None: evidence["node_revocation"]=split
    if saved:
        evidence.update(native="PASS", native_run=native["run"])
    profile = load_native_profile(args.native_profile)
    context = next(e["value"] for e in link.trace if e["boot"] == "owner" and e["step"] == "owner-context")
    link.report["owner_activation"] = "IN PROGRESS"
    link.report["owner_restored"] = False
    try:
        link.boot("nativeapply", elf)
        link.ready()
        runner.require(link.wait("owner-context") == context, "activation-context", "owner passage changed")
        link.wait("native-activate", status="READY")
        link.send(native["native_qualification"]["node"])
        send_draft(link.s, profile.url.encode("ascii"), b"", profile.peer.encode("ascii"))
        link.wait("native-activate")
        link.wait("dispatcher", timeout=12)
    finally:
        link.boot("owner", elf)
        link.ready()
        runner.require(link.wait("owner-context") == context, "activation-context", "owner passage changed")
        link.wait("dispatcher", timeout=12)
        link.report["owner_restored"] = True
    link.report["owner_activation"] = "PASS"
    link.report["activation_evidence"] = evidence


def check_saved_reports(installed, reports, runner, *, revocation_source=None, revocation_sha256=None,
                        catalog_source=None, catalog_sha256=None,core_path=None,node_source=None,node_sha256=None):
    reference = installed.get("owner_reference", {})
    runner.require(reports[-1].get("native_owner_reference") == installed.get("native_owner_reference"),
                   "native-owner-reference", "upgrade activation must verify the same durable reader as the physical core")
    runner.require(installed.get("flash_verified") is True and installed.get("owner_restored") is True and
                   re.fullmatch(r"[0-9a-f]{24}", reference.get("reference_run", "")) and
                   re.fullmatch(r"[0-9a-f]{8}", reference.get("expected_context", "")),
                   "activation-reader", "verified installed app and pre-flash owner comparison are required")
    for prior in reports:
        owner = prior.get("owner_reference", {})
        runner.require(prior.get("app_sha256") == installed["app_sha256"] and
                       prior.get("elf_sha256") == installed["elf_sha256"] and prior.get("status") == "PASS" and
                       re.fullmatch(r"[0-9a-f]{24}", prior.get("run", "")) and owner.get("status") == "PASS" and
                       owner.get("reference_run") == reference["reference_run"] and
                       owner.get("expected_context") == reference["expected_context"],
                       "activation-reader", "completed reports must match the installed image and registered reader")
    native = reports[-1].get("native_qualification", {})
    split=None
    if reports[-1].get("native")=="PENDING REVOCATION" or node_source is not None:
        from node_qualification import paired,verified_file
        runner.require(node_source is not None and node_sha256 is not None and core_path is not None and
                       reports[-1].get("native")=="PENDING REVOCATION" and revocation_source is None and catalog_source is None,
                       "activation-native","separate core and scoped expiry must both be reverified")
        split=paired(core_path,node_source,node_sha256,installed,runner)
        runner.require(verified_file(core_path,split["core_sha256"],runner.require)==reports[-1] and
                       split["core_run"]==reports[-1]["run"] and split["primary_node"]==native.get("node"),
                       "activation-native","saved core does not match the scoped expiry")
    else:
        from revocation_continuation import verify_saved
        verify_saved(reports[-1], revocation_source, revocation_sha256, runner.require)
    from catalog_key_evidence import verify_saved as verify_catalog_key
    verify_catalog_key(reports[-1],catalog_source,catalog_sha256,runner.require)
    if any(e.get("boot")=="native" and e.get("step")=="native-key-revocation" and
           e.get("value")=="revoked-original-works" for e in reports[-1].get("events",[])):
        from native_qualification import catalog_http
        runner.require(native.get("catalog_http")==catalog_http(reports[-1]["events"],runner.require),
                       "catalog-key-http","stored HTTP credential proof differs from physical observations")
    check_acquisitions(reports[-1],runner.require)
    return split


def check_acquisitions(report,require):
    native=report["native_qualification"]
    cycles = native.get("cycles", [])
    require([c.get("cycle") for c in cycles] == list(range(1, 11)), "activation-native",
                   "ten observed acquisition cycles are required")
    size = FIXTURE.stat().st_size
    for cycle in cycles:
        deltas = [cycle.get("tunnel_bytes", {}).get(direction) for direction in DIRECTIONS]
        require(cycle.get("card_sha256") == KNOWN_SHA256 and cycle.get("radio_off") is True and
                       all(type(n) is int and 0 <= n < 2**64 for n in deltas), "activation-native",
                       "native card, radio or tunnel evidence is missing")
        route, _ = acquisition_route([0, 0, 0, 0], deltas, cycle["cycle"], size, require)
        forced = cycle["cycle"] == 2
        require(route == cycle.get("route") and cycle.get("relay_forced") is forced,
                       "activation-native", "saved route differs from observed tunnel counters")
    verification = native.get("download_verification", {})
    require(any(c["route"] == "direct" for c in cycles) and
                   verification.get("card_before_reset_sha256") == verification.get("card_after_reset_sha256") == KNOWN_SHA256 and
                   verification.get("library_reopen") == "same-passage-radio-off", "activation-native",
                   "direct acquisition and offline reopen must belong to this reader")
    frames = verification.get("passage_frames", {})
    source = frames.get("download-source", {})
    require(verification.get("offline_passage") == "PASS" and source == frames.get("download-restored") and
                   re.fullmatch(r"[0-9a-f]{64}", source.get("sha256", "")), "activation-native",
                   "matching pre-reset and post-reset display captures are required")
    from cold_reset import classify_physical, physical_observation
    reset_evidence = verification.get("cold_boot_evidence", {})
    if "software_control" in reset_evidence or "software_reset_control" in verification:
        require(verification.get("software_reset_control") == reset_evidence.get("software_control") and
                isinstance(reset_evidence.get("software_control"), dict), "activation-native",
                "unforced fallback evidence differs between phases")
        elf = report["elf_sha256"]
        last = -1
        for stage, step, status, value in (
                ("nativeprep", "preflight-complete", "PASS", "-"), ("nativeprep", "reset-ready", "READY", "-"),
                ("native", "identity", "PASS", elf), ("native", "download-save", "PASS", None),
                ("native", "reset-ready", "READY", "-"), ("nativeres", "identity", "PASS", elf)):
            indices = [i for i, row in enumerate(report["events"]) if
                       (row["boot"], row["step"], row["status"]) == (stage, step, status) and
                       (value is None or row["value"] == value)]
            require(len(indices) == 1 and last < indices[0], "activation-native",
                    "software control and physical reset must follow their own parked fixture operations")
            last = indices[0]
    result = classify_physical(reset_evidence, report["run"], report["elf_sha256"],
                               str(verification.get("isolated_sdk_reason")), require)
    require(result == verification.get("cold_reset"), "activation-native",
                   "saved cold-start outcome differs from the measured reset sequence")
    if reset_evidence.get("uart_capture", {}).get("release_parser") == 2:
        require(verification.get("physical_reset") == physical_observation(result), "activation-native",
                "measured hardware reset and reported ROM diagnosis differ")
