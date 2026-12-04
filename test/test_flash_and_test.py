"""Runner protocol regression tests, including controlled loss of USB and incorrect observed state."""
import collections
import io
import itertools
import json
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch, call, Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import flash_and_test as runner

ELF = "3" * 64
RUN = "2" * 24
FIRST = "0,0,68868f50"
SECOND = "1,0,8e5df274"


def lamp_record(target, *, full=1, partial=0, **changes):
    windows = full + partial
    reads = 4 + 135 * full + 50 * partial if windows else 16
    values = dict(target=target, first=target, last=target, min=target, max=target, reads=reads,
                  powered_reads=85 * full + 27 * partial, rail_windows=windows,
                  shortest_window_reads=27 if partial else 85 if full else 0, max_gap_us=12000,
                  read_errors=0, disabled_reads=0 if target else reads, full=full, partial=partial)
    values.update(changes)
    return ",".join(str(number) for number in values.values())


def feedback_events():
    review = lamp_record(46, full=0, partial=1)
    gray = lamp_record(55)
    mono = lamp_record(63, full=0, partial=1)
    return [
        ("slider-drawer", "20,24,24,0,1"), ("refresh-input", "18,0,1"), ("slider-menu-46", "24,46,24,0,1"),
        ("menu-light-46-all", review), ("menu-light-46-power", lamp_record(46)),
        ("menu-light-46-power-back", review), ("menu-light-46-library", review),
        ("menu-light-46-drawer", review), ("menu-light-46-display", review),
        ("slider-menu-restore", "46,24,24,0,1"), ("grayscale-input", "18,0,1"),
        ("slider-display", "24,55,24,0,1"), ("menu-light-control", lamp_record(55, full=0, min=20)),
        ("menu-light-gray-back", gray), ("menu-light-gray-library", lamp_record(55, full=2)),
        ("menu-light-gray-drawer", gray), ("menu-light-gray-display", gray), ("slider-gray-drop", "55,32,24,0,1"),
        ("guard-gray-drop", lamp_record(32)), ("slider-peak", "32,63,24,0,1"), ("mono-input", "18,0,1"),
        ("menu-light-mono-back", mono), ("menu-light-mono-library", lamp_record(63, full=1, partial=1)),
        ("menu-light-mono-drawer", mono), ("menu-light-mono-display", mono), ("slider-reader", "63,20,24,0,1"),
        ("guard-mono-drop", lamp_record(20, full=0, partial=1)), ("feedback-fresh-back", "3"),
        ("resumeui-complete", "20,2,1,1234abcd"),
    ]


class SimulatedSerial:
    def __init__(self):
        self.lines = collections.deque()
        self.mode = ""
        self.closed = False
        self.publisher_length = 0
        self.publisher_bytes = bytearray()

    def reset_input_buffer(self):
        self.lines.clear()
        self.lines.append(b"RR1 WAIT\n")

    def offer(self, *events):
        self.lines.extend(f"RR1 {RUN} {event}\n".encode() for event in events)

    def write(self, raw):
        if self.mode == "publisher" and len(self.publisher_bytes) < self.publisher_length:
            assert len(raw) == min(1024, self.publisher_length-len(self.publisher_bytes))
            self.publisher_bytes.extend(raw)
            if len(self.publisher_bytes) < self.publisher_length:
                self.offer(f"publisher-chunk READY {len(self.publisher_bytes)}")
            else:
                self.publisher_digest = runner.sha(self.publisher_bytes)
                if self.publisher_digest != self.publisher_declared:
                    self.offer("publisher-card FAIL -", "reset-ready READY -")
                else:
                    self.offer("publisher-card PASS " + self.publisher_digest)
                    self.publisher_open()
            return len(raw)
        tokens = raw.decode().strip().split()
        if tokens[0] == "RR1":
            self.mode = tokens[-1]
            self.offer("identity PASS " + ELF)
            # A firmware handshake without a host acknowledgement expires into normal boot.
            self.lines.append(b"RR1 WAIT\n")
        elif tokens[0] == "ABORT":
            self.lines.clear()
            self.offer("upload FAIL -", "reset-ready READY -")
        elif tokens[0] == "MATCH":
            self.lines.clear()
            if self.mode == "cleanup":
                self.offer("cleanup PASS -", "reset-ready READY -")
                return
            if self.mode == "publisher":
                self.offer("publisher-intake READY -")
                return
            if self.mode == "fontresume":
                self.publisher_open()
                return
            self.offer("card-fonts PASS -", "ready-resources METRIC 180000,150000,62000,3150000,2900000,3000000,19000,5000", "app-ready PASS -")
            if self.mode in ("owner", "demo", "rearm"):
                self.offer("owner-context PASS 9ebc7b12")
                if self.mode in ("demo", "rearm"):
                    self.offer("demo-params READY -", "demo PASS -")
                self.lines.append(b"RRTRACE app 6320,10,1,0\n")
            elif self.mode in ("start", "extstart"):
                if self.mode == "extstart": self.offer("shelf-empty OBSERVED 0", "shelf-single OBSERVED 1")
                self.offer("fixture-count PASS 2", "search-title PASS rr-b", "first-page PASS " + FIRST,
                           "render-resources METRIC 150000,140000,62000,3150000,2900000,3000000,19000,15000",
                           "forward-page PASS " + SECOND, "back-page PASS " + FIRST, "back-results PASS -",
                           "search-author PASS rr-b", "save PASS " + SECOND)
            elif self.mode == "missing":
                self.offer("fixture-count FAIL -")
            elif self.mode == "resume":
                self.offer("resume PASS " + SECOND)
            elif self.mode == "touchloop":
                self.lines.append(b"RRTRACE app 6450,10,3,0\n")
                for n, scene in enumerate(runner.TOUCH_STEPS):
                    delay = 18000 if scene == "forward" else 8000
                    self.offer(f"touch-{scene} PASS {delay},{2*n},{n},{int(n>=2)},{int(n>=2)},4,{n+2}")
                self.offer("touch-complete PASS -")
            elif self.mode == "sleep":
                self.offer("touch-sensor-check OBSERVED 3,3,4900", "touch-gesture-vectors PASS 4320", "frontlight-off-slider-pinch PASS 20,20,20", "frontlight-slider PASS 20,24,20", "text-size PASS 12,15", "settings-ui-save PASS -", "sleep-enter PASS " + SECOND)
                self.lines.append(b"RR1 WAIT\n")
            elif self.mode == "wake":
                self.offer("settings-ui-restore PASS -", "sleep-wake-cause PASS timer", "sleep-wake-page PASS " + SECOND)
            elif self.mode == "idlesample":
                self.offer("idle-sample-start READY 15003","idle-inputs OBSERVED 1,1,1,0,0",
                           "idle-observation OBSERVED 1,1,16,9,3002","idle-sample PASS 3002","reset-ready READY -")
            elif self.mode in ("network", "netstress"):
                self.offer("network-params READY -")
                for check in runner.NETWORK_CHECKS: self.offer("network-check OBSERVED " + check)
                if self.mode == "netstress":
                    for sample in ("first-join", "first-get", "reconnect-1", "reconnect-10"):
                        self.offer(f"{sample} METRIC 140000,100000,40000,2800000,2000000,2000000,15000,90000")
                    self.offer("reconnect-cycles OBSERVED 10")
                self.offer( "catalog-resources METRIC 140000,100000,40000,2800000,2000000,2000000,15000,90000", "catalog PASS -", "download-sha256 OBSERVED " + ELF, "download-open PASS -",
                           "upload READY 192.168.1.2:80,394817", "upload PASS -", "temporary-ap-expiry PASS -", "download-save PASS " + FIRST)
            elif self.mode == "downloaded":
                self.offer("download-resume-sha256 OBSERVED " + ELF, "download-resume PASS " + FIRST)
            elif self.mode == "storage":
                self.offer("storage-ui PASS -")
                for values in ("1,0,1,12", "1,1,0,0", "0,0,0,0", "1,1,0,0", "0,0,0,0"):
                    self.lines.append(f"RRTRACE display-quality {values}\n".encode())
                self.offer("display-mode-cycles PASS 1,4", "display-ui PASS -")
            elif self.mode == "idletimers":
                self.offer("idle-10-start READY 15217", "idle-10-expiry PASS 600012", "idle-auto-sleep PASS 10")
                self.lines.append(b"RR1 WAIT\n")
            elif self.mode == "idlewake":
                self.offer("idle-auto-wake PASS timer,radio-off", "idle-never-wait READY 15214")
            elif self.mode == "capacity":
                self.offer("empty-and-zero-matches OBSERVED 0", "shelf-199 PASS 199,201", "shelf-200 PASS 200,23", "search-200 PASS 200,34,1500",
                           "shelf-201 PASS 201,20", "recent-11 PASS -", "capacity-cleanup PASS -")
            if self.mode in ("missing", "start", "extstart", "resume", "touchloop", "wake", "network", "netstress", "downloaded", "capacity", "storage"):
                self.offer("reset-ready READY -")
        elif self.mode == "publisher" and tokens[0] == "EPUB":
            self.publisher_length = int(tokens[1])
            self.publisher_declared = tokens[2]
            self.offer("publisher-chunk READY 0")
        elif self.mode == "idlewake" and tokens[0] == "U"*32:
            self.offer("idle-never-armed PASS timer-off,ext0,uart0", "idle-never-external-wake PASS 12014", "reset-ready READY -")
        elif tokens[0] not in ("UPLOADED",) and self.mode == "start":
            pass
        return len(raw)

    def publisher_open(self):
        from publisher_font_fixture import FONT
        step = "publisher-save" if self.mode == "publisher" else "publisher-resume"
        self.offer("card-fonts PASS -", "ready-resources METRIC 180000,150000,62000,3150000,2900000,3000000,19000,5000",
                   "app-ready PASS -", "publisher-edition PASS " + self.publisher_digest,
                   "publisher-decoded PASS " + runner.sha(FONT.read_bytes()), step + " PASS " + SECOND, "reset-ready READY -")

    def read_until(self, *_):
        if self.closed:
            raise OSError("simulated unplug")
        if not self.lines:
            raise AssertionError("runner waited for an event the protocol did not produce")
        return self.lines.popleft()

    def flush(self): pass
    def close(self): self.closed = True
    def open(self): self.closed = False


