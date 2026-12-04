import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import flash_and_test as runner
import native_qualification as native


class FixtureLink:
    """Exercises the public runner protocol without a port or a real profile."""
    def __init__(self, changed=None):
        self.report = {"events": [], "resources": []}
        self.sent = []
        self.run = "a" * 24
        self.overall = 0
        self.stage = ""
        self.cycle = 0
        self.fault = 0
        self.preflight = 0
        self.changed = changed or {}
        self.hardware_reset_sent = True

    def send(self, value):
        self.sent.append((self.stage, value))

    def boot(self, stage, elf, reset=None):
        self.stage = stage
        if stage == "nativederp":
            self.cycle = 1
        self.hardware_reset_sent = reset is not False
        if stage == "nativeres":
            self.report["native_qualification"]["download_verification"]["cold_boot_evidence"] = {
                "source_run": self.run, "matched_run": self.run, "source_elf": elf, "matched_elf": elf,
                "park_to_en_us": 4_000_000, "en_hold_us": 150_000, "events": [
                    {"event":"sdk","reason":1,"after_en_us":2_200_001},{"event":"wait","after_en_us":2_200_100}]}
        self.frames = SimpleNamespace(passage_bodies={label: {"fnv1a": "1862a91d", "sha256": "c" * 64}
                                                       for label in ("download-source", "download-restored")})

    def ready(self):
        pass

    def wait(self, step, **kwargs):
        if step in self.changed:
            return self.changed[step]
        if step == "preflight-result":
            self.preflight += 1
            return ("real-challenge-cancel-radio-off", "reader-ttl-expired-radio-off")[self.preflight - 1]
        if step == "native-fault":
            self.fault += 1
            return ("bad-certificate", "cancel", "interruption")[self.fault - 1]
        if step == "native-cycle":
            self.cycle += 1
            return str(self.cycle)
        if step == "revoke-result":
            if getattr(self,"defer_node_revocation",False): return "deferred"
            record = self.report["native_qualification"]
            for name, value in (("node", "a123456789abcdef"), ("before","10,20,0,0"), ("after","210,4020,0,0")):
                native.observe_revocation(record, "revoke-"+name, value, runner.require)
            return "same-keys-rejected"
        if step=="native-key-revocation":
            self.report["events"].extend(dict(boot="native",step=s,status="OBSERVED",value=str(codes[0]))
                                          for s,codes in native.CATALOG_HTTP.items())
            return "revoked-original-works"
        if step == "native-after":
            self.report["resources"].extend(dict(sample=sample, native_cycle=self.cycle, node_fingerprint="0123456789abcdef",
                internal_low_water=1024, internal_largest=1024, psram_low_water=1024,
                psram_largest=1024, stack_low_water=1024)
                for sample in ("native-station", "native-map", "native-tls", "native-body",
                               "native-validate", "native-index", "native-stopped"))
            return "100,100,200,3000" if self.cycle == 2 else "200,3000,100,100"
        if step == "download-resume":
            self.report["native_qualification"]["download_verification"]["card_after_reset_sha256"] = native.KNOWN_SHA256
        fields = {"preflight-params": "-", "preflight-complete": "-", "preflight-underlay": "err-rte",
                  "native-params": "-", "native-underlay": "err-rte", "native-probe-complete": "-",
                  "native-key-revocation": "revoked-original-works",
                  "native-node": "0123456789abcdef", "native-before": "100,100,100,100", "native-worker": "1024",
                  "native-off": "radio-and-tunnel-off", "native-card": native.KNOWN_SHA256,
                  "native-duplicate": native.KNOWN_SHA256, "native-reset-cause": "1",
                  "native-shelf-reopen": "same-passage-radio-off",
                  "download-save": "1,0,1862a91d", "download-resume": "1,0,1862a91d",
                  "native-sleep-live": "0123456789abcdef", "native-sleep-quiet": "radio-and-tunnel-off",
                  "native-sleep-wake": "timer-radio-off"}
        return fields[step]


