"""Private provisioning and exact-image release checks using synthetic profiles."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import flash_and_test as runner
from native_activation import check_saved_reports, qualification_evidence
from native_profile import load_native_profile
from native_qualification import CATALOG_HTTP, KNOWN_SHA256, REQUIRED_GATES
from private_login import show_login
from provision_catalog import send_draft


class ProvisionTests(unittest.TestCase):
    def test_private_profile_is_bounded_and_origin_pinned(self):
        profile = {"https_origin": "https://reader.example.test", "peer_ipv4": "100.77.8.9",
                   "opds_path": "/fixture/opaque"}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "profile"
            path.touch(mode=0o600)
            path.write_text(json.dumps(profile))
            loaded = load_native_profile(path)
            self.assertEqual(loaded.url, profile["https_origin"] + profile["opds_path"])
            self.assertNotIn("opaque", repr(loaded))
            for change in ({"opds_path": "//another.test/private"}, {"https_origin": "https://guest@reader.example.test"},
                           {"peer_ipv4": "192.168.0.1"}, {"opds_path": "/x\ny"}):
                path.write_text(json.dumps(profile | change))
                with self.assertRaisesRegex(ValueError, "^Invalid private catalog profile"):
                    load_native_profile(path)
            path.write_text(json.dumps(profile))
            path.chmod(0o644)
            with self.assertRaises(ValueError):
                load_native_profile(path)
            alias = Path(tmp) / "alias"
            alias.symlink_to(path)
            with self.assertRaises(OSError):
                load_native_profile(alias)

    def test_usb_draft_protocols(self):
        class Port:
            def read_until(self, *_): return next(self.frames)
            def write(self, payload): self.payload = payload
            def flush(self): pass
        for peer, protocol in ((b"", b"RR-CA1"), (b"100.80.1.2", b"RR-CA2")):
            with self.subTest(protocol=protocol):
                port = Port()
                port.frames = iter((protocol + b" READY aabbccdd\n", protocol + b" RECEIVED aabbccdd\n"))
                url, ca = b"https://reader.example.test/opaque", b""
                send_draft(port, url, ca, peer)
                header, payload = port.payload.split(b"\n", 1)
                self.assertEqual(header.split()[0:2], [protocol, b"aabbccdd"])
                self.assertEqual(header.split()[2:], [str(len(url)).encode(), b"0"] +
                                 ([str(len(peer)).encode()] if peer else []))
                self.assertEqual(payload, url + ca + peer)

    def test_login_rejects_other_destinations_without_opening_a_window(self):
        for address in (b"http://login.tailscale.com/a/abc", b"https://login.tailscale.com.evil.test/a/abc",
                        b"https://login.tailscale.com/a/abc?other=1"):
            with self.assertRaises(ValueError):
                show_login(address)

    def test_release_binds_every_gate_and_both_suite_digests(self):
        common = dict(status="PASS", owner_restored=True, flash_verified=True, cleanup="PASS",
                      app_sha256="a" * 64, elf_sha256="b" * 64, run="c" * 24)
        offline = dict(common, offline="PASS", keyboard_shift="PASS", sleep_and_controls="PASS",
                       storage="PASS", capacity="PASS", idle_timers={"radio_off_after_wake": True})
        for k in ("touch_loop", "publisher_font", "interaction_checks", "owner_display_check"):
            offline[k] = {"status": "PASS"}
        lan = dict(common, network="PASS", network_reconnects=10, catalog_assertions=dict.fromkeys(runner.NETWORK_CHECKS),
                   browser_upload_checks=[1], temporary_ap="verified", download_verification=dict.fromkeys(
                       ("fixture_sha256", "card_after_reset_sha256", "card_before_reset_sha256"), "d" * 64))
        live = dict(common, native="PASS", native_qualification={"node": "a" * 16, "gates": dict.fromkeys(REQUIRED_GATES, "PASS")})
        self.assertEqual(qualification_evidence(offline, lan, live, runner)["network"], "PASS")
        for record, key, bad in ((offline, "app_sha256", "e" * 64), (lan, "elf_sha256", "e" * 64),
                                 (lan, "network_reconnects", 1), (live["native_qualification"]["gates"], "derp", "BLOCKED")):
            prior = record[key]
            record[key] = bad
            with self.assertRaises(runner.Failure):
                qualification_evidence(offline, lan, live, runner)
            record[key] = prior

    def test_deferred_activation_requires_same_reader_and_recorded_acquisitions(self):
        reference = dict(status="PASS", expected_context="12345678", reference_run="c" * 24)
        installed = dict(app_sha256="a" * 64, elf_sha256="b" * 64, flash_verified=True,
                         owner_restored=True, owner_reference=reference)
        common = dict(installed, status="PASS", run="d" * 24)
        cycles = []
        for number in range(1, 11):
            forced = number == 2
            deltas = dict(direct_tx=0, direct_rx=0, derp_tx=34, derp_rx=5000) if forced else dict(
                direct_tx=34, direct_rx=5000, derp_tx=0, derp_rx=0)
            cycles.append(dict(cycle=number, relay_forced=forced, radio_off=True, card_sha256=KNOWN_SHA256,
                               route="derp" if forced else "direct", tunnel_bytes=deltas))
        trace = dict(source_run=common["run"], matched_run=common["run"], source_elf=common["elf_sha256"],
                     matched_elf=common["elf_sha256"], park_to_en_us=4_150_000, en_hold_us=151_000,
                     events=[dict(event="sdk", reason=1, after_en_us=2_515_110),
                             dict(event="wait", after_en_us=2_515_170)])
        page = dict(page="1,0,abcdef12", fnv1a="abcdef12", sha256="e" * 64)
        book = dict(card_before_reset_sha256=KNOWN_SHA256, card_after_reset_sha256=KNOWN_SHA256,
                    library_reopen="same-passage-radio-off", offline_passage="PASS", isolated_sdk_reason=1,
                    cold_reset="power-on", cold_boot_evidence=trace,
                    passage_frames={"download-source": page, "download-restored": page})
        native = dict(common, native_qualification=dict(cycles=cycles, download_verification=book))
        primary, disposable = "1" * 16, "2" * 16
        def metric(ms):
            return "1,1,1,1,1,1,1," + str(ms)
        phases = [("identity","PASS",common["elf_sha256"]),("native-params","READY","-"),("native-map","METRIC",metric(5)),
                  ("native-map-node","OBSERVED",primary),("native-tls-start","METRIC",metric(6)),
                  ("native-tls-rejected","METRIC",metric(7)),("native-fault","PASS","bad-certificate"),
                  ("native-tls-start","METRIC",metric(8)),("native-tls","METRIC",metric(9)),("revoke-node","OBSERVED",disposable),
                  ("revoke-before","OBSERVED","0,0,0,0"),("revoke-after","OBSERVED","4,8,0,0"),
                  ("revoke-result","OBSERVED","same-keys-rejected"),("native-key-revocation","OBSERVED","revoked-original-works")]
        native["events"] = [dict(boot="native",step=k,status=s,value=v) for k,s,v in phases]
        native["resources"] = [dict(boot="native",native_cycle=0,sample=k,boot_ms=int(v.split(",")[-1]),
                                    node_fingerprint=primary) for k,s,v in phases if s=="METRIC"]
        native["native_qualification"].update(node=primary,revocation_test=dict(node=disposable,before=[0,0,0,0],
            after=[4,8,0,0],tunnel_bytes=dict(direct_tx=4,direct_rx=8,derp_tx=0,derp_rx=0),outcome="same-keys-rejected"))
        native["events"][-1:-1]=[dict(boot="native",step=s,status="OBSERVED",value=str(codes[0])) for s,codes in CATALOG_HTTP.items()]
        native["native_qualification"]["catalog_http"]={s:codes[0] for s,codes in CATALOG_HTTP.items()}
        reports = [common, common, native]
        check_saved_reports(installed, reports, runner)
        for record, key, bad in ((native, "elf_sha256", "0" * 64), (native, "owner_reference", reference | {"expected_context": "00000000"}),
                                 (cycles[1], "route", "mixed"), (cycles[2], "card_sha256", "0" * 64),
                                 (book, "library_reopen", "absent"), (book, "cold_reset", "external"),
                                 (book, "isolated_sdk_reason", 7), (book, "passage_frames", {"download-source": page}),
                                 (native["native_qualification"], "cycles", cycles[:1])):
            with self.subTest(key=key):
                previous = record[key]
                record[key] = bad
                with self.assertRaises(runner.Failure):
                    check_saved_reports(installed, reports, runner)
                record[key] = previous