class PostFlashProtocol(unittest.TestCase):
    def run_download_captures(self, directory, captures, pages=None, labels=None, bad_crc=False, stress=False):
        pages = pages or {}
        labels = labels or {}
        class CapturedSerial(SimulatedSerial):
            def offer(self, *events):
                for event in events:
                    step = event.split(" ", 1)[0]
                    if step in ("download-save", "download-resume"):
                        event = f"{step} PASS {pages.get(step, '1,0,1862a91d')}"
                        if step in captures:
                            default = "download-source" if step == "download-save" else "download-restored"
                            tag = labels.get(step, default)
                            prefix = f"RRFRAME {RUN} "
                            native = captures[step]
                            self.lines.append(f"{prefix}BEGIN {tag} 758 1024\n".encode())
                            pairs = bytearray()
                            for value, group in itertools.groupby(native):
                                remaining = sum(1 for _ in group)
                                while remaining:
                                    count = min(remaining, 255)
                                    pairs.extend((count, value))
                                    remaining -= count
                            for i in range(0, len(pairs), 208):
                                self.lines.append(f"{prefix}DATA {i//208} {pairs[i:i+208].hex()}\n".encode())
                            crc = zlib.crc32(native) ^ int(bad_crc)
                            self.lines.append(f"{prefix}END {crc:08x}\n".encode())
                    super().offer(event)

        self.report = {"events": []}
        link = runner.Link(CapturedSerial(), RUN, self.report, frame_dir=directory)
        args = SimpleNamespace(lan_profile=Path(directory) / "profile", extended=False, reconnects=stress)
        fixture = SimpleNamespace(url="https://192.168.1.1:111", sha256=ELF, ca_pem="fixture")
        with (patch.object(runner.time,"sleep"), patch.object(runner,"load_fixture",return_value=fixture),
              patch.object(runner,"upload",return_value={"sha256": ELF})):
            runner.qualify_network(link,ELF,args,{})

    def test_acquired_page_captures_both_sides_and_ignores_status_rows(self):
        first = bytearray(758 * 128)
        first[-12:-8] = bytes.fromhex("f048d1e3")
        after = first.copy()
        after[-1] = 255
        with tempfile.TemporaryDirectory() as tmp:
            self.run_download_captures(tmp, {"download-save": first, "download-resume": after}, stress=True)
            proofs = self.report["download_verification"]["passage_frames"]
            self.assertEqual(proofs["download-source"], proofs["download-restored"])
            self.assertEqual(proofs["download-source"]["fnv1a"], "1862a91d")
            self.assertNotEqual((Path(tmp)/"download-source.png").read_bytes(),(Path(tmp)/"download-restored.png").read_bytes())

    def test_acquired_page_rejects_distinct_bodies_even_with_the_same_fnv(self):
        first = bytearray(758 * 128)
        first[-12:-8] = bytes.fromhex("f048d1e3")
        after = first.copy()
        after[-12:-8] = bytes.fromhex("d4092ffc")  # An actual collision of the cropped body's FNV-1a.
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(runner.Failure) as error:
                self.run_download_captures(tmp, {"download-save": first, "download-resume": after})
            self.assertEqual(error.exception.step, "download-frames")
            self.assertIn("pixels changed",error.exception.reason)
            self.assertEqual({f.name for f in Path(tmp).glob("*.png")},{"download-source.png","download-restored.png"})

    def test_acquired_page_requires_a_pair_but_allows_archived_firmware_without_captures(self):
        for step in ("download-save", "download-resume"):
            with self.subTest(step=step), tempfile.TemporaryDirectory() as tmp:
                with self.assertRaises(runner.Failure) as error:
                    self.run_download_captures(tmp, {step: bytes(758 * 128)})
                self.assertEqual(error.exception.step, "download-frames")
                self.assertIn("missing",error.exception.reason)
        with tempfile.TemporaryDirectory() as tmp:
            self.run_download_captures(tmp, {}, {"download-save": FIRST, "download-resume": FIRST})
            self.assertEqual(self.report["network"],"PASS")
            self.assertNotIn("passage_frames",self.report["download_verification"])

    def test_acquired_page_checks_emitted_fingerprint_locators_boot_scope_and_crc(self):
        captures = {step: bytes(758 * 128) for step in ("download-save", "download-resume")}
        cases = [({"pages": {"download-save":"1,0,00000000"}}, "download-resume"),
                 ({"pages": {"download-save":"1,0,d688ba45", "download-resume":"1,0,11111111"}}, "download-frames"),
                 ({"pages": {"download-save":"1,0,d688ba45", "download-resume":"2,0,d688ba45"}}, "download-resume"),
                 ({"pages": {"download-save":"0,0,d688ba45", "download-resume":"0,0,d688ba45"}}, "download-frames"),
                 ({"labels": {"download-save": "download-restored"}}, "download-frames"),
                 ({"bad_crc": True}, "download-frames")]
        for options, step in cases:
            with self.subTest(options=options), tempfile.TemporaryDirectory() as tmp:
                with self.assertRaises(runner.Failure) as error:
                    self.run_download_captures(tmp,captures,**options)
                self.assertEqual(error.exception.step,step)

    def exercise(self, inject=None, network=True, upload_error=None, extended=True, reconnects=False, serial=None, idle_timers=False,
                 publisher_font=False, idle_sample=False, offline_only=False, network_only=False, interaction_checks=False,
                 resume_diagnostic=False):
        self.report = {"events": [], "offline": "NOT RUN", "network": "NOT RUN"}
        with tempfile.TemporaryDirectory() as temp:
            profile = Path(temp) / "public.json"
            profile.write_text('{"url":"https://192.168.1.1:111","ca_pem":"-----BEGIN CERTIFICATE-----","sha256":"' + ELF + '"}')
            args = SimpleNamespace(inject=inject, lan_bind=None, lan_profile=profile if network else None,
                                   station_profile=None, extended=extended, reconnects=reconnects, cleanup_run=None, idle_timers=idle_timers,
                                   publisher_font=publisher_font, idle_sample=idle_sample, offline_only=offline_only,
                                   network_only=network_only, interaction_checks=interaction_checks, resume_diagnostic=resume_diagnostic)
            link = runner.Link(serial or SimulatedSerial(), RUN, self.report, mac="02:00:00:00:00:01")
            link.frames = SimpleNamespace(saved=runner.TOUCH_FRAMES, feed=lambda raw: False)
            with patch.object(runner.time, "sleep"), patch.object(runner, "upload", side_effect=upload_error, return_value={"state":"added","sha256":ELF}):
                runner.exercise(link, ELF, args)

    def run_feedback(self, events, *, frame=True, device_fail=None):
        serial = SimulatedSerial()
        self.report = {"events": []}
        link = runner.Link(serial, RUN, self.report)
        link.frames = SimpleNamespace(saved={"busy-wait"} if frame else set(), feed=lambda raw: False)
        for name, value in events:
            serial.offer(f"{name} {'FAIL' if name == device_fail else 'PASS'} {value}")
        serial.lines.append(b"RR1 WAIT\n")
        with patch.object(link, "boot", side_effect=lambda stage, elf: setattr(link, "stage", stage)), patch.object(link, "ready"):
            runner.qualify_interactions(link, ELF)

    def test_feedback_requires_all_raw_transitions_and_a_real_wait_frame(self):
        events = feedback_events()
        self.run_feedback(events)
        result = self.report["interaction_checks"]
        self.assertEqual(result["status"], "PASS")
        observed = result["frontlight_observations"]
        self.assertEqual(len(observed), 17)
        self.assertEqual([s["target"] for name, s in observed.items() if name.startswith("menu-light-46-")], [46] * 6)
        self.assertEqual(observed["menu-light-control"]["min"], 20)
        self.assertEqual(observed["menu-light-mono-library"]["rail_windows"], 2)
        self.assertEqual(observed["guard-gray-drop"]["target"], 32)
        self.assertTrue(all(sample["status"] == "PASS" for sample in observed.values()))

        bad = [
            ("slider-display", "24,27,24,3,1"), ("slider-drawer", "99,24,24,0,1"),
            ("slider-menu-46", "24,45,24,0,1"), ("slider-menu-restore", "46,25,24,0,1"),
            ("menu-light-46-all", lamp_record(46, min=12)), ("menu-light-46-power", lamp_record(45)),
            ("menu-light-46-power-back", lamp_record(46, full=0)), ("menu-light-46-drawer", lamp_record(46, disabled_reads=1)),
            ("menu-light-control", lamp_record(55, full=0)), ("menu-light-control", lamp_record(55, min=20)),
            ("menu-light-control", lamp_record(55, full=0, min=20, reads=4)),
            ("menu-light-control", lamp_record(55, full=0, min=20, shortest_window_reads=1)),
            ("menu-light-gray-library", lamp_record(55, partial=1)),
            ("menu-light-gray-back", lamp_record(55, first=32)), ("menu-light-mono-drawer", lamp_record(55)),
            ("guard-gray-drop", "55,32,12,1601,1,0,1"), ("guard-gray-drop", lamp_record(32, full=0, partial=1)),
            ("guard-mono-drop", lamp_record(20, full=1, partial=1)),
            ("refresh-input", "18,1,1"), ("feedback-fresh-back", "2"),
            ("resumeui-complete", "20,9,1,1234abcd"), ("resumeui-complete", "20,2,1,00000000"),
        ]
        for name, payload in bad:
            with self.subTest(name=name, payload=payload):
                with self.assertRaises(runner.Failure) as error:
                    self.run_feedback([(step, payload if step == name else value) for step, value in events])
                self.assertEqual(error.exception.step, name)
                self.assertEqual(self.report["interaction_checks"]["status"], "INCOMPLETE")
        with self.assertRaises(runner.Failure) as error:
            self.run_feedback(events, frame=False)
        self.assertEqual(error.exception.step, "feedback-frame")

    def test_feedback_rejects_missing_repeated_or_reordered_physical_observations(self):
        events = feedback_events()
        for index, (step, _) in enumerate(events):
            if not step.startswith(("menu-light-", "guard-")):
                continue
            for modified in (events[:index] + events[index + 1:],
                             events[:index] + [events[index], events[index]] + events[index + 1:],
                             events[:index] + [events[index + 1], events[index]] + events[index + 2:]):
                with self.subTest(step=step), self.assertRaises(runner.Failure):
                    self.run_feedback(modified)
                self.assertEqual(self.report["interaction_checks"]["status"], "INCOMPLETE")

    def test_lamp_readings_reject_gaps_dips_and_impossible_rail_windows(self):
        target = 55
        valid = lamp_record(target, max_gap_us=50000)
        for payload in [valid, lamp_record(target, min=12), lamp_record(target, max=63),
                        lamp_record(target, last=5), lamp_record(target, read_errors=1),
                        lamp_record(target, disabled_reads=1), lamp_record(target, max_gap_us=0),
                        lamp_record(target, max_gap_us=50001), lamp_record(target, full=0),
                        lamp_record(target, rail_windows=0), lamp_record(target, rail_windows=2),
                        lamp_record(target, powered_reads=2, shortest_window_reads=2),
                        lamp_record(target, powered_reads=85, shortest_window_reads=80),
                        lamp_record(target, full=2, powered_reads=169, shortest_window_reads=85),
                        lamp_record(target, full=2, powered_reads=170, reads=172),
                        lamp_record(target, powered_reads=85, reads=86), valid + ",0", valid.rsplit(",", 1)[0],
                        valid.replace("50000", "-1"), valid.replace("50000", "5e4")]:
            with self.subTest(payload=payload):
                link, record = Mock(), {}
                link.wait.return_value = payload
                if payload == valid:
                    runner.qualify_lamp_observation(link, "sample", record, target)
                    self.assertEqual(record["status"], "PASS")
                else:
                    with self.assertRaises(runner.Failure):
                        runner.qualify_lamp_observation(link, "sample", record, target)
                    self.assertEqual(record["status"], "UNQUALIFIED")

    def test_device_reported_dip_preserves_measurements_and_fails_the_suite(self):
        bad = "menu-light-gray-back"
        for value, minimum in [(lamp_record(55, min=12), 12),
                               (lamp_record(55, first=-1, last=-1, min=-1, max=-1, reads=0, read_errors=2), -1)]:
            events = [(step, value if step == bad else payload) for step, payload in feedback_events()]
            with self.subTest(minimum=minimum), self.assertRaises(runner.Failure) as error:
                self.run_feedback(events, device_fail=bad)
            self.assertEqual(error.exception.step, bad)
            result = self.report["interaction_checks"]
            self.assertEqual(result["status"], "INCOMPLETE")
            sample = result["frontlight_observations"][bad]
            self.assertEqual((sample["status"], sample["min"]), ("UNQUALIFIED", minimum))
            self.assertNotIn("menu-light-gray-library", result["results"])

    def test_sampler_retains_the_driver_error_and_elapsed_coverage_without_accepting_the_frame(self):
        serial = SimulatedSerial()
        link = runner.Link(serial, RUN, {"events": []})
        link.stage = "feedback"
        step = "menu-light-mono-drawer"
        serial.lines.append(b"RRTRACE lamp-read 32,18,263,40,29991,43518\n")
        serial.offer(step + " FAIL " + lamp_record(63, full=0, partial=1, read_errors=1, max_gap_us=43518))
        record = {}
        with self.assertRaises(runner.Failure) as error:
            runner.qualify_lamp_observation(link, step, record, 63)
        self.assertEqual(error.exception.step, step)
        self.assertEqual((record["status"], record["read_errors"], record["min"]), ("UNQUALIFIED", 1, 63))
        self.assertEqual(link.report["lamp_read_failures"], [dict(boot="feedback", step=step,
                         address=32, register=18, esp_err_t=263, timeout_ms=40,
                         transfer_us=29991, coverage_us=43518)])

    def test_sd_failure_records_the_driver_stage_and_code_without_serial_text(self):
        link = runner.Link(SimulatedSerial(), RUN, {"events": []})
        link.stage = "owner"
        for line in (b"sdmmc_io: sdmmc_io_reset: unexpected return: 0x104 private-suffix",
                     b"vfs_fat_sdmmc: sdmmc_card_init failed (0x104). private-suffix",
                     b"SDCard: Failed to setup the SD card (ESP_ERR_INVALID_SIZE). private-suffix"):
            link.diagnostic(line)
        self.assertEqual(link.report["diagnostics"], [
            {"boot": "owner", "sd_io_reset_code": 260},
            {"boot": "owner", "sd_init_stage": "sdmmc_card_init failed", "sd_init_code": 260},
            {"boot": "owner", "sd_mount": "ESP_ERR_INVALID_SIZE"},
        ])

    def test_mapped_tunnel_reports_panel_refreshes_inside_the_station_window(self):
        serial = SimulatedSerial()
        link = runner.Link(serial, RUN, {"events": []})
        link.stage = "native"
        link.native_cycle = 3
        serial.lines.append(b"RRTRACE app 95,7,1,-1\n")
        serial.offer("native-station METRIC 45000,40000,32000,900000,800000,600000,5000,100")
        serial.lines.append(b"RRTRACE app 103,7,1,8\n")
        serial.lines.append(b"RRTRACE app 110,7,1,-1\n")
        serial.lines.append(b"RRTRACE app 121,7,1,11\n")
        serial.offer("native-map METRIC 18000,13000,10000,700000,650000,600000,4500,130")
        serial.lines.append(b"RRTRACE app 140,7,1,-1\n")
        serial.offer("native-underlay PASS err-rte")
        self.assertEqual(link.wait("native-underlay"), "err-rte")
        self.assertEqual(link.report["native_handshake_display"], [
            {"cycle": 3, "station_ms": 100, "map_ms": 130, "refresh_starts": 1,
             "panel_active_at_station": True, "panel_active_at_map": False},
        ])

    def test_sampler_diagnostics_only_allow_failed_fixture_registers_and_numeric_timings(self):
        link = runner.Link(SimulatedSerial(), RUN, {"events": []})
        valid = b"RRTRACE lamp-read 46,0,259,20,87,38140"
        link.stage = "owner"
        link.diagnostic(valid)
        link.stage = "ownerpanel"
        for invalid in (valid + b" private", valid.replace(b"46,0", b"46,18"),
                        valid.replace(b"259", b"0"), valid.replace(b"259", b"4294967296"),
                        valid.replace(b",20,", b",51,"), valid.replace(b"87,38140", b"38141,38140")):
            link.diagnostic(invalid)
        self.assertNotIn("lamp_read_failures", link.report)
        link.diagnostic(valid)
        self.assertEqual(link.report["lamp_read_failures"], [dict(boot="ownerpanel", address=46,
                         register=0, esp_err_t=259, timeout_ms=20, transfer_us=87, coverage_us=38140)])

    def test_feedback_modes_wait_for_park_before_issuing_the_next_reset(self):
        for stage, step in (("feedback", "feedback-fresh-back"), ("resumeui", "resumeui-complete")):
            with self.subTest(stage=stage):
                serial = SimulatedSerial()
                link = runner.Link(serial, RUN, {"events": []})
                link.stage = stage
                serial.offer(step + " PASS 3", "reset-ready READY -")
                link.wait(step)
                with patch.object(runner.time, "sleep"):
                    link.boot("storage", ELF)
                self.assertTrue(any(e["boot"] == stage and e["step"] == "reset-ready" for e in link.trace))

    def test_failed_sd_pad_park_preserves_failure_without_pulsing_en_then_claims_fallback_owner(self):
        serial = SimulatedSerial()
        link = runner.Link(serial, RUN, {"events": []})
        link.stage = "cleanup"
        serial.offer("cleanup PASS -", "reset-ready FAIL sd-pad-isolation")
        link.wait("cleanup")
        with patch.object(link, "pulse_reset", side_effect=AssertionError("unverified pad park")):
            with self.assertRaises(runner.Failure) as error:
                link.boot("owner", ELF)
            self.assertEqual(error.exception.step, "reset-ready")
            self.assertTrue(link.pending_reboot)
            self.assertEqual(link.trace[-1], {"boot": "cleanup", "step": "reset-ready",
                                            "status": "FAIL", "value": "sd-pad-isolation"})
            serial.lines.append(b"RR1 WAIT\n")
            link.boot("owner", ELF)
            link.ready()
            self.assertEqual(link.wait("owner-context"), "9ebc7b12")
            link.wait("dispatcher")
        self.assertFalse(link.hardware_reset_sent)

    def test_cleanup_can_claim_a_fresh_spontaneous_native_boot_without_masking_the_failure(self):
        serial = SimulatedSerial()
        link = runner.Link(serial, RUN, {"events": []})
        link.stage, link.matched_elf = "native", ELF
        serial.lines.extend([b"RR-RESET 1\n", b"RR1 WAIT\n"])
        with self.assertRaises(runner.Failure) as failure:
            link.wait("native-fault")
        self.assertEqual((failure.exception.step, failure.exception.reason),
                         ("native-fault", "reader restarted before the requested assertion"))
        with (patch.object(link, "pulse_reset", side_effect=AssertionError("double reset")),
              patch.object(serial, "write", wraps=serial.write) as writes, patch.object(runner.time, "sleep") as delay):
            runner.cleanup_fixture(link, ELF)
        self.assertEqual(writes.call_args_list, [call(f"RR1 {RUN} cleanup\n".encode()), call(f"MATCH {RUN} {ELF}\n".encode())])
        delay.assert_called_once_with(4)
        self.assertEqual(link.report["cleanup"], "PASS")
        self.assertTrue(link.report["cleanup_recovery"]["reused_boot"])
        self.assertEqual(link.report["diagnostics"][-1], {"boot": "native", "esp_reset_reason": 1})

    def test_live_cleanup_never_matches_an_unverified_image_or_a_foreign_run(self):
        link = runner.Link(SimulatedSerial(), RUN, {"events": []})
        link.stage = "native"
        link.unexpected_wait = ("native", RUN, "7" * 64, runner.time.monotonic())
        with (patch.object(link, "pulse_reset", side_effect=AssertionError("double reset")),
              patch.object(link.s, "write", wraps=link.s.write) as writes, self.assertRaises(runner.Failure) as failure):
            link.boot("cleanup", "7" * 64)
        self.assertEqual(failure.exception.step, "identity")
        self.assertFalse(any(c.args[0].startswith(b"MATCH") for c in writes.call_args_list))

        link = runner.Link(SimulatedSerial(), RUN, {"events": []})
        link.stage = "native"
        link.unexpected_wait = ("native", "f" * 24, ELF, runner.time.monotonic())
        with patch.object(link, "pulse_reset", wraps=link.pulse_reset) as reset, patch.object(runner.time, "sleep"):
            runner.cleanup_fixture(link, ELF)
        reset.assert_called_once_with()
        self.assertNotIn("cleanup_recovery", link.report)

    def test_native_stage_metrics_separate_worker_from_tunnel_stack_and_preserve_verified_tls_rejection(self):
        serial = SimulatedSerial()
        link = runner.Link(serial, RUN, {"events": []})
        link.stage = "nativeauto"
        def metric(stage, ms):
            serial.offer(f"{stage} METRIC 10000,9000,8000,400000,390000,380000,20736,{ms}")
        metric("native-station", 100)
        metric("native-map", 6200)
        serial.offer("native-map-stack OBSERVED 3456", "native-map-node OBSERVED 0123456789abcdef")
        metric("native-http-ready", 6300)
        metric("native-tcp-ready", 7900)
        metric("native-tls-start", 8100)
        metric("native-tls-rejected", 9400)
        serial.offer("native-path OBSERVED 2,1,4,6e", "native-operation FAIL native.relay_tls.h2")
        with self.assertRaises(runner.Failure) as stopped:
            link.wait("native-underlay")
        self.assertEqual(stopped.exception.reason, "native.relay_tls.h2")
        data = link.report["resources"]
        self.assertEqual((data[1]["stack_low_water"], data[1]["tunnel_worker_stack_low_water_bytes"],
                          data[1]["ms_since_station"], data[1]["node_fingerprint"]),
                         (20736, 3456, 6100, "0123456789abcdef"))
        self.assertEqual(data[-1]["ms_since_map"], 3200)
        self.assertEqual(link.report["native_path_diagnostics"][-1],
                         dict(boot="nativeauto", native_cycle=0, handshake_tx=2, handshake_rx=1, relay_stage="ready", socket_errno=110))
        self.assertNotIn("bad_certificate", link.report)

    def test_stale_native_wait_requires_a_live_ordinary_dispatcher_before_cleanup_reset(self):
        link = runner.Link(SimulatedSerial(), RUN, {"events": []})
        link.stage = "native"
        link.unexpected_wait = ("native", RUN, ELF, runner.time.monotonic() - 1)
        link.s.lines.extend([b"RRTRACE app 5,7,1,102\n", b"RRTRACE app 6002,10,1,0\n"])
        pulse = link.pulse_reset
        def reset():
            self.assertTrue(link.recovery_saw_loop)
            pulse()
        with patch.object(link, "pulse_reset", side_effect=reset), patch.object(runner.time, "sleep"):
            runner.cleanup_fixture(link, ELF)
        self.assertFalse(link.report["cleanup_recovery"]["reused_boot"])
        self.assertNotIn("dispatcher_ready", link.report)

    def owner_reference_link(self):
        from owner_reference import OwnerReference
        baseline_nonce = "a" * 24
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "preflash.json"
            path.write_text(json.dumps({"run": baseline_nonce, "build": "accepted", "status": "PASS",
                                        "flash_verified": True, "owner_restored": True,
                                        "events": [{"boot": "owner", "step": "owner-context", "status": "PASS",
                                                    "value": "9ebc7b12"}]}))
            reference = OwnerReference(path, runner.require)

        class NonceSerial(SimulatedSerial):
            def __init__(self):
                super().__init__()
                self.nonce, self.last_read, self.owner_context = RUN, b"", "9ebc7b12"
                self.reset_after, self.boots = [], []

            def offer(self, *events):
                self.lines.extend(f"RR1 {self.nonce} {event}\n".encode() for event in events)

            def reset_input_buffer(self):
                self.reset_after.append(self.last_read)
                super().reset_input_buffer()

            def read_until(self, *args):
                self.last_read = super().read_until(*args)
                return self.last_read

            def write(self, raw):
                fields = raw.decode().split()
                if fields[0] == "RR1":
                    self.nonce = fields[1]
                    self.boots.append((fields[2], self.nonce))
                if fields[0] == "MATCH" and self.mode in ("owner", "nativeapply"):
                    assert fields[1] == self.nonce
                    self.lines.clear()
                    self.offer("card-fonts PASS -", "ready-resources METRIC 180000,150000,62000,3150000,2900000,3000000,19000,5000",
                               "app-ready PASS -", "owner-context PASS " + self.owner_context)
                    if self.mode == "nativeapply":
                        self.offer("native-activate READY -", "native-activate PASS -")
                    self.lines.append(b"RRTRACE app 6320,10,1,0\n")
                    return len(raw)
                return super().write(raw)

        report = {"events": [], "owner_restored": True, "native_qualification": {"node": "1" * 16}}
        return runner.Link(NonceSerial(), RUN, report, mac="02:00:00:00:00:01", owner_reference=reference)

    def test_reference_uses_previous_nonce_to_park_before_switching_and_finishes_without_reset(self):
        link = self.owner_reference_link()
        ref = link.owner_reference
        with patch.object(runner.time, "sleep"):
            link.boot("owner", ELF)
            link.ready()
            link.wait("owner-context")
            link.wait("dispatcher")
            link.boot("cleanup", ELF)
            link.wait("cleanup")
            link.s.lines.appendleft(f"RR1 {ref.nonce} reset-ready READY -\n".encode())
            link.boot("demo", ELF)
            self.assertEqual(link.s.reset_after[-1], f"RR1 {RUN} reset-ready READY -\n".encode())
            link.ready()
            link.wait("owner-context")
            link.wait("demo-params", status="READY")
            link.wait("demo")
            with self.assertRaises(runner.Failure):
                ref.finish(link, runner.require)
            link.wait("dispatcher")
            ref.finish(link, runner.require)
        self.assertEqual(link.s.boots, [("owner", ref.nonce), ("cleanup", RUN), ("demo", ref.nonce)])
        self.assertEqual(len(link.s.reset_after), 3)
        self.assertEqual(ref.result["status"], "PASS")
        self.assertEqual([boot["observed_context"] for boot in ref.result["boots"]], ["9ebc7b12"] * 2)
        for fixture in ("start", "extstart", "ownerpanel", "legacy", "native", "nativeprep", "nativesleep", "nativeres", "cleanup"):
            self.assertEqual(ref.begin(fixture, RUN), RUN)

    def test_reference_uses_new_ordinary_owner_evidence_after_native_activation(self):
        from native_activation import activate
        for final_context in ("9ebc7b12", "01234567"):
            with self.subTest(final_context=final_context), tempfile.TemporaryDirectory() as temp:
                link = self.owner_reference_link()
                ref = link.owner_reference
                path = Path(temp) / "evidence.json"
                path.write_text("{}")
                args = SimpleNamespace(activate_with=(path, path), native_profile=path)
                profile = SimpleNamespace(url="https://fixture.invalid/input", peer="100.64.0.1")
                with (patch.object(runner.time, "sleep"), patch("native_activation.qualification_evidence", return_value={}),
                      patch("native_activation.load_native_profile", return_value=profile),
                      patch("native_activation.send_draft", side_effect=lambda *args: setattr(link.s, "owner_context", final_context))):
                    link.boot("owner", ELF)
                    link.ready()
                    link.wait("owner-context")
                    link.wait("dispatcher")
                    if final_context == "9ebc7b12":
                        activate(link, ELF, args, runner)
                        ref.finish(link, runner.require)
                        self.assertEqual(ref.result["status"], "PASS")
                        self.assertTrue(all(boot["dispatcher"] == "library" for boot in ref.result["boots"]))
                    else:
                        with self.assertRaises(runner.Failure) as error:
                            activate(link, ELF, args, runner)
                        self.assertEqual(error.exception.step, "owner-reference")
                        self.assertFalse(link.report["owner_restored"])
                        self.assertEqual(ref.result["status"], "FAIL")
                        self.assertFalse(ref.result["boots"][-1]["context_matches"])
                self.assertEqual(link.s.boots, [(stage, ref.nonce) for stage in ("owner", "nativeapply", "owner")])

    def test_lan_diagnostics_keep_only_counts_even_on_failed_handshakes(self):
        with tempfile.TemporaryDirectory() as temp:
            stats = Path(temp) / "stats.json"
            stats.write_text('{"tcp": 4, "tls": 1, "tls_failed": 2, "get": 1, "by_interface": {}, "url": "unused", "write_finished": "invalid"}')
            report = {}
            runner.record_lan_fixture(report, stats)
            self.assertEqual(report["lan_fixture_counts"], {"tcp": 4, "tls": 1, "tls_failed": 2, "get": 1})

    def test_touch_recovery_diagnostics_preserve_the_boot_stage(self):
        link = runner.Link(SimulatedSerial(), RUN, {"events": []})
        link.stage = "start"
        link.diagnostic(b"E TouchScreen: Timeout waiting for interrupt!")
        link.diagnostic(b"RRTRACE touch-recovery 1,1024,758,1")
        records = link.report["diagnostics"]
        self.assertEqual([row["boot"] for row in records], ["start", "start"])
        self.assertEqual(records[0]["touch_setup"], "reset_irq_timeout")
        self.assertEqual(records[1]["touch_recovery"], {"hello": 1, "axis_x": 1024, "axis_y": 758, "ready": 1})

    def test_failed_fixture_keeps_recent_numeric_dispatch_and_panel_events(self):
        serial = SimulatedSerial()
        link = runner.Link(serial, RUN, {"events": []})
        link.stage = "owner"
        link.diagnostic(b"RRTRACE app 12,5,1,0")
        self.assertFalse(link.recent_fixture_events)
        link.stage = "storage"
        for ms in range(40):
            link.diagnostic(f"RRTRACE app {ms},7,1,477".encode())
        link.diagnostic(b"RRTRACE app 100,7,1,477 private text")
        serial.offer("grayscale-refresh FAIL -")
        with self.assertRaises(runner.Failure):
            link.wait("display-ui")
        saved = link.report["fixture_failure_events"][0]
        self.assertEqual((saved["stage"], saved["step"]), ("storage", "grayscale-refresh"))
        self.assertEqual(saved["app_events"], [[i, 7, 1, 477] for i in range(8, 40)])

    def test_resume_timeout_keeps_only_the_observed_dispatcher_worker_and_sleep_data(self):
        serial = SimulatedSerial()
        link = runner.Link(serial, RUN, {"events": []})
        link.stage = "resumeui"
        link.diagnostic(b"RRTRACE light-enter 10", step="identity")
        serial.lines.append(b"RRTRACE light-enter 10\n")
        with patch.object(runner.time, "monotonic", side_effect=[10, 10, 10.125, 11.1]), self.assertRaises(runner.Failure):
            link.wait("resumeui-complete", timeout=1)
        self.assertEqual(link.report["resume_ui_trace"], [{"event": "light-enter", "args": [10], "host_ms": 125}])
        for private in (b"RRTRACE unknown 12", b"RRTRACE touch-worker 2990,0,2 private",
                        b"RRTRACE touch-event 4294967296", b"RRTRACE prior 20,5,1,0", b"RRTRACE app 42,2,0,0"):
            link.diagnostic(private, step="resumeui-complete")
        self.assertEqual(len(link.report["resume_ui_trace"]), 1)
        for n in range(110):
            link.diagnostic(f"RRTRACE touch-worker 2990,0,{n}".encode(), step="resumeui-complete")
        records = link.report["resume_ui_trace"]
        self.assertEqual((len(records), link.report["resume_ui_trace_omitted"]), (96, 15))
        self.assertEqual((records[0]["event"], records[15]["args"][-1], records[-1]["args"][-1]), ("light-enter", 14, 109))

    def test_panel_recovery_distinguishes_latched_fault_and_live_power_good(self):
        link = runner.Link(SimulatedSerial(), RUN, {"events": []})
        link.stage = "capacity"
        link.diagnostic(b"RRTRACE panel-recheck 1,0,0,250")
        link.diagnostic(b"RRTRACE panel-recovery 0,4,0,1")
        link.diagnostic(b"RRTRACE panel-recheck 1,0,0,250 extra")
        self.assertEqual(link.report["display_diagnostics"], [
            {"boot": "capacity", "event": "panel-recheck", "rails_enabled": 1, "int1": 0, "int2": 0, "pg": 250},
            {"boot": "capacity", "event": "panel-recovery", "int1": 0, "int2": 4, "pg_after_shutdown": 0, "recovered": 1},
        ])

    def test_ready_owner_must_stay_running(self):
        link = Mock()
        link.report = {}
        link.s.readline.side_effect = [b"RRTRACE app 100,10,1,0", b"rst:0x1 (POWERON_RESET)"]
        with patch.object(runner.time, "monotonic", side_effect=[0, 1, 2]), self.assertRaises(runner.Failure):
            runner.observe_owner_dispatcher(link)
        self.assertEqual(link.report["owner_stability_failure"]["cause"], "POWERON_RESET")
        self.assertNotIn("owner_stability_seconds", link.report)

    def test_owner_panel_requires_a_cold_and_warm_wave_at_each_light_and_exact_restore(self):
        def make_link(replacement=None, gray=False, saved=55):
            serial = SimulatedSerial()
            report = {"events": []}
            link = runner.Link(serial, RUN, report)
            link.stage = "ownerpanel"
            serial.offer(f"owner-panel-settings READY 1,{saved},{saved}")
            settings = [("saved", saved)]
            if saved != 55:
                settings.append(("review", 55))
            for setting, level in settings + [("max", 63)]:
                for temperature, gap in (("cold", 60000 if setting == "max" else 10012), ("warm", 5)):
                    step = "owner-panel-" + setting + "-" + temperature
                    lamp = f"1,{63-level}" if level else "0,-1"
                    start = f"{level},{3 if gray else 1},{gap},{lamp}"
                    full = int(gray or temperature == "cold")
                    partial = 1 - full
                    end = f"{full},{partial},{1414 if full else 465},{lamp}"
                    during = f"owner-light-{setting}-{temperature}"
                    for name, status, value in ((step, "READY", start),
                                                (during, "PASS", lamp_record(level, full=full, partial=partial)),
                                                (step, "PASS", end)):
                        if replacement and (name, status) == replacement[:2]:
                            value = replacement[2]
                        if value is not None:
                            serial.offer(f"{name} {status} {value}")
            restored_lamp = f"1,{63-saved}" if saved else "0,-1"
            restored = f"{saved},{saved},library,1,1,{restored_lamp}"
            if replacement and replacement[0] == "owner-panel":
                restored = replacement[2]
            serial.offer("owner-panel PASS " + restored)
            return link

        link = make_link()
        with patch.object(link, "wait", wraps=link.wait) as wait:
            runner.qualify_owner_panel(link)
        self.assertIn(call("owner-panel-max-cold", status="READY", timeout=95), wait.call_args_list)
        self.assertIn(call("owner-panel-saved-cold", status="READY", timeout=36), wait.call_args_list)
        result = link.report["owner_display_check"]
        self.assertEqual((result["status"], result["saved_light"], result["restored_light"]), ("PASS", 55, 55))
        self.assertEqual([(c["light"], c["start"], c["full"], c["partial"]) for c in result["cycles"]],
                         [(55, "cold", 1, 0), (55, "warm", 0, 1), (63, "cold", 1, 0), (63, "warm", 0, 1)])
        self.assertTrue(link.pending_reboot and result["preference_verified"] and result["position_verified"])
        for c in result["cycles"]:
            sample = {"enabled": True, "dac_raw": 63 - c["light"]}
            self.assertEqual(c["lamp_before"], sample)
            self.assertEqual(c["lamp_after"], sample)
            self.assertEqual(c["lamp_during"]["min"], c["light"])
            self.assertEqual(c["lamp_during"]["status"], "PASS")
        self.assertEqual(result["restored_lamp"], {"enabled": True, "dac_raw": 8})
        for failure in (("owner-panel-saved-cold", "READY", "55,1,9999,1,8"),
                        ("owner-panel-max-cold", "READY", "63,1,300,1,0"),
                        ("owner-panel-max-cold", "READY", "63,1,59999,1,0"),
                        ("owner-panel-max-warm", "READY", "55,1,5,1,8"),
                        ("owner-panel-saved-warm", "READY", "55,1,10000,1,8"),
                        ("owner-panel-saved-cold", "PASS", "0,0,250,1,8"),
                        ("owner-panel-max-cold", "PASS", "1,0,0,1,0"),
                        ("owner-panel-max-warm", "PASS", "1,0,1414,1,0"),
                        ("owner-panel-saved-cold", "READY", "55,1,10012,0,-1"),
                        ("owner-panel-saved-warm", "PASS", "0,1,465,1,55"),
                        ("owner-panel-max-cold", "PASS", "1,0,1414,1,-1"),
                        ("owner-panel-max-warm", "READY", "63,1,5,1,8"),
                        ("owner-light-saved-cold", "PASS", None),
                        ("owner-light-saved-warm", "PASS", lamp_record(55, full=0, partial=1, min=12)),
                        ("owner-light-max-warm", "PASS", lamp_record(63)),
                        ("owner-light-max-cold", "PASS", lamp_record(55)),
                        ("owner-panel-saved-cold", "PASS", "1,0,9000,1,8"),
                        ("owner-panel", "PASS", "55,63,library,1,1,1,8"),
                        ("owner-panel", "PASS", "55,55,book,1,0,1,8"),
                        ("owner-panel", "PASS", "55,55,library,1,1,1,0")):
            with self.subTest(failure=failure):
                link = make_link(failure)
                with self.assertRaises(runner.Failure) as error:
                    runner.qualify_owner_panel(link)
                self.assertEqual(error.exception.step, failure[0])
                self.assertEqual(link.report["owner_display_check"]["status"], "INCOMPLETE")
        link = make_link(gray=True)
        runner.qualify_owner_panel(link)
        self.assertEqual(link.report["owner_display_check"]["status"], "PASS")
        self.assertEqual(link.report["owner_display_check"]["warm_waveform"], "full-grayscale")
        self.assertTrue(link.report["owner_display_check"]["position_verified"])
        link = make_link(saved=0)
        runner.qualify_owner_panel(link)
        result = link.report["owner_display_check"]
        off = {"enabled": False, "dac_raw": None}
        self.assertEqual(result["restored_lamp"], off)
        self.assertEqual(result["cycles"][0]["lamp_before"], off)
        self.assertEqual(result["cycles"][1]["lamp_after"], off)
        self.assertEqual(result["cycles"][0]["lamp_during"]["disabled_reads"], result["cycles"][0]["lamp_during"]["reads"])
        for failure in (("owner-light-saved-cold", "PASS", lamp_record(0, disabled_reads=0)),
                        ("owner-light-saved-warm", "PASS", lamp_record(0, full=0, partial=1, max=1))):
            with self.subTest(failure=failure), self.assertRaises(runner.Failure) as error:
                runner.qualify_owner_panel(make_link(failure, saved=0))
            self.assertEqual(error.exception.step, failure[0])
        for saved in (46, 63):
            with self.subTest(saved=saved):
                link = make_link(saved=saved)
                runner.qualify_owner_panel(link)
                levels = [c["lamp_during"]["target"] for c in link.report["owner_display_check"]["cycles"]]
                self.assertEqual(levels, [saved, saved, 55, 55, 63, 63])
        for value in ("0,1,10012,1,63", "0,1,10012,0,0"):
            with self.subTest(off=value):
                link = make_link(("owner-panel-saved-cold", "READY", value), saved=0)
                with self.assertRaises(runner.Failure):
                    runner.qualify_owner_panel(link)

    def test_short_diagnostic_cannot_satisfy_the_ten_minute_soak(self):
        self.exercise(idle_sample=True)
        self.assertEqual(self.report["short_idle_sample_ms"],3002)
        self.assertNotIn("idle_timers",self.report)

    def test_publisher_fixture_streams_exact_obfuscated_bytes_and_resumes(self):
        from publisher_font_fixture import build, FONT
        import hashlib, io, zipfile
        from xml.etree import ElementTree
        archive, face = build()
        self.assertEqual(archive,build()[0])
        with zipfile.ZipFile(io.BytesIO(archive)) as book:
            opf = ElementTree.fromstring(book.read("OPS/book.opf"))
            identifier = opf.find(".//*[@id='" + opf.attrib["unique-identifier"] + "']").text
            key = hashlib.sha1(identifier.encode()).digest()
            encoded = bytearray(book.read("OPS/type.otf"))
        plain = FONT.read_bytes()
        self.assertNotEqual(encoded[:1040],plain[:1040])
        self.assertEqual(encoded[1040:],plain[1040:])
        for i in range(1040):
            encoded[i] ^= key[i % len(key)]
        self.assertEqual(encoded,plain)
        serial = SimulatedSerial()
        self.exercise(serial=serial,publisher_font=True)
        self.assertEqual(serial.publisher_bytes,archive)
        self.assertEqual(self.report["publisher_font"]["card_after_reset_sha256"],runner.sha(archive))
        self.assertEqual(self.report["publisher_font"]["resumed_font_sha256"],face)
        self.assertTrue(self.report["owner_restored"])

    def test_publisher_rejects_changed_face_or_passage_and_restores_owner(self):
        for step in ("publisher-decoded", "publisher-resume"):
            with self.subTest(step=step):
                class CorruptObservation(SimulatedSerial):
                    def read_until(self, *_):
                        raw = super().read_until()
                        if self.mode=="fontresume" and (step + " PASS ").encode() in raw:
                            return f"RR1 {RUN} {step} PASS 00000000\n".encode()
                        return raw
                with self.assertRaises(runner.Failure) as error:
                    self.exercise(serial=CorruptObservation(),publisher_font=True)
                self.assertEqual(error.exception.step,"publisher-resume")
                self.assertTrue(self.report["owner_restored"])
                self.assertNotIn("publisher_font",self.report)

    def test_publisher_rejects_corrupted_usb_bytes_before_publication(self):
        class CorruptBytes(SimulatedSerial):
            def write(self, raw):
                if self.mode=="publisher" and len(self.publisher_bytes)==1024:
                    raw = bytes([raw[0]^1]) + raw[1:]
                return super().write(raw)
        with self.assertRaises(runner.Failure) as error:
            self.exercise(serial=CorruptBytes(),publisher_font=True)
        self.assertEqual(error.exception.step,"publisher-card")
        self.assertTrue(self.report["owner_restored"])
        self.assertNotIn("publisher_font",self.report)

    def test_real_timeout_observations_require_an_independent_wake(self):
        class IndependentWake(SimulatedSerial):
            def reset_input_buffer(self):
                if self.mode == "idletimers":
                    raise AssertionError("host reset the reader between automatic sleep and wake")
                super().reset_input_buffer()
        with patch.object(runner.time, "perf_counter", side_effect=[0,600.015]):
            self.exercise(idle_timers=True, serial=IndependentWake())
        self.assertEqual(self.report["idle_timers"], {"ten_minute_elapsed_ms":600012, "host_elapsed_ms":600015,
                         "ten_dispatch_idle_ms":15217, "never_dispatch_idle_ms":15214,
                         "automatic_deep_sleep_wake":"timer", "radio_off_after_wake":True,
                         "never_timer_armed_us":0, "never_wake_source":"uart0", "never_usb_wake_ms":12014})

    def test_idle_timer_rejects_a_reset_or_still_armed_never_timer(self):
        for original, wrong, step in [
                (b"idle-auto-wake PASS timer,radio-off", b"idle-auto-wake FAIL -", "idle-auto-wake"),
                (b"idle-never-armed PASS timer-off,ext0,uart0", b"idle-never-armed FAIL -", "idle-never-armed")]:
            with self.subTest(step=step):
                class WrongWake(SimulatedSerial):
                    def read_until(self, *_):
                        raw = super().read_until()
                        if original in raw:
                            self.lines.clear()
                            self.offer("reset-ready READY -")
                            return raw.replace(original, wrong)
                        return raw
                with patch.object(runner.time, "perf_counter", side_effect=[0,600.015]), self.assertRaises(runner.Failure) as error:
                    self.exercise(serial=WrongWake(), idle_timers=True)
                self.assertEqual(error.exception.step,step)
                self.assertTrue(self.report["owner_restored"])
                self.assertNotIn("idle_timers",self.report)

    def test_accelerated_device_clock_does_not_pass_the_ten_minute_soak(self):
        with patch.object(runner.time, "perf_counter", side_effect=[0,2.5]), self.assertRaises(runner.Failure) as error:
            self.exercise(idle_timers=True)
        self.assertEqual(error.exception.step,"idle-10-expiry")
        self.assertTrue(self.report["owner_restored"])

    def test_touch_loop_restart_fails_before_next_tap(self):
        class RestartOnFind(SimulatedSerial):
            def read_until(self, *_):
                value = super().read_until()
                if b"touch-find PASS" in value:
                    return b"RR1 WAIT\n"
                return value
        with self.assertRaises(runner.Failure) as error:
            self.exercise(serial=RestartOnFind())
        self.assertEqual(error.exception.step, "touch-find")
        self.assertEqual(self.report["touch_loop"]["status"], "FAIL")
        self.assertTrue(self.report["owner_restored"])

    def test_touch_loop_requires_partial_refresh_on_typing(self):
        class FullOnlyKeyboard(SimulatedSerial):
            def read_until(self, *_):
                value = super().read_until()
                if b"touch-letter PASS " in value:
                    n = runner.TOUCH_STEPS.index("letter")
                    return f"RR1 {RUN} touch-letter PASS 8000,{2*n},{n},1,1,5,{n+1}\n".encode()
                return value
        with self.assertRaises(runner.Failure) as error:
            self.exercise(serial=FullOnlyKeyboard())
        self.assertEqual(error.exception.step, "touch-letter")
        self.assertIn("partial refresh", error.exception.reason)
        self.assertTrue(self.report["owner_restored"])

    def test_verified_frames_are_required_for_touch_loop(self):
        link = runner.Link(SimulatedSerial(), RUN, {"events": []})
        link.frames = SimpleNamespace(saved=runner.TOUCH_FRAMES - {"find"}, feed=lambda raw: False)
        with patch.object(runner.time, "sleep"), self.assertRaises(runner.Failure) as error:
            runner.touch_loop(link, ELF)
        self.assertEqual(error.exception.step, "touch-frames")
        self.assertEqual(link.report["touch_loop"]["status"], "FAIL")

    def test_return_from_real_light_sleep_is_required(self):
        class NoLightWake(SimulatedSerial):
            def read_until(self, *_):
                raw = super().read_until()
                if b"touch-forward PASS" in raw:
                    return f"RR1 {RUN} touch-forward PASS 18500,4,2,1,0,4,4\n".encode()
                return raw
        with self.assertRaises(runner.Failure) as error:
            self.exercise(serial=NoLightWake())
        self.assertEqual(error.exception.step, "touch-forward")
        self.assertIn("light sleep", error.exception.reason)

    def test_frame_crc_failure_reports_sanitized_capture_step(self):
        from reader_trace import FixtureFrames
        with tempfile.TemporaryDirectory() as tmp:
            serial = SimulatedSerial()
            link = runner.Link(serial, RUN, {"events": []})
            link.stage = "touchloop"
            link.frames = FixtureFrames(tmp, RUN)
            serial.lines.extend([f"RRFRAME {RUN} BEGIN book 758 1024\n".encode(),
                                 f"RRFRAME {RUN} DATA 0 ff00\n".encode(),
                                 f"RRFRAME {RUN} END private-material\n".encode()])
            with self.assertRaises(runner.Failure) as error:
                link.wait("touch-previous")
            self.assertEqual(error.exception.step, "touch-frames")
            self.assertNotIn("private-material", str(error.exception))
            self.assertFalse(list(Path(tmp).iterdir()))

    def test_final_demo_restart_before_dispatcher_is_a_failure(self):
        class NoLiveMenu(SimulatedSerial):
            def read_until(self, *_):
                raw = super().read_until()
                if self.mode == "demo" and raw.startswith(b"RRTRACE app"):
                    return b"RR1 WAIT\n"
                return raw
        with self.assertRaises(runner.Failure) as error:
            self.exercise(serial=NoLiveMenu())
        self.assertEqual(error.exception.step, "dispatcher")
        self.assertFalse(self.report.get("owner_restored", False))

    def test_review_listener_handoff_requires_live_owner_and_passing_suites(self):
        report = {"offline": "PASS", "network": "PASS", "touch_loop": {"status": "PASS"},
                  "owner_restored": True, "dispatcher_ready": [{"boot": "demo"}]}
        serial = SimpleNamespace(fileno=lambda: 41)
        with patch("reader_trace.start_review_listener", create=True) as start:
            runner.start_review(serial, report, Path("review.jsonl"))
            start.assert_called_once_with(41, Path("review.jsonl"))
            self.assertEqual(report["review_listener"], "STARTED")
            report["touch_loop"]["status"] = "FAIL"
            with self.assertRaises(runner.Failure):
                runner.start_review(serial, report, Path("other.jsonl"))
            self.assertEqual(start.call_count, 1)

    def test_review_listener_accepts_only_an_explicit_offline_run_on_the_owner_profile(self):
        serial = SimpleNamespace(fileno=lambda: 41)
        report = {"qualification_scope": "offline-only", "offline": "PASS", "network": "NOT RUN",
                  "touch_loop": {"status": "PASS"}, "owner_restored": True, "dispatcher_ready": [{"boot": "owner"}]}
        with patch("reader_trace.start_review_listener") as start:
            runner.start_review(serial, report, Path("review.jsonl"))
            for change in ({"qualification_scope": None}, {"network": "BLOCKED"}, {"network": "PASS"},
                           {"offline": "FAIL"}, {"owner_restored": False}, {"dispatcher_ready": [{"boot": "demo"}]}):
                with self.subTest(change=change), self.assertRaises(runner.Failure):
                    runner.start_review(serial, {**report, **change}, Path("review.jsonl"))
            start.assert_called_once_with(41, Path("review.jsonl"))

    def test_standard_suite_rejects_lost_physical_axis_irq(self):
        for mask in (0, 1, 2):
            with self.subTest(mask=mask):
                class MissingInterrupt(SimulatedSerial):
                    def read_until(self, *_):
                        return super().read_until().replace(b"touch-sensor-check OBSERVED 3,3,",
                            f"touch-sensor-check OBSERVED 3,{mask},".encode())
                with self.assertRaises(runner.Failure) as error:
                    self.exercise(extended=False, serial=MissingInterrupt())
                self.assertEqual(error.exception.step, "touch-sensor-irq")
                self.assertTrue(self.report["owner_restored"])

    def test_sufficient_stack_is_required_after_queries_and_after_gestures(self):
        sensor = {"verified_resolution_axes_mask": 3, "observed_irq_axes_mask": 3,
                  "worker_stack_low_water_bytes": 1024}
        gestures = {"status": "PASS", "worker_stack_low_water_bytes": 1024}
        report = {"touch_sensor": sensor, "gesture_vectors": gestures}
        runner.validate_physical_sensor(report)
        for checkpoint in ("touch_sensor", "gesture_vectors"):
            for margin in (0, 1023):
                with self.subTest(checkpoint=checkpoint, margin=margin):
                    invalid = dict(report)
                    invalid[checkpoint] = dict(invalid[checkpoint], worker_stack_low_water_bytes=margin)
                    with self.assertRaises(runner.Failure) as error:
                        runner.validate_physical_sensor(invalid)
                    self.assertEqual(error.exception.step, "touch-worker-stack")

    def test_complete(self):
        self.exercise()
        self.assertTrue(self.report["owner_restored"])
        self.assertEqual(self.report["offline"], "PASS")
        self.assertEqual(self.report["network"], "PASS")
        self.assertEqual(self.report["capacity"], "PASS")

    def test_offline_only_finishes_selected_checks_without_touching_a_network_profile_or_socket(self):
        stages = []
        with (patch.object(runner, "load_station", side_effect=AssertionError("opened station profile")),
              patch.object(runner, "load_fixture", side_effect=AssertionError("opened LAN profile")),
              patch.object(runner.socket, "socket", side_effect=AssertionError("opened network socket")),
              patch.object(runner, "network_params", side_effect=AssertionError("sent network parameters")),
              patch.object(runner, "qualify_interactions", side_effect=lambda link, elf: stages.append("interactions")),
              patch.object(runner, "qualify_owner_panel", side_effect=lambda link: stages.append(link.stage)),
              patch.object(runner, "observe_owner_dispatcher", side_effect=lambda link: stages.append(link.stage)),
              patch.object(runner.time, "perf_counter", side_effect=[0, 600.015])):
            self.exercise(offline_only=True, interaction_checks=True, extended=True, publisher_font=True, idle_timers=True)
        self.assertEqual(stages, ["interactions", "ownerpanel", "owner"])
        self.assertEqual(self.report["network"], "NOT RUN")
        self.assertFalse({"download_verification", "network_reconnects", "browser_upload_route", "catalog_assertions",
                          "temporary_ap", "lan_fixture_counts"} & self.report.keys())
        self.assertEqual(self.report["offline"], "PASS")
        self.assertEqual(self.report["touch_loop"]["status"], "PASS")
        self.assertEqual(self.report["capacity"], "PASS")
        self.assertEqual(self.report["publisher_font"]["status"], "PASS")
        self.assertEqual(self.report["idle_timers"]["host_elapsed_ms"], 600015)
        self.assertEqual(self.report["cleanup"], "PASS")
        self.assertTrue(self.report["owner_restored"])
        self.assertEqual(self.report["dispatcher_ready"][-1]["boot"], "owner")

    def test_network_only_still_requires_the_lan_fixture(self):
        self.exercise(network_only=True, extended=False)
        self.assertEqual(self.report["network"], "PASS")
        self.assertEqual(self.report["offline"], "NOT RUN")
        with self.assertRaises(runner.Failure) as error:
            self.exercise(network_only=True, extended=False, network=False)
        self.assertEqual(error.exception.status, "BLOCKED")

    def test_resume_diagnostic_uses_the_original_extended_setup_and_restores_owner_after_timeout(self):
        with (patch.object(runner, "load_station", side_effect=AssertionError("opened network profile")),
              patch.object(runner, "qualify_interactions", side_effect=runner.Failure("resumeui-complete", "timed out")),
              self.assertRaises(runner.Failure)):
            self.exercise(extended=False, offline_only=True, interaction_checks=True, resume_diagnostic=True)
        boots = [e["boot"] for e in self.report["events"] if e["step"] == "identity"]
        self.assertEqual(boots, ["owner", "extstart", "resume", "touchloop", "sleep", "wake", "storage", "cleanup", "owner"])
        self.assertEqual(self.report["cleanup"], "PASS")
        self.assertTrue(self.report["owner_restored"])
        self.assertEqual(self.report["network"], "NOT RUN")

    def test_offline_cli_marks_network_not_run_even_when_qualification_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            argv = ["runner", "--offline-only", "--build-dir", temp, "--reports", temp, "--port", "unused",
                    "--expected-mac", "02:00:00:00:00:01", "--backup", "unused", "--backup-sha256", ELF, "--test-only"]
            with (patch.object(sys, "argv", argv), patch("builtins.print"),
                  patch.object(runner, "build_image", side_effect=runner.Failure("build-image", "fixture failure"))):
                self.assertEqual(runner.main(), 1)
            report = json.loads(next(Path(temp).glob("*.json")).read_text())
            self.assertEqual((report["qualification_scope"], report["status"], report["network"]),
                             ("offline-only", "FAIL", "NOT RUN"))
            for conflict in ("--network-only", "--reconnects", "--demo-only", "--owner-check"):
                with (self.subTest(conflict=conflict), patch.object(sys, "argv", [*argv, conflict]),
                      patch.object(sys, "stderr", io.StringIO()), self.assertRaises(SystemExit) as error):
                    runner.main()
                self.assertEqual(error.exception.code, 2)

    def failure(self, inject, step):
        with self.assertRaises(runner.Failure) as error:
            self.exercise(inject)
        self.assertEqual(error.exception.step, step)
        self.assertTrue(self.report["owner_restored"])

    def test_demo_rearm_waits_for_natural_wake(self):
        with tempfile.TemporaryDirectory() as temp:
            profile = Path(temp)/"public.json"
            profile.write_text('{"url":"https://192.168.1.1:443/root","ca_pem":"-----BEGIN CERTIFICATE-----","sha256":"' + ELF + '"}')
            serial = SimulatedSerial()
            serial.lines.append(b"RR1 WAIT\n")
            report = {"events": []}
            link = runner.Link(serial, RUN, report, mac="02:00:00:00:00:01")
            with (patch.object(serial, "reset_input_buffer", side_effect=AssertionError("must not reset")),
                 patch("builtins.print")):
                runner.rearm_demo(link, ELF, SimpleNamespace(lan_profile=profile, station_profile=None))
            self.assertTrue(report["demo_ready"])

    def test_mismatch(self): self.failure("image", "identity")
    def test_wrong_resume(self): self.failure("resume", "resume")
    def test_missing_fixture(self): self.failure("missing", "fixture-count")
    def test_usb_loss(self): self.failure("serial", "fixture-count")

    def test_usb_reopen_reset_and_one_scoped_cleanup_retry(self):
        class ResettingBridge(SimulatedSerial):
            failed_once = False

            def open(self):
                super().open()
                self.reset_input_buffer()

            def write(self, raw):
                if raw.startswith(b"MATCH ") and self.mode == "cleanup" and not self.failed_once:
                    self.failed_once = True
                    self.lines.clear()
                    self.offer("i2c-after-display FAIL -", "reset-ready READY -")
                    return len(raw)
                return super().write(raw)

        with self.assertRaises(runner.Failure) as error:
            self.exercise("serial", serial=ResettingBridge())
        self.assertEqual(error.exception.step, "fixture-count")
        self.assertTrue(self.report["usb_reopen_reset_before_park"])
        self.assertEqual(self.report["cleanup_first_startup_failure"]["step"], "i2c-after-display")
        self.assertEqual(self.report["cleanup"], "PASS")
        self.assertTrue(self.report["owner_restored"])

    @unittest.skipUnless(hasattr(runner.socket, "SO_BINDTODEVICE"), "Linux interface pinning")
    def test_browser_client_binds_before_connect(self):
        conn = runner.InterfaceHTTPConnection("192.168.1.23", 80, "wlan0", "192.168.1.1", timeout=12)
        with patch.object(runner.socket, "socket") as constructor:
            conn.connect()
            self.assertEqual(constructor.return_value.method_calls, [
                call.settimeout(12), call.setsockopt(runner.socket.SOL_SOCKET,
                    runner.socket.SO_BINDTODEVICE, b"wlan0\0"), call.bind(("192.168.1.1", 0)),
                call.connect(("192.168.1.23", 80))])
            conn.close()

    def test_browser_selects_which_fixture_route_can_read_before_post(self):
        import lan_catalog
        refused, verified = Mock(), Mock()
        refused.request.side_effect = ConnectionRefusedError()
        token="a"*32
        request_id="b"*32
        receipt={}
        def response():
            method,path,*optional=verified.request.call_args.args
            res=Mock(status=200)
            if path == "/": body=b"<html><title>Local book transfer</title></html>"
            elif path == "/pair":
                self.assertEqual(optional,["394817",{"Origin":"http://192.168.1.23","Content-Type":"text/plain"}])
                body=runner.json.dumps({"token":token}).encode()
            elif path == "/intake":
                book,headers=optional
                self.assertEqual(headers["Authorization"],"Bearer "+token)
                self.assertEqual(headers["X-Request-ID"],request_id)
                self.assertNotEqual(book,runner.FIXTURE.read_bytes())
                with runner.zipfile.ZipFile(runner.io.BytesIO(book)) as epub:
                    self.assertIn("META-INF/container.xml",epub.namelist())
                receipt.update(state="added",digest=runner.sha(book))
                body=runner.json.dumps(receipt).encode()
            elif path == "/status" and optional[-1].get("Authorization"):
                self.assertEqual(optional[-1]["X-Request-ID"],request_id)
                if not receipt:
                    res.status=404
                body=runner.json.dumps(receipt or {"error":"No completed receipt."}).encode()
            elif path == "/status":
                res.status=403; body=b""
            else:
                res.status=404; body=b""
            res.read.return_value=body
            return res
        verified.getresponse.side_effect=response
        routes = [("eth-test","192.168.1.3"), ("wifi-test","192.168.1.4")]
        with (patch.object(lan_catalog,"upload_routes",return_value=routes),
              patch.object(runner.secrets,"token_hex",return_value=request_id),
              patch.object(runner,"InterfaceHTTPConnection",side_effect=[refused,verified]) as connect):
            result=runner.upload("192.168.1.23:80,394817", SimpleNamespace())
        self.assertEqual(connect.call_args_list,[call("192.168.1.23",80,nic,src,timeout=4) for nic,src in routes])
        self.assertEqual(refused.request.call_args_list,[call("GET","/",None,{})])
        self.assertEqual(result["sha256"],receipt["digest"])
        self.assertEqual([c.args[1] for c in verified.request.call_args_list],
                         ["/","/rr-a.epub","/upload/rr-upload.epub","/status","/pair","/status","/intake","/status","/status"])

    def test_browser_route_fallback_one_use_pairing_and_lost_intake_receipts(self):
        import lan_catalog
        routes = [("eth-test", "192.168.1.3"), ("wifi-test", "192.168.1.4")]
        fixture = SimpleNamespace(interfaces=["wifi-test", "eth-test"])
        challenge, token, request_id = "394817", "a"*32, "b"*32
        for scenario in ("unpaired-status", "pair-connect", "lost-pair", "lost-added", "lost-before-add", "refused-receipt", "unrelated-404"):
            with self.subTest(scenario=scenario):
                pairs, uploads, records, trace = [], [], {}, []
                calls = []
                def connect(host, port, nic, source, timeout):
                    calls.append(nic)
                    connection = Mock()
                    if nic == "wifi-test" and scenario == "pair-connect":
                        connection.connect.side_effect = TimeoutError()
                    def response():
                        method, path, body, headers = connection.request.call_args.args
                        status, result = 200, b""
                        if path == "/":
                            result = b"<title>Local book transfer</title>"
                        elif path == "/pair":
                            pairs.append((nic, body))
                            if scenario == "lost-pair":
                                raise TimeoutError()
                            result = json.dumps({"token": token}).encode()
                        elif headers.get("Authorization"):
                            self.assertEqual(headers["Origin"], "http://192.168.1.23")
                            self.assertEqual(headers["Authorization"], "Bearer " + token)
                            self.assertEqual(headers["X-Request-ID"], request_id)
                            if path == "/intake":
                                uploads.append((nic, body))
                                if scenario in ("lost-before-add", "refused-receipt", "unrelated-404") and len(uploads) == 1:
                                    raise TimeoutError()
                                records[request_id] = {"state": "added", "digest": runner.sha(body)}
                                if scenario == "lost-added" and len(uploads) == 1:
                                    raise TimeoutError()
                            if scenario == "refused-receipt" and uploads:
                                status = 403
                            elif request_id not in records:
                                status = 404
                            result = json.dumps(records.get(request_id, {"error": "No completed receipt."})).encode()
                            if scenario == "unrelated-404" and uploads:
                                result = b'{"error":"Unknown endpoint."}'
                        elif path == "/status":
                            self.assertEqual(headers["Origin"], "http://192.168.1.23")
                            if scenario == "unpaired-status" and nic == "wifi-test":
                                raise TimeoutError()
                            status = 403
                        else:
                            self.assertEqual(headers["Origin"], "http://192.168.1.23")
                            status = 404
                        reply = Mock(status=status)
                        reply.read.return_value = result
                        return reply
                    connection.getresponse.side_effect = response
                    return connection

                with (patch.object(lan_catalog, "upload_routes", return_value=routes),
                      patch.object(runner.secrets, "token_hex", return_value=request_id),
                      patch.object(runner, "InterfaceHTTPConnection", side_effect=connect)):
                    if scenario in ("lost-pair", "refused-receipt", "unrelated-404"):
                        with self.assertRaises(runner.Failure) as error:
                            runner.upload("192.168.1.23:80,"+challenge, fixture, observations=trace)
                        expected = {"lost-pair":"pair response timeout", "refused-receipt":"receipt unavailable",
                                    "unrelated-404":"unrecognized missing receipt"}
                        self.assertIn(expected[scenario], error.exception.reason)
                    else:
                        result = runner.upload("192.168.1.23:80,"+challenge, fixture, observations=trace)
                        self.assertEqual(result["sha256"], records[request_id]["digest"])
                        self.assertEqual(result["state"], "added")
                        self.assertEqual(len(records), 1)
                fallback = scenario in ("unpaired-status", "pair-connect")
                self.assertEqual(calls, ["wifi-test", "eth-test"] if fallback else ["wifi-test"])
                self.assertEqual(pairs, [("eth-test" if fallback else "wifi-test", challenge)])
                self.assertEqual(len(uploads), 0 if scenario == "lost-pair" else 2 if scenario == "lost-before-add" else 1)
                if len(uploads) == 2:
                    self.assertEqual(uploads[0], uploads[1])
                if fallback:
                    self.assertTrue(any(s["route"] == 1 and s.get("error") == "timeout" for s in trace))
                for sensitive in (challenge, token, request_id, "192.168", "wifi-test", "eth-test"):
                    self.assertNotIn(sensitive, json.dumps(trace))

    def test_browser_checks_interface_source_and_subnet(self):
        import lan_catalog
        ip = runner.ipaddress
        fixture = SimpleNamespace(url="https://192.168.1.4:9999/demo", interfaces=["wifi-test","eth-test"], interface=None)
        values = {name: ip.IPv4Interface(addr) for name,addr in
                  [("wifi-test","192.168.1.4/24"), ("eth-test","192.168.1.3/24")]}
        with (patch.object(lan_catalog,"interface_ipv4",side_effect=values.__getitem__),
              patch.object(lan_catalog,"upload_interface",return_value="eth-test")):
            routes = lan_catalog.upload_routes(fixture,ip.IPv4Address("192.168.1.23"))
            self.assertEqual(routes,[("eth-test","192.168.1.3"),("wifi-test","192.168.1.4")])
            with self.assertRaises(ValueError):
                lan_catalog.upload_routes(fixture,ip.IPv4Address("192.168.2.23"))

    def test_panic_evidence_excludes_serial_payload(self):
        report = {"events": []}
        serial = SimulatedSerial()
        link = runner.Link(serial, RUN, report)
        serial.lines.extend([b"Guru Meditation Error: Core 0 panic'ed (LoadProhibited)\n",
                             b"PC : 0x40012345 A3: 0xbeefcafe personal data\n",
                             b"Backtrace: 0x40012345:0x3ffa0000 0x40014444:0x3ffd0000\n",
                             b"rst:0xc (SW_CPU_RESET), extra text\n", b"RR1 WAIT\n"])
        with self.assertRaises(runner.Failure):
            link.wait("app-ready")
        self.assertEqual(report["diagnostics"], [{"boot": "", "exception": "LoadProhibited"},
                         {"boot": "", "PC": "0x40012345"}, {"boot": "", "backtrace_pc": ["0x40012345", "0x40014444"]},
                         {"boot": "", "reset_code": "0xc"}])

    def test_i2c_evidence_uses_departing_stage_during_shutdown(self):
        report = {"events": []}
        link = runner.Link(SimulatedSerial(), RUN, report)
        link.stage = "resume"
        link.diagnostic(b"RR-I2C display-off 0,1,0,0\n", "start")
        link.diagnostic(b"RR-I2C clear 1,1,0,9\n")
        link.diagnostic(b"RR-I2C other 1,1,0,0 private data\n")
        self.assertEqual(report["diagnostics"], [
            {"boot": "start", "i2c": {"stage": "display-off", "sda": 0, "scl": 1,
                                      "observed_edges": 0, "clear_pulses": 0}},
            {"boot": "resume", "i2c": {"stage": "clear", "sda": 1, "scl": 1,
                                       "observed_edges": 0, "clear_pulses": 9}}])

    def test_card_digest_is_independently_compared(self):
        report = {"events": [], "download_verification": {"fixture_sha256": ELF}}
        serial = SimulatedSerial()
        serial.offer("download-sha256 OBSERVED " + "9" * 64)
        link = runner.Link(serial, RUN, report)
        with self.assertRaises(runner.Failure) as error:
            link.wait("download-open")
        self.assertEqual(error.exception.step, "download-sha256")
        self.assertEqual(report["download_verification"]["card_before_reset_sha256"], "9" * 64)

    def test_reconnects_preserves_standard_offline_suite(self):
        self.exercise(extended=False, reconnects=True)
        self.assertEqual(self.report["offline"], "PASS")
        self.assertEqual(self.report["network_reconnects"], 10)
        self.assertEqual(self.report["network"], "PASS")
        self.assertNotIn("capacity", self.report)
        self.assertEqual(self.report["sleep_and_controls"], "PASS")

    def test_browser_failure_parks_before_cleanup(self):
        with self.assertRaises(runner.Failure) as error:
            self.exercise(upload_error=runner.Failure("upload-route", "unreachable"))
        self.assertEqual(error.exception.step, "upload-route")
        self.assertTrue(self.report["upload_abort_sent"])
        self.assertTrue(self.report["owner_restored"])
        self.assertEqual(self.report["cleanup"], "PASS")
        self.assertTrue(any(e["step"] == "reset-ready" and e["boot"] == "netstress"
                            for e in self.report["events"]))

    def test_blocked_wifi_preserves_offline_result(self):
        with self.assertRaises(runner.Failure) as error:
            self.exercise(network=False)
        self.assertEqual(error.exception.status, "BLOCKED")
        self.assertEqual(self.report["offline"], "PASS")
        self.assertTrue(self.report["owner_restored"])


if __name__ == "__main__":
    unittest.main()