class NativeQualification(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.profile = Path(self.folder.name) / "profile"
        self.profile.write_text(json.dumps(dict(https_origin="https://catalog.test", peer_ipv4="100.64.9.99",
                                                opds_path="/sample-only-test-path")))
        self.profile.chmod(0o600)
        self.args = SimpleNamespace(native_profile=self.profile, nas_lan_address="192.168.2.19",
                                    travel_station=None, native_auth_key_file=None, native_revocation_key_file=None,
                                    private_login_display=False)

    def test_preflight_never_sends_opds_or_requests_owner_approval(self):
        link = FixtureLink()
        native.qualify_preflight(link, "a" * 64, self.args, runner)
        self.assertEqual(link.report["native_preflight"]["status"], "PASS")
        self.assertEqual([k for _, k in link.sent][1:], ["100.64.9.99", "192.168.2.19", "-", "-"])
        self.assertNotIn("sample-only", repr(link.report))

    def test_full_evidence_keeps_missing_real_revocation_outstanding(self):
        link = FixtureLink({"revoke-result":"expiry-unverified"})
        native.qualify_preflight(link, "a" * 64, self.args, runner)
        with self.assertRaises(runner.Failure) as caught:
            native.qualify(link, "a"*64, self.args, runner)
        self.assertEqual((caught.exception.step, caught.exception.status), ("native-gates", "BLOCKED"))
        result = link.report["native_qualification"]
        self.assertEqual(result["outstanding_gates"], ["node_revocation"])
        self.assertEqual(len(result["cycles"]), 10)
        self.assertEqual([c["route"] for c in result["cycles"][:2]], ["direct", "derp"])
        self.assertEqual(result["gates"]["offline_resume"], "PASS")
        self.assertEqual(result["gates"]["sleep"], "PASS")
        serialized = json.dumps(link.report)
        for private in ("/sample-only", "100.64.", "192.168.", "catalog.test"):
            self.assertNotIn(private, serialized)

    def test_all_required_gates_and_only_the_sacrificial_node_expired(self):
        link = FixtureLink()
        native.qualify_preflight(link, "a" * 64, self.args, runner)
        native.qualify(link, "a" * 64, self.args, runner)
        result = link.report["native_qualification"]
        self.assertEqual(result["gates"], {gate:"PASS" for gate in native.REQUIRED_GATES})
        self.assertEqual(link.report["native"], "PASS")
        self.assertNotEqual(result["node"], result["revocation_test"]["node"])

    def test_broken_gate_cannot_pass(self):
        for overrides, failing in [
                ({"native-card": "f" * 64}, "native-card"), ({"native-worker": "0"}, "native-worker"),
                ({"native-off": "active"}, "native-off"), ({"native-node": "0" * 16}, "native-node"),
                ({"native-underlay": "requested"}, "native-underlay"),
                ({"native-reset-cause": "3"}, "native-cold-reset"),
                ({"native-node": "a123456789abcdef"}, "revoke-node"),
                ({"native-sleep-live": "1111111111111111"}, "native-sleep-live"),
                ({"download-resume": "0,0,1862a91d"}, "download-frames")]:
            with self.subTest(overrides=overrides):
                link = FixtureLink(overrides)
                native.qualify_preflight(link, "a" * 64, self.args, runner)
                with self.assertRaises(runner.Failure) as caught:
                    native.qualify(link, "a" * 64, self.args, runner)
                self.assertEqual(caught.exception.step, failing)
                self.assertNotEqual(link.report.get("native"), "PASS")

    def test_direction_mixing_reset_and_short_payload(self):
        for before, after, required in [([3,4,0,0], [1,8000,0,0], 1), ([0]*4, [200,2500,0,0], 1),
                                        ([0]*4, [100,5000,1,0], 2), ([0]*4, [100,5000,0,0], 2),
                                        ([0]*4, [0,5000,0,0], 1)]:
            with self.assertRaises(runner.Failure):
                native.acquisition_route(before, after, required, 2614, runner.require)
        route, delta = native.acquisition_route([10,20,3,4], [10,20,103,4004], 2, 2614, runner.require)
        self.assertEqual((route, delta["derp_tx"], delta["derp_rx"]), ("derp",100,4000))

    def test_single_trusted_route_probes_skip_enrollment_and_do_not_satisfy_release_gates(self):
        for choice, observed, command in (("automatic", "direct", "nativeauto"), ("derp", "derp", "nativederp")):
            with self.subTest(choice=choice):
                link = FixtureLink()
                self.args.native_probe = choice
                with patch.object(native, "read_auth_key", side_effect=AssertionError("opened an enrollment key")):
                    native.qualify(link, "a" * 64, self.args, runner)
                probe = link.report["native_route_probe"]
                self.assertEqual((link.stage, link.fault, link.preflight), (command, 0, 0))
                self.assertEqual([value for _, value in link.sent][-3:], ["-", "-", "0"])
                self.assertEqual((probe["status"], len(probe["cycles"]), probe["cycles"][0]["route"]), ("PASS", 1, observed))
                self.assertEqual(probe["download_verification"]["card_sha256"], native.KNOWN_SHA256)
                self.assertNotIn("native_qualification", link.report)
                self.assertNotEqual(link.report.get("native"), "PASS")
                self.assertFalse(probe["gates"])

    def test_route_probe_refuses_direct_leak_in_relay_mode_wrong_card_hash_and_wrong_mapped_identity(self):
        self.args.native_probe = "derp"
        for change, step in (({"native-after": "200,3399,100,100"}, "native-route"),
                             ({"native-card": "b" * 64}, "native-card"),
                             ({"native-node": "1111111111111111"}, "native-map-node")):
            link = FixtureLink(change)
            with self.subTest(change=change), self.assertRaises(runner.Failure) as error:
                native.qualify(link, "a" * 64, self.args, runner)
            self.assertEqual(error.exception.step, step)
            self.assertNotEqual(link.report["native_route_probe"]["status"], "PASS")

    def test_automatic_route_can_become_direct_later(self):
        class ChangingRoute(FixtureLink):
            def wait(self, step, **kwargs):
                value = super().wait(step, **kwargs)
                if step == "native-after" and self.cycle == 1: return "110,200,220,4000"
                return value
        link = ChangingRoute()
        native.qualify_preflight(link, "a" * 64, self.args, runner)
        native.qualify(link, "a" * 64, self.args, runner)
        self.assertEqual([c["route"] for c in link.report["native_qualification"]["cycles"][:3]],
                         ["mixed", "derp", "direct"])

    def test_missing_direct_keeps_all_ten_cycles_and_cold_resume(self):
        class Relayed(FixtureLink):
            def wait(self, step, **kwargs):
                value = super().wait(step, **kwargs)
                return "100,100,200,4000" if step == "native-after" else value
        link = Relayed()
        native.qualify_preflight(link, "a" * 64, self.args, runner)
        with self.assertRaises(runner.Failure):
            native.qualify(link, "a" * 64, self.args, runner)
        evidence = link.report["native_qualification"]
        self.assertEqual(evidence["outstanding_gates"], ["direct"])
        self.assertEqual(len(evidence["cycles"]), 10)
        self.assertEqual(evidence["gates"]["derp"], evidence["gates"]["offline_resume"])

    def test_private_challenge_has_no_report_or_console_copy(self):
        url = b"https://login.tailscale.com/a/fixture-only"
        run = "a" * 24
        raw = io.BytesIO(f"RR1 {run} native-login READY {len(url)}\n".encode() +
                         f"RRPRIVATE {run} ".encode() + url + b"\n" +
                         f"RR1 {run} native-underlay PASS err-rte\n".encode())
        serial = SimpleNamespace(read_until=lambda *args: raw.readline(), write=lambda *_: None, flush=lambda: None)
        link = runner.Link(serial, run, {"events":[]}, live=True)
        link.stage, link.private_login_display = "native", True
        console = io.StringIO()
        with patch("private_login.show_login") as show, contextlib.redirect_stdout(console):
            self.assertEqual(link.wait("native-underlay"), "err-rte")
        show.assert_called_once_with(url)
        self.assertNotIn("fixture-only", json.dumps(link.report) + console.getvalue())
        self.assertNotIn("native-login", json.dumps(link.report))

    def test_malformed_private_event_is_never_appended_or_printed(self):
        secret = "synthetic-private-material"
        run = "a" * 24
        for step, status, expected in [("native-node", "PASS", "native-node"),
                                       ("native-operation", "FAIL", "native-underlay"),
                                       (secret, "FAIL", "native-underlay")]:
            serial = SimpleNamespace(read_until=lambda *args: f"RR1 {run} {step} {status} {secret}\n".encode())
            link = runner.Link(serial, run, {"events":[]}, live=True)
            link.stage = "native"
            console = io.StringIO()
            with contextlib.redirect_stdout(console), self.assertRaises(runner.Failure) as result:
                link.wait(expected)
            self.assertNotIn(secret, json.dumps(link.report) + console.getvalue() + result.exception.reason + result.exception.step)

    def test_native_egress_policy(self):
        source = """
        #include "models/qualification_egress.hpp"
        using QualificationEgress::allowed;
        constexpr unsigned mask=0xffffff00, sta=0xc0a80110, nas=0xc0a80120;
        static_assert(!allowed(nas,nas,sta,mask,true,17,53));
        static_assert(!allowed(0xc0a80121,nas,sta,mask,false,17,41641));
        static_assert(!allowed(0x64400102,nas,sta,mask,true,6,53));
        static_assert(allowed(0xc0a80101,nas,sta,mask,true,17,53));
        static_assert(!allowed(0xc0a80101,nas,sta,mask,true,6,443));
        static_assert(!allowed(0xc0a80101,nas,sta,mask,true,0,53));
        static_assert(!allowed(nas,nas,sta,mask,true,17,67,true,68));
        static_assert(allowed(0xc0a80101,nas,sta,mask,false,17,67,true,68));
        static_assert(!allowed(0xc0a80101,nas,sta,mask,false,17,67,true,41641));
        static_assert(allowed(0x08080808,nas,sta,mask,false,17,41641));
        static_assert(!allowed(0x08080808,nas,0x08080802,mask,false,17,41641));
        static_assert(allowed(0xffffffff,nas,sta,mask,false,17,67));
        static_assert(!allowed(0xffffffff,nas,sta,mask,false,17,53));
        """
        subprocess.run(["c++","-std=c++17","-I",str(ROOT / "src"),"-x","c++","-fsyntax-only","-"],
                       input=source, text=True, check=True)


if __name__ == "__main__":
    unittest.main()
