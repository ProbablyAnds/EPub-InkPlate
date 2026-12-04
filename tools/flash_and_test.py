#!/usr/bin/env python3
"""Flash only the factory app on the registered original 6PLUS and verify the running reader."""
import argparse
import contextlib
import errno
import fcntl
import hashlib
import http.client
import io
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from collections import deque
from types import SimpleNamespace
from urllib.parse import urlsplit

import lan_catalog
import online_measurements

FACTORY = 0x10000
SLOT = 0x3F0000
NETWORK_CHECKS = {"ui-title", "isolation", "root", "redirect", "redirect-origin", "untrusted-ca",
                  "collection", "pagination", "interrupted", "denied", "damaged", "storage", "cancel",
                  "ui-import", "duplicate", "digest", "index"}
FIXTURE = Path(__file__).resolve().parents[1] / "src/embed/rr-a.epub"
TOUCH_FRAMES = {"book", "book-menu", "shelf", "find", "results"}
FRAME_LABELS = {"touchloop": TOUCH_FRAMES, "feedback": {"busy-wait"}, "network": {"download-source"},
                "netstress": {"download-source"}, "downloaded": {"download-restored"},
                "native": {"download-source"}, "nativeres": {"download-restored"}}


class Failure(Exception):
    def __init__(self, step, reason, status="FAIL"):
        super().__init__(reason)
        self.step, self.reason, self.status = step, reason, status


def require(condition, step, reason):
    if not condition:
        raise Failure(step, reason)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def build_image(build):
    args = json.loads((build / "flasher_args.json").read_text())
    desc = json.loads((build / "project_description.json").read_text())
    require(desc["target"] == "esp32" and re.search(r"-I6P-", desc["project_version"]),
            "build-target", "build must identify a classic ESP32 I6P")
    app = args["app"]
    require(int(app["offset"], 0) == FACTORY and
            args["flash_files"].get(app["offset"]) == app["file"], "build-target", "factory mapping differs")
    image = (build / app["file"]).resolve()
    data = image.read_bytes()
    require(256 < len(data) <= SLOT and data[0] == 0xe9 and data[23] == 1 and
            data[-32:].hex() == sha(data[:-32]), "build-image", "incorrect ESP image size, header or digest")
    require(data[32:36] == bytes.fromhex("3254cdab") and b"-I6P-" in data[48:80],
            "build-target", "application descriptor differs from the I6P project")
    elf_digest = data[176:208].hex()
    require(elf_digest == sha((build / desc["app_elf"]).read_bytes()),
            "build-image", "application descriptor differs from the build ELF")
    table_entry = args["partition-table"]
    require(int(table_entry["offset"], 0) == 0x8000, "partition", "unexpected partition table offset")
    table = (build / table_entry["file"]).read_bytes()
    parts = {}
    for pos in range(0, len(table) - 31, 32):
        magic, typ, sub, offset, size, label, flags = struct.unpack_from("<HBBII16sI", table, pos)
        if magic != 0x50aa:
            break
        parts[label.rstrip(b"\0")] = (typ, sub, offset, size, flags)
    require(parts == {b"nvs": (1, 2, 0x9000, 0x4000, 0), b"otadata": (1, 0, 0xd000, 0x2000, 0),
                      b"phy_init": (1, 1, 0xf000, 0x1000, 0), b"factory": (0, 0, FACTORY, SLOT, 0)},
            "partition", "partition map differs from stock 4 MiB reader")
    return image, table, elf_digest, sha(data), desc["project_version"]


def esptool(args, command, timeout=450):
    # Logs from esptool may contain hardware identifiers. Never export its raw output.
    try:
        p = subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "--port",
                            args.port, "--baud", str(args.baud), *command], capture_output=True,
                           timeout=timeout, text=True, errors="replace")
    except subprocess.TimeoutExpired:
        raise Failure(command[0], "esptool timed out") from None
    require(p.returncode == 0, command[0], "esptool failed (check the port, build and activated SDK)")
    return p.stdout + p.stderr


def identify_and_flash(args, image, table):
    dump = args.backup.read_bytes()
    require(len(dump) == 0x400000 and sha(dump) == args.backup_sha256,
            "backup", "current-reader full backup size or SHA-256 differs")
    require(dump[0x8000:0x8000 + len(table)] == table and b"-I6P-" in dump[FACTORY+48:FACTORY+80],
            "backup", "backup lacks matching working I6P or stock partition map")
    require(re.fullmatch(r"(?:[a-f\d]{2}:){5}[a-f\d]{2}", args.expected_mac.lower()),
            "identity", "invalid registered reader MAC")
    detected = esptool(args, ["flash_id"]).lower()
    require(re.search(r"mac:\s*" + re.escape(args.expected_mac.lower()) + r"\b", detected) and
            re.search(r"detected flash size:\s*4\s*mb", detected), "identity",
            "chip MAC or 4 MiB flash size differs from the registered reader")
    with tempfile.TemporaryDirectory() as tmp:
        observed = Path(tmp) / "partition.bin"
        esptool(args, ["read_flash", "0x8000", str(len(table)), str(observed)])
        require(observed.read_bytes() == table, "partition", "device partition table differs")
    if not args.test_only:
        esptool(args, ["write_flash", "--flash_size", "keep", hex(FACTORY), str(image)])
    esptool(args, ["verify_flash", hex(FACTORY), str(image)])


class Link:
    def __init__(self, serial, run, report, live=False, mac=None, frame_dir=None, owner_reference=None):
        self.s, self.run, self.report = serial, run, report
        self.fixture_nonce = run
        self.owner_reference = owner_reference
        if owner_reference is not None:
            report["owner_reference"] = owner_reference.result
        self.overall = time.monotonic() + 720
        self.trace = report["events"]
        self.stage = ""
        self.live = live
        self.mac = mac
        self.pending_reboot = False
        self.disconnected = False
        self.reopened = False
        self.delay_match = False
        self.frame_dir = frame_dir
        self.frames = None
        self.recent_fixture_events = deque(maxlen=32)
        self.resume_trace_start = 0.0
        self.matched_elf = None
        self.unexpected_wait = None
        self.recovery_saw_loop = False
        self.native_cold = None
        self.cold_uart_buffer = bytearray()
        self.software_fallback = None
        self.observing_fallback = False
        self.native_handshake = None
        self.native_panel_busy = False
        self.online_journey = None

    def reconnect(self):
        if self.software_fallback is not None:
            self.software_fallback.record["interrupted"] = True
        self.s.close()
        deadline = time.monotonic() + 45
        while True:
            try:
                self.s.open()
                self.disconnected = False
                self.reopened = True
                self.pending_reboot = True
                return
            except OSError:
                if time.monotonic() >= deadline:
                    raise Failure("serial-reconnect", "registered USB port did not return") from None
                time.sleep(.5)

    def send(self, line):
        try:
            self.s.write(line.encode("ascii") + b"\n")
            self.s.flush()
        except OSError:
            self.disconnected = True
            raise Failure(self.stage or "serial", "USB serial write failed") from None

    def pulse_reset(self):
        cold = self.native_cold
        if self.observing_fallback:
            self.software_fallback.record["host_en_pulses"] += 1
            raise Failure("native-cold-control", "unexpected EN pulse during unforced software fallback")
        if cold is not None:
            cold.check_park(require)
        self.s.dtr = False
        self.s.rts = True
        try:
            if cold is None:
                time.sleep(.15)
                self.s.reset_input_buffer()
            else:
                cold.assert_en()
                # Begin the purge with EN held low. Give the USB bridge the
                # full hold interval before it can receive the new ROM banner.
                if "software_control" in cold.record:
                    require(self.s.in_waiting == 0, "native-cold-reset", "activity at hardware reset assertion")
                self.s.reset_input_buffer()
                self.cold_uart_buffer.clear()
                if "software_control" in cold.record:
                    cold.record["during_en"] = self.quiet_uart(22)
                else:
                    time.sleep(.15)
                pending = self.s.in_waiting
                require(0 <= pending <= 8192 and (not pending or len(self.s.read(pending)) == pending)
                        and self.s.in_waiting == 0, "native-cold-reset", "UART did not quiesce while EN was asserted")
                cold.record["uart_capture"] = dict(discarded_during_en=pending, bytes=0, unknown_pre_wait_lines=0,
                                                   bytes_first_750ms=0, bytes_first_2s=0, release_parser=2,
                                                   early_lines=[], early_lines_omitted=0)
        finally:
            self.s.rts = False
        if cold is not None:
            cold.release_en()

    def quiet_uart(self, seconds):
        """Observe the UART throughout an interval where the parked app or held board must remain quiet."""
        start = previous = time.monotonic_ns()
        deadline = start + seconds * 1_000_000_000
        reads = longest = 0
        while previous < deadline:
            data = self.s.read(min(2048, max(1, self.s.in_waiting)))
            now = time.monotonic_ns()
            longest = max(longest, (now - previous + 999) // 1000)
            reads += 1
            require(not data and longest <= 1_000_000, "native-cold-reset",
                    "unexpected activity or gap during UART inhibition check")
            previous = now
        return dict(span_us=(previous - start) // 1000, reads=reads, max_gap_us=longest, bytes=0)

    def cold_uart_line(self):
        """Capture short reads, CR-only ROM records and a coalesced application WAIT."""
        cold, data = self.native_cold, self.cold_uart_buffer
        while True:
            boundary = re.search(br"[\r\n]", data)
            if boundary:
                end = boundary.start()
                raw = bytes(data[:end])
                del data[:end + 1]
                if raw:
                    if not cold.wait_seen:
                        from cold_reset import release_line
                        # Normal IDF application logs can follow a silent ROM. Bare
                        # partial boot text can never contribute to the silent alternative.
                        observation = release_line(raw, False)
                        capture = cold.record["uart_capture"]
                        elapsed = (time.monotonic_ns() - cold.release_ns) // 1000
                        if elapsed <= 750_000:
                            # Summaries help locate early receive damage without retaining ROM or application strings.
                            if len(capture["early_lines"]) < 32:
                                capture["early_lines"].append(dict(after_en_us=elapsed, length=len(raw),
                                    nonprinting=sum(byte < 32 or byte > 126 for byte in raw),
                                    kind=observation["event"] if observation else "unclassified"))
                            else:
                                capture["early_lines_omitted"] += 1
                        if observation is None and not re.fullmatch(
                                rb"(?:\x1b\[[0-9;]{1,12}m)?[IEWD] \([0-9]{1,10}\) [A-Za-z0-9_.-]{1,40}: [^\r\n]{0,1800}", raw):
                            capture["unknown_pre_wait_lines"] += 1
                    return raw
                continue
            if not data and cold.wait_seen:
                return self.s.read_until(b"\n", 2048)
            require(len(data) < 2048, "native-cold-reset", "unterminated UART record in cold boot")
            count = min(2048 - len(data), max(1, self.s.in_waiting))
            chunk = self.s.read(count)
            if not chunk:
                return b""  # Keep the partial record for the next read.
            data.extend(chunk)
            if not cold.wait_seen:
                elapsed = (time.monotonic_ns() - cold.release_ns) // 1000
                capture = cold.record["uart_capture"]
                capture.setdefault("first_byte_us", elapsed)
                capture["bytes"] += len(chunk)
                if elapsed <= 750_000:
                    capture["bytes_first_750ms"] += len(chunk)
                if elapsed <= 2_000_000:
                    capture["bytes_first_2s"] += len(chunk)

    def boot(self, stage, elf, *, reset=None):
        self.online_journey = None
        self.native_handshake = None
        self.native_panel_busy = False
        previous = self.stage
        self.native_cold = None
        self.cold_uart_buffer.clear()
        self.observing_fallback = False
        if stage == "native" and getattr(self, "defer_node_revocation", False):
            require(previous == "nativeprep" and self.run == self.fixture_nonce and self.matched_elf == elf and
                    reset is None and self.pending_reboot and not self.disconnected and not self.reopened and
                    self.trace and self.trace[-1] == dict(boot="nativeprep", step="preflight-complete", status="PASS", value="-"),
                    "native-cold-control", "unforced reset control requires a completed same-run preflight")
            from cold_reset import SoftwareFallback
            self.software_fallback = SoftwareFallback(self.fixture_nonce, elf)
            self.observing_fallback = True
            verification = self.report["native_qualification"]["download_verification"]
            verification["software_reset_control"] = self.software_fallback.record
        if stage == "nativeres":
            require(previous == "native" and self.run == self.fixture_nonce and self.matched_elf == elf and
                    reset is None and self.pending_reboot and not self.disconnected and not self.reopened and
                    self.trace and self.trace[-1]["boot"] == "native" and self.trace[-1]["step"] == "download-save" and
                    self.trace[-1]["status"] == "PASS", "native-cold-reset",
                    "cold resume must follow the same reader's verified native download and saved passage")
            from cold_reset import BootTrace
            self.native_cold = BootTrace(self.fixture_nonce, elf)
            if self.software_fallback is not None:
                from cold_reset import control_duration
                control_duration(self.software_fallback.record, self.fixture_nonce, elf, require)
                self.native_cold.record["software_control"] = self.software_fallback.record
            self.report["native_qualification"]["download_verification"]["cold_boot_evidence"] = self.native_cold.record
        window, self.unexpected_wait = self.unexpected_wait, None
        recovery = None
        if (stage == "cleanup" and reset is None and window is not None and not self.pending_reboot and
                not self.disconnected and not self.reopened and
                window[:3] == (previous, self.fixture_nonce, elf) and self.run == self.fixture_nonce):
            age = time.monotonic() - window[3]
            recovery = {"source_boot": previous, "window_age_ms": round(age * 1000), "action": "waiting-for-dispatcher"}
            self.report["cleanup_recovery"] = recovery
            # The firmware accepts RR1 for 750 ms, then verifies MATCH for 5 s.
            # Reserve most of the first window for host scheduling and UART latency.
            if 0 <= age <= .300:
                recovery["action"] = "claim-live-window"
        self.matched_elf = None
        self.recovery_saw_loop = False
        planned = reset is None and self.pending_reboot
        if reset is None:
            reset = not planned
        self.pending_reboot = False
        self.hardware_reset_sent = False
        self.stage = stage
        self.recent_fixture_events.clear()
        if stage in FRAME_LABELS and self.frame_dir is not None:
            from reader_trace import FixtureFrames
            dest = self.frame_dir / "native" if stage in ("native", "nativeres") else self.frame_dir
            self.frames = FixtureFrames(dest, self.fixture_nonce, FRAME_LABELS[stage])
        if recovery and recovery["action"] == "waiting-for-dispatcher":
            self.wait("recovery-dispatcher", timeout=45)
        if reset and not (recovery and recovery["action"] == "claim-live-window"):
            if self.live:
                print(f"{stage}: reset", flush=True)
            self.pulse_reset()
            self.hardware_reset_sent = True
        elif stage == "rearm":
            print("Waiting for the reader to wake. Press Wake if it is sleeping.", flush=True)
        # A failed USB write during the browser stage leaves its bounded 60s
        # acknowledgement timeout running on the reader. Allow it to park itself.
        wait_seconds = 120 if stage == "rearm" else 90 if planned and previous in ("network", "netstress") else 45
        claim = recovery is not None and recovery["action"] == "claim-live-window"
        if not claim:
            self.wait("wait-window", wait_window=True, timeout=wait_seconds, parked_from=previous if planned else None)
        # Park/reset-ready belongs to the preceding boot's nonce. Switch only at
        # the new boot's WAIT, immediately before its RR1 / MATCH handshake.
        if self.owner_reference is not None:
            self.run = self.owner_reference.begin(stage, self.fixture_nonce)
        command = "nativecore" if stage == "native" and getattr(self,"defer_node_revocation",False) else stage
        self.send(f"RR1 {self.run} {command}")
        try:
            value = self.wait("identity", timeout=2 if claim else 8)
        except Failure as exc:
            if not (claim and exc.step == "identity" and exc.reason == "serial deadline expired"):
                raise
            # A buffered WAIT can already have expired. A normal dispatcher mark
            # proves startup finished before we issue an EN pulse for cleanup.
            recovery["action"] = "expired-before-claim"
            if not self.recovery_saw_loop:
                self.wait("recovery-dispatcher", timeout=45)
            self.pulse_reset()
            self.hardware_reset_sent = True
            self.wait("wait-window", wait_window=True, timeout=45)
            self.send(f"RR1 {self.run} {command}")
            value = self.wait("identity", timeout=8)
        if value != elf:
            # With no MATCH the bounded firmware handshake returns to ordinary boot.
            self.pending_reboot = True
            raise Failure("identity", "running ELF SHA-256 differs")
        suffix = f" {self.mac.lower()}" if stage in ("rearm","legacy","ownerpanel","native","nativeauto","nativederp","nativenode","nativeprep","nativesleep","nativeapply") else ""
        if self.delay_match or recovery:
            # The USB bridge rebooted the board on re-open before the fixture could
            # park. Keep this verified boot in its five-second pre-I/O handshake.
            time.sleep(4)
            self.delay_match = False
        self.send(f"MATCH {self.run} {elf}{suffix}")
        self.matched_elf = elf
        if self.observing_fallback:
            from cold_reset import control_duration
            self.software_fallback.record.update(matched_run=self.run, matched_elf=elf, matched_stage=stage)
            control_duration(self.software_fallback.record, self.run, elf, require)
            self.observing_fallback = False
        if self.native_cold is not None:
            self.native_cold.record.update(matched_run=self.run, matched_elf=elf)
        if recovery:
            recovery.update(identity_verified=True, reused_boot=not self.hardware_reset_sent)

    def diagnostic(self, raw, stage=None, step=None):
        if self.online_journey is not None:
            online_measurements.record_wave(self, raw, require)
        if self.observing_fallback:
            self.software_fallback.observe(raw)
        if self.native_cold is not None:
            self.native_cold.observe(raw)
        if self.stage == "native" and not stage:
            refresh = re.fullmatch(rb"RRTRACE app ([0-9]{1,12}),7,([0-9]{1,2}),(-[12]|[0-9]{1,8})", raw.strip())
            if refresh:
                uptime, mode, detail = map(int, refresh.groups())
                self.native_panel_busy = detail == -1
                if self.native_handshake is not None and self.native_panel_busy:
                    self.native_handshake["refresh_starts"] += 1
                timeline = self.report.setdefault("recent_native_refresh", [])
                timeline.append(dict(boot_ms=uptime, mode=mode, detail=detail,
                                     cycle=getattr(self, "native_cycle", 0)))
                if len(timeline) > 8:
                    del timeline[0]
        # Extract only ESP32 exception class, PC, backtrace program counters and ROM reset code.
        # Omit registers, stack/memory dumps, serial payloads and any text that follows these fields.
        sample = {}
        # A sampler emits the first failed addressed transfer per endpoint after
        # it stops. Only these fixture registers and numeric timing data are public.
        lamp_read = re.fullmatch(rb"RRTRACE lamp-read (32,18|46,0),([1-9]\d{0,9}),([1-9]\d?),(\d{1,12}),(\d{1,12})", raw.strip())
        if lamp_read and (stage or self.stage) in ("feedback", "ownerpanel"):
            address, register = map(int, lamp_read[1].split(b","))
            status, timeout, transfer, coverage = map(int, lamp_read.groups()[1:])
            if status <= 0xffffffff and timeout <= 50 and transfer <= coverage:
                failure = dict(boot=stage or self.stage, address=address, register=register,
                               esp_err_t=status if status < 0x80000000 else status - 0x100000000,
                               timeout_ms=timeout, transfer_us=transfer, coverage_us=coverage)
                if step:
                    failure["step"] = step
                failures = self.report.setdefault("lamp_read_failures", [])
                if len(failures) < 16:
                    failures.append(failure)
                    if self.live:
                        print(f"{stage or self.stage}: {failure}", flush=True)
        for label, fields in (("display-quality", ("requested", "active", "phase", "detail")),
                              ("display-buffer", ("requested", "active", "bytes", "error")),
                              ("display-panel", ("mode", "detail")),
                              ("panel-recheck", ("rails_enabled", "int1", "int2", "pg")),
                              ("panel-recovery", ("int1", "int2", "pg_after_shutdown", "recovered"))):
            if marker := re.fullmatch(rb"RRTRACE " + label.encode() + rb" ((?:-?\d{1,7},)*-?\d{1,7})", raw.strip()):
                values = marker[1].split(b",")
                if len(values) == len(fields):
                    self.report.setdefault("display_diagnostics", []).append(dict(
                        boot=stage or self.stage, event=label, **dict(zip(fields, map(int, values)))))
                break
        if self.stage in ("start", "extstart", "storage", "capacity", "feedback", "resumeui"):
            marker = re.fullmatch(rb"RRTRACE app (\d{1,12}),([567]),(-?\d{1,7}),(-?\d{1,7})", raw.strip())
            if marker:
                self.recent_fixture_events.append(list(map(int, marker.groups())))
        if self.stage == "resumeui" and step == "resumeui-complete" and len(raw) <= 80 and raw.startswith(b"RRTRACE "):
            from reader_trace import diagnostic
            event = diagnostic(raw)
            if event is not None:
                widths = {"app": 4, "touch-worker": 3, "touch-event": 1, "touch-nonreport": 1,
                          "touch-drop": 1, "touch-read-error": 2, "light-enter": 1, "light-wake": 1,
                          "light-reject": 1, "resume-cleanup": 1}
                values = event.get("args", [])
                if (len(values) == widths.get(event["event"]) and
                        all(-2147483648 <= value <= 4294967295 for value in values) and
                        (event["event"] != "app" or values[1] in (5, 6, 7, 8, 10)) and
                        (event["event"] != "resume-cleanup" or 1 <= values[0] <= 6)):
                    event["host_ms"] = round((time.monotonic() - self.resume_trace_start) * 1000)
                    trace = self.report.setdefault("resume_ui_trace", [])
                    if len(trace) == 96:
                        del trace[16]  # Preserve the first tap and the last 80 observations.
                        self.report["resume_ui_trace_omitted"] = self.report.get("resume_ui_trace_omitted", 0) + 1
                    trace.append(event)
                    if self.live:
                        print(f"resumeui: {event}", flush=True)
        lamp = re.fullmatch(rb"RRTRACE lamp-source (-?\d{1,3}),(-?\d{1,3}),(-?\d{1,3}),(\d{1,2})", raw.strip())
        if lamp:
            self.report.setdefault("owner_light_boots", []).append(dict(boot=stage or self.stage,
                **dict(zip(("saved_flag", "card_level", "rtc_before_setup", "selected"), map(int, lamp.groups())))))
        if (stage or self.stage) == "touchloop" and raw.lstrip().startswith(b"RRTRACE "):
            from reader_trace import diagnostic
            event = diagnostic(raw)
            if event is not None:
                timeline = self.report.setdefault("touch_dispatch_trace", [])
                if len(timeline) < 256:
                    timeline.append(event)
                return
        cause = re.search(rb"panic'ed \((LoadProhibited|StoreProhibited|InstrFetchProhibited|"
                          rb"IllegalInstruction|LoadStoreAlignment|LoadStoreError|Interrupt wdt timeout|"
                          rb"Unhandled debug exception|Stack protection fault|Cache disabled but cached memory region accessed)", raw)
        if cause:
            sample["exception"] = cause[1].decode()
        for key in (b"PC", b"EPC1", b"EPC2", b"EPC3", b"EPC4"):
            addr = re.search(rb"\b" + key + rb"\s*:\s*(0x[0-9a-fA-F]{8})\b", raw)
            if addr:
                sample[key.decode()] = addr[1].decode().lower()
        if b"Backtrace:" in raw:
            pcs = re.findall(rb"\b(0x[0-9a-fA-F]{8}):0x[0-9a-fA-F]{8}\b", raw.split(b"Backtrace:", 1)[1])
            if pcs:
                sample["backtrace_pc"] = [p.decode().lower() for p in pcs[:32]]
        for driver in (b"EInk", b"Battery", b"TouchScreen", b"FrontLight", b"RTC", b"SDCard"):
            if driver + b" setup not completed!" in raw:
                sample["platform_setup_failed"] = driver.decode()
                break
        sd_stage = re.search(rb"\b(host init failed|slot init failed|sdmmc_card_init failed|mount_to_vfs failed) \(0x([0-9a-fA-F]{1,8})\)\.", raw)
        if sd_stage:
            sample["sd_init_stage"] = sd_stage[1].decode("ascii")
            sample["sd_init_code"] = int(sd_stage[2], 16)
        sd_io = re.search(rb"\bsdmmc_io_reset: unexpected return: 0x([0-9a-fA-F]{1,8})\b", raw)
        if sd_io:
            sample["sd_io_reset_code"] = int(sd_io[1], 16)
        if b"Failed to mount filesystem." in raw:
            sample["sd_mount"] = "filesystem"
        elif b"Failed to initialize SPI bus for SD Card." in raw:
            sample["sd_mount"] = "spi-bus"
        else:
            sd_error = re.search(rb"Failed to setup the SD card \((ESP_(?:ERR_[A-Z_0-9]{1,40}|FAIL))\)\.", raw)
            if sd_error:
                sample["sd_mount"] = sd_error[1].decode("ascii")
        preflight = re.search(rb"RR-ELAN.*Readiness check failed on attempt ([12])", raw)
        elan = re.search(rb"RR-ELAN boot ((?:-?\d{1,6},){13}-?\d{1,6})\s*$", raw)
        bus = re.search(rb"RR-I2C (boot|settled|clear|wire|display|battery|touch-fail|park|touch-off|light-off|card-idle|display-off) ([01]),([01]),([0-9]{1,5}),([0-9])\s*$", raw)
        if bus:
            sample["i2c"] = dict(stage=bus[1].decode(), sda=int(bus[2]), scl=int(bus[3]),
                                 observed_edges=int(bus[4]), clear_pulses=int(bus[5]))
        ack = re.search(rb"RR-ACK (boot|display|battery|touch-fail|park|display-off) ([0-9]{1,2}),([0-9]{1,5}),([0-9]{1,5}),([0-9]{1,5})\s*$", raw)
        if ack:
            sample["i2c_ack"] = dict(stage=ack[1].decode(), attempt=int(ack[2]), mcp_status=int(ack[3]),
                                     rtc_status=int(ack[4]), elapsed_ms=int(ack[5]))
        recovery = re.fullmatch(rb"RRTRACE touch-recovery ([01]),([0-9]{1,4}),([0-9]{1,4}),([01])", raw.strip())
        if recovery:
            sample["touch_recovery"] = dict(zip(("hello", "axis_x", "axis_y", "ready"), map(int,recovery.groups())))
        controller_reset = re.search(rb"RR-I2C-RESET ([0-9]{1,5})\s*$", raw)
        if controller_reset:
            sample["i2c_controller_reset"] = int(controller_reset[1])
        if elan:
            sample["touch_probe"] = dict(zip(("attempt", "initial_irq", "mcp_dir", "mcp_pins", "mcp_latch",
                "hw_irq_before", "hw_irq_after", "hw_rx", "hw_hello", "sw_tx", "sw_irq_before", "sw_irq_after",
                "sw_rx", "sw_hello"), map(int, elan[1].split(b","))))
        if preflight:
            sample["touch_ready_failed_attempt"] = int(preflight[1])
        if b"TouchScreen" in raw:
            for message, failure_label in ((b"Timeout waiting for interrupt", "reset_irq_timeout"),
                                   (b"Unable to do a software reset", "reset_hello_failed"),
                                   (b"Setup error: NULL Device", "i2c_device_allocate"),
                                   (b"Setup error: Not initialized", "i2c_device_initialize")):
                if message in raw:
                    sample["touch_setup"] = failure_label
                    break
        tls_error = re.search(rb"mbedtls_ssl_handshake returned ([-+]?0x[0-9a-fA-F]{1,8})\b", raw)
        if tls_error:
            sample["tls_handshake_code"] = tls_error[1].decode().lower()
        reset = re.search(rb"\brst:(0x[0-9a-fA-F]{1,2})\b", raw)
        if reset:
            sample["reset_code"] = reset[1].decode().lower()
        sdk_reset = re.fullmatch(rb"RR-RESET ([0-9]{1,2})", raw.strip())
        if sdk_reset:
            sample["esp_reset_reason"] = int(sdk_reset[1])
        if sample:
            entries = self.report.setdefault("diagnostics", [])
            if len(entries) < 384:
                entries.append(dict(boot=stage or self.stage, **sample))
                if self.live:
                    print(f"{stage or self.stage}: {sample}", flush=True)

    def capture_panic(self, raw):
        self.diagnostic(raw)
        deadline = time.monotonic() + 2.5
        for _ in range(48):
            if time.monotonic() >= deadline:
                break
            try:
                raw = self.s.read_until(b"\n", 2048)
            except OSError:
                break
            self.diagnostic(raw)
            if b"RR1 WAIT" in raw:
                break

    def wait(self, step, *, wait_window=False, status="PASS", timeout=95, parked_from=None):
        start = time.monotonic()
        deadline = min(start + timeout, self.overall)
        if self.stage == "resumeui" and step == "resumeui-complete":
            self.resume_trace_start = start
        frame_step = "download-frames" if self.stage in ("network", "netstress", "downloaded") else "touch-frames"
        while time.monotonic() < deadline:
            try:
                if self.native_cold is not None and self.native_cold.release_ns is not None and (
                        not self.native_cold.wait_seen or self.cold_uart_buffer):
                    raw = self.cold_uart_line()
                else:
                    raw = self.s.read_until(b"\n", 2048)
            except OSError:
                self.disconnected = True
                raise Failure(step, "USB serial connection lost") from None
            if not raw:
                continue
            if raw.startswith(b"RRPRIVATE "):
                raise Failure("native-login", "unexpected private frame outside the challenge exchange")
            if any(word in raw for word in (b"Guru Meditation", b"panic'ed", b"Task watchdog got triggered",
                                             b"Brownout detector was triggered", b"abort() was called")):
                self.capture_panic(raw)
                raise Failure(step, "reader panic, brownout or watchdog")
            line = raw.strip()
            if self.stage in ("native", "nativeres") and line.startswith(b"RRFRAME "):
                expected = "download-save" if self.stage == "native" else "download-resume"
                require(step == expected, "native-frame-scope", "unexpected image outside the verified offline passage")
            if self.stage in FRAME_LABELS and self.frames is not None:
                try:
                    if self.frames.feed(raw):
                        continue
                except (ValueError, OSError):
                    raise Failure(frame_step, "invalid, incomplete or unwritable fixture framebuffer") from None
                if getattr(self.frames, "label", None) and line.startswith(f"RR1 {self.run} ".encode()):
                    raise Failure(frame_step, "fixture framebuffer interrupted before its verified end")
            elif self.stage in FRAME_LABELS and line.startswith(f"RRFRAME {self.run} ".encode()):
                raise Failure(frame_step, "fixture framebuffer destination unavailable")
            self.diagnostic(raw, parked_from, step)
            mark = re.fullmatch(rb"RRTRACE app ([0-9]{1,12}),10,([13]),0", line)
            if mark and self.stage == "cleanup" and step in ("identity", "recovery-dispatcher"):
                self.recovery_saw_loop = True
                if step == "recovery-dispatcher":
                    return
            if step == "dispatcher" and mark:
                observed = {"boot": self.stage, "boot_ms": int(mark[1]), "controller": "library" if mark[2] == b"1" else "book"}
                self.report.setdefault("dispatcher_ready", []).append(observed)
                if self.owner_reference is not None:
                    self.owner_reference.dispatcher(observed, require)
                return
            if line == b"RR1 WAIT":
                if wait_window:
                    if self.reopened:
                        self.delay_match = bool(parked_from)
                        if self.delay_match:
                            self.report["usb_reopen_reset_before_park"] = True
                        self.reopened = False
                    return
                if (self.stage in ("native", "nativeauto", "nativederp", "nativenode", "nativeprep", "nativeres", "nativesleep", "nativewake") and
                        self.matched_elf is not None and self.run == self.fixture_nonce):
                    self.unexpected_wait = (self.stage, self.run, self.matched_elf, time.monotonic())
                raise Failure(step, "reader restarted before the requested assertion")
            prefix = f"RR1 {self.run} ".encode()
            if not line.startswith(prefix):
                continue
            if wait_window and parked_from:
                if line == prefix + b"reset-ready FAIL sd-pad-isolation":
                    self.trace.append({"boot": parked_from, "step": "reset-ready", "status": "FAIL", "value": "sd-pad-isolation"})
                    self.pending_reboot = True  # The firmware returns to owner on its bounded timer.
                    raise Failure("reset-ready", "SD MISO RTC pad isolation failed before the external reset")
                if line == prefix + b"reset-ready READY -":
                    if self.observing_fallback:
                        require(parked_from == "nativeprep" and self.software_fallback.park_ns is None,
                                "native-cold-control", "unforced fallback requires one matching park")
                        self.software_fallback.park()
                        self.trace.append(dict(boot=parked_from, step="reset-ready", status="READY", value="-"))
                        parked_from = None
                        continue
                    if self.native_cold is not None:
                        require(parked_from == "native" and self.run == self.fixture_nonce,
                                "native-cold-reset", "foreign fixture park")
                        self.native_cold.park()
                    self.trace.append({"boot": parked_from, "step": "reset-ready", "status": "READY", "value": "-"})
                    if self.live:
                        print(f"{parked_from}: quiesced, USB reset for {self.stage}", flush=True)
                    # Original 6PLUS lab reader needed four seconds of panel/peripheral
                    # quiescence after rendering before its next externally requested reset.
                    # This wait belongs to the USB harness and never delays ordinary reading.
                    if self.native_cold is not None and "software_control" in self.native_cold.record:
                        self.native_cold.record["before_en"] = self.quiet_uart(4)
                    else:
                        time.sleep(4)
                    self.pulse_reset()
                    self.hardware_reset_sent = True
                    parked_from = None
                # A timed-out prior handshake can emit its terminal failure just before parking.
                continue
            fields = line[len(prefix):].decode("ascii", "replace").split(" ", 2)
            require(len(fields) == 3 and re.fullmatch(r"[a-z0-9-]{1,40}", fields[0]),
                    step, "malformed serial test event")
            name, outcome, value = fields
            if name == "online-journey":
                require(outcome == "OBSERVED", "online-journey", "invalid measurement status")
                online_measurements.receive(self, value, require)
                self.trace.append(dict(boot=self.stage, step=name, status=outcome, value=value))
                continue
            if name == "native-login":
                require(outcome == "READY", name, "invalid private display request")
                from native_qualification import private_login
                private_login(self, value, require)
                continue
            if self.stage.startswith("native"):
                from native_qualification import RESOURCE_SAMPLES, public_observation
                name, value = public_observation(name, outcome, value, step, require)
            # Keep only structured observations. Owner titles, endpoints and all raw logs are excluded.
            require(re.fullmatch(r"[A-Za-z0-9.,:_-]{1,80}", value), name, "malformed observation")
            self.trace.append({"boot": self.stage, "step": name, "status": outcome,
                               "value": "local endpoint" if name == "upload" and outcome == "READY" else value})
            if self.live:
                print(f"{self.stage}: {name} {outcome} {self.trace[-1]['value']}", flush=True)
            if name == "native-owner-bound" and outcome == "OBSERVED":
                from native_owner_reference import check_binding
                check_binding(self, value, require)
                continue
            if self.stage.startswith("native") and outcome == "OBSERVED" and name == "native-path":
                tx, rx, relay, err = (int(n, 16) for n in value.split(","))
                self.report.setdefault("native_path_diagnostics", []).append(dict(
                    boot=self.stage, native_cycle=getattr(self, "native_cycle", 0), handshake_tx=tx, handshake_rx=rx,
                    relay_stage=("none", "dns-or-tcp", "tls", "authentication", "ready")[relay],
                    socket_errno=err if err < 2**31 else err - 2**32))
                continue
            if self.stage.startswith("native") and outcome == "OBSERVED" and name in ("native-map-stack", "native-map-node"):
                previous = self.report.get("resources", [])
                require(previous and previous[-1]["boot"] == self.stage and previous[-1]["sample"] == "native-map",
                        name, "observation sampled outside its control map")
                if name == "native-map-stack":
                    previous[-1]["tunnel_worker_stack_low_water_bytes"] = int(value)
                else:
                    previous[-1]["node_fingerprint"] = value
                continue
            if outcome == "OBSERVED" and name == "touch-sensor-check":
                require(re.fullmatch(r"[0-3],[0-3],[0-9]+", value), name, "invalid sensor response")
                axes, irq, stack = map(int, value.split(","))
                self.report["touch_sensor"] = {"verified_resolution_axes_mask": axes, "observed_irq_axes_mask": irq,
                                               "worker_stack_low_water_bytes": stack}
                continue
            if outcome == "OBSERVED" and name in ("timeout-retries", "connect-retries", "connect-reasons"):
                require(re.fullmatch(r"[0-9]+,[0-9]+,[0-9]+", value), name, "invalid transport retry counts")
                key, labels = {
                    "timeout-retries": ("tls_timeout_retries", ("attempted", "recovered", "exhausted")),
                    "connect-retries": ("tls_connect_retries", ("attempted", "recovered", "exhausted")),
                    "connect-reasons": ("tls_retry_reasons", ("initial_timeout", "peer_reset", "peer_eof")),
                }[name]
                self.report[key] = dict(zip(labels, map(int, value.split(","))))
                continue
            if outcome == "OBSERVED" and name == "network-check":
                require(value in NETWORK_CHECKS, name, "unknown catalog assertion")
                self.report.setdefault("catalog_assertions", {})[value] = "PASS"
                continue
            if outcome == "OBSERVED" and name in ("revoke-node", "revoke-before", "revoke-after"):
                require(self.stage in ("native","nativenode"), "revoke-evidence", "unexpected revocation observation")
                from native_qualification import observe_revocation
                store="native_qualification" if self.stage=="native" else "native_node_revocation"
                observe_revocation(self.report[store], name, value, require)
                continue
            if self.stage=="native" and outcome=="OBSERVED" and name.startswith("catalog-key-"):
                continue
            if outcome == "OBSERVED" and name == "catalog-stage":
                require(value in ("params-accepted","shelf-ready","profile-validated","online-home",
                                  "feed-selected","wifi-start","wifi-ready","tls-start","root-feed",
                                  "collection-feed","publication"), name, "unknown catalog phase")
                continue
            if outcome == "OBSERVED" and name in ("idle-inputs","idle-observation"):
                require(re.fullmatch(r"\d+,\d+,\d+,\d+,\d+",value),name,"invalid idle observation")
                continue
            if outcome == "OBSERVED" and name in ("download-sha256", "download-resume-sha256"):
                hashes = download_verification(self)
                key = "card_after_reset_sha256" if name == "download-resume-sha256" else "card_before_reset_sha256"
                hashes[key] = value
                require(value == hashes["fixture_sha256"], name, "on-card EPUB SHA-256 differs from source")
                continue
            if outcome == "OBSERVED" and name in ("shelf-empty", "shelf-single"):
                require(value == ("0" if name == "shelf-empty" else "1"), name, "incorrect shelf count")
                continue
            if outcome == "OBSERVED" and name == "empty-and-zero-matches":
                require(value == "0", name, "unexpected library result count")
                continue
            if outcome == "OBSERVED" and name in ("catalog-lan-only-joins", "upload-lan-only", "reconnect-cycles", "demo-sleep-restore"):
                require(value.isdecimal() and int(value) > 0, name, "fixture LAN route unverified")
                continue
            if outcome == "OBSERVED" and name in ("resume-nvs", "resume-render-position"):
                require(re.fullmatch(r"-?[0-9]+,-?[0-9]+", value), name, "invalid fixture passage")
                continue
            if outcome == "METRIC" and (name in ("ready-resources", "catalog-resources", "render-resources", "reconnect-1",
                                                "reconnect-10", "first-join", "first-get", "stress-failure") or
                                        (self.stage.startswith("native") and name in RESOURCE_SAMPLES)):
                nums = value.split(",")
                require(len(nums) == 8 and all(n.isdecimal() for n in nums), name, "invalid resource report")
                labels = ("internal_free", "internal_low_water", "internal_largest", "psram_free",
                          "psram_low_water", "psram_largest", "stack_low_water", "boot_ms")
                sample = dict(boot=self.stage, sample=name, **dict(zip(labels, map(int, nums))))
                if self.stage == "native" and name == "native-station":
                    self.native_handshake = dict(cycle=getattr(self, "native_cycle", 0),
                                                 station_ms=sample["boot_ms"], refresh_starts=0,
                                                 panel_active_at_station=self.native_panel_busy)
                    self.report.setdefault("native_handshake_display", []).append(self.native_handshake)
                elif self.stage == "native" and name == "native-map" and self.native_handshake is not None:
                    self.native_handshake.update(map_ms=sample["boot_ms"], panel_active_at_map=self.native_panel_busy)
                    self.native_handshake = None
                if self.stage in ("native", "nativeauto", "nativederp", "nativenode") and name.startswith("native-"):
                    sample["native_cycle"] = getattr(self, "native_cycle", 0)
                    anchor = "native-station" if name == "native-map" else "native-map"
                    if name != "native-station":
                        preceding = next((r for r in reversed(self.report.get("resources", [])) if
                                          r["boot"] == self.stage and r.get("native_cycle") == sample["native_cycle"]
                                          and r["sample"] == anchor), None)
                        if preceding and preceding["boot_ms"] <= sample["boot_ms"]:
                            sample["ms_since_" + anchor.removeprefix("native-")] = sample["boot_ms"] - preceding["boot_ms"]
                self.report.setdefault("resources", []).append(sample)
                if self.stage in ("resume", "start", "extstart") and name in ("ready-resources", "render-resources"):
                    # Conservative margins below the measured original I6P's 137KiB internal
                    # low water, 62KiB contiguous block and 19KiB main-task stack margin.
                    require(sample["internal_free"] >= 65536 and sample["internal_largest"] >= 16384
                            and sample["psram_free"] >= 1048576 and sample["stack_low_water"] >= 4096,
                            name, "fixture rendering headroom fell below the I6P reserve")
                continue
            if outcome in ("FAIL", "BLOCKED"):
                self.pending_reboot = True
                if self.recent_fixture_events:
                    self.report.setdefault("fixture_failure_events", []).append(
                        {"stage": self.stage, "step": name, "app_events": list(self.recent_fixture_events)})
                if name == "platform-card":
                    driver = next((d.get("platform_setup_failed") for d in reversed(self.report.get("diagnostics", []))
                                   if d["boot"] == self.stage and d.get("platform_setup_failed")), None)
                    if driver:
                        value = driver + " setup failed"
                raise Failure(name, value, outcome)
            if name in ("save", "resume", "download-save", "download-resume", "capacity-cleanup",
                        "sleep-wake-page", "touch-complete", "cleanup", "legacy-bound", "display-ui",
                        "publisher-save", "publisher-resume", "feedback-fresh-back", "resumeui-complete",
                        "idle-never-external-wake","idle-sample","keyshift-letters","preflight-complete","native-sleep-wake",
                        "native-probe-complete","node-complete"):
                self.pending_reboot = True
            require(name == step and outcome == status, step, "unexpected serial test event: " + name)
            if name == "owner-context" and self.owner_reference is not None:
                self.owner_reference.compare(value, require)
            required = {"app-ready": "ready-resources", "forward-page": "render-resources", "catalog": "catalog-resources"}.get(name)
            if required:
                require(any(m["boot"] == self.stage and m["sample"] == required
                            for m in self.report.get("resources", [])), required, "device resource sample missing")
            return value
        if self.stage in FRAME_LABELS and getattr(self.frames, "label", None):
            raise Failure(frame_step, "fixture framebuffer timed out before its verified end")
        raise Failure(step, "serial deadline expired")

    def ready(self):
        self.wait("card-fonts")
        self.wait("app-ready")


class InterfaceHTTPConnection(http.client.HTTPConnection):
    """Connect to a numeric LAN peer over the same interface as the controlled catalog."""
    def __init__(self, host, port, interface, source, timeout):
        super().__init__(host, port, timeout=timeout)
        self.interface = interface
        self.source = source

    def connect(self):
        require(hasattr(socket, "SO_BINDTODEVICE"), "upload-route",
                "this host cannot pin the browser test to the catalog interface")
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            sock.settimeout(self.timeout)
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, self.interface.encode() + b"\0")
            sock.bind((self.source, 0))
            sock.connect((self.host, self.port))
        except OSError:
            sock.close()
            raise
        self.sock = sock


class BrowserTransportFailure(Failure):
    """A private fixture socket failed before an HTTP result was available."""


def upload(endpoint, fixture, state_dir=None, observations=None):
    address, separator, code = endpoint.partition(",")
    require(separator and re.fullmatch(r"[0-9]{6}", code), "upload", "missing physical session challenge")
    host, port = address.rsplit(":", 1)
    ip = ipaddress.IPv4Address(host)
    require(ip.is_private and not ip.is_loopback and not ip.is_multicast and not ip.is_unspecified and
            0 < int(port) < 65536, "upload", "invalid reader LAN endpoint")
    origin = f"http://{ip}" + ("" if int(port) == 80 else f":{port}")
    # A distinct, valid EPUB edition exercises publication and indexing even
    # though the fixture card already contains both embedded books.
    edition = io.BytesIO(FIXTURE.read_bytes())
    with zipfile.ZipFile(edition, "a") as archive:
        archive.comment = b"RibbitReader paired browser qualification"
    body = edition.getvalue()
    checksum = hashlib.sha256(body).hexdigest()
    import lan_catalog
    try:
        routes = lan_catalog.upload_routes(fixture, ip, state_dir)
    except (OSError, KeyError, ValueError):
        raise Failure("upload-route", "no configured interface reaches the directly attached reader subnet") from None
    configured = getattr(fixture, "interfaces", None) or [nic for nic, _ in routes]
    # Upload starts a new station session. Prefer the operator's interface order
    # for outgoing requests, independent of which NIC last received a catalog GET.
    routes = sorted(routes, key=lambda route: configured.index(route[0]))
    if observations is None:
        observations = []
    deadline = time.monotonic() + 95  # The reader allows 110 seconds for its USB acknowledgement.
    stage = ""
    phase = ""
    conn = None

    def transport_failure(exc):
        if isinstance(exc, TimeoutError):
            reason = "timeout"
        elif isinstance(exc, http.client.HTTPException):
            reason = type(exc).__name__
        else:
            reason = f"socket-{exc.errno}" if isinstance(exc.errno, int) else "socket"
        observations.append({"route": route_index, "stage": stage, "phase": phase, "error": reason})
        return BrowserTransportFailure("upload", f"route {route_index} {stage} {phase} {reason}")

    def limit_timeout(cap):
        remaining = deadline - time.monotonic()
        require(remaining > 0, "upload", f"route {route_index} {stage} fixture deadline")
        conn.timeout = min(cap, remaining)
        if conn.sock:
            conn.sock.settimeout(conn.timeout)

    def request(label, method, path, payload=None, headers=None, *, limit=8192, seconds=6):
        nonlocal stage, phase
        stage, phase = label, "send"
        try:
            limit_timeout(seconds)
            conn.request(method, path, payload, headers or {})
            phase = "response"
            limit_timeout(seconds)
            reply = conn.getresponse()
            data = reply.read(limit + 1)
        except (OSError, http.client.HTTPException) as exc:
            raise transport_failure(exc) from None
        observations.append({"route": route_index, "stage": stage, "status": reply.status})
        require(len(data) <= limit, "upload", f"route {route_index} {stage} reply too large")
        return reply.status, data

    def qualify_route():
        nonlocal stage, phase
        status, landing = request("landing", "GET", "/", limit=65536, seconds=4)
        if status != 200 or b"<title>Local book transfer</title>" not in landing:
            return False
        for label, method, path in (("unpaired-book", "GET", "/rr-a.epub"),
                                     ("unpaired-upload", "POST", "/upload/rr-upload.epub"),
                                     ("unpaired-status", "GET", "/status")):
            status, _ = request(label, method, path, headers={"Origin": origin}, seconds=4)
            allowed = (401, 403) if label == "unpaired-status" else (400, 401, 403, 404, 405)
            require(status in allowed, "upload", f"route {route_index} {label} unexpected HTTP status")
        # Production closes every HTTP response. Open the pairing socket before
        # sending the one-use code so a failed connect can safely try another route.
        stage, phase = "pair", "connect"
        conn.close()
        try:
            limit_timeout(4)
            conn.connect()
        except (OSError, http.client.HTTPException) as exc:
            raise transport_failure(exc) from None
        observations.append({"route": route_index, "stage": stage, "phase": phase, "result": "ready"})
        return True

    preflights = 0
    last_failure = "fixture mismatch"
    for interface, source in routes * 2:
        route_index = configured.index(interface) + 1
        conn = InterfaceHTTPConnection(str(ip), int(port), interface, source, timeout=4)
        preflights += 1
        try:
            if qualify_route():
                break
            last_failure = f"route {route_index} landing mismatch"
        except BrowserTransportFailure as exc:
            last_failure = exc.reason
        except Exception:
            conn.close()
            raise
        conn.close()
    else:
        raise Failure("upload-route", "private browser preflight failed: " + last_failure)

    def fields(data):
        try:
            value = json.loads(data)
        except ValueError:
            value = None
        require(isinstance(value, dict), "upload", f"route {route_index} {stage} invalid JSON response")
        return value

    try:
        # The reader consumes the challenge on success. A lost pair response
        # cannot safely be replayed on this or any other interface.
        status, data = request("pair", "POST", "/pair", code, {"Origin": origin, "Content-Type": "text/plain"}, seconds=10)
        require(status == 200, "upload", f"route {route_index} pairing rejected")
        token = fields(data).get("token")
        require(isinstance(token, str) and re.fullmatch("[0-9a-f]{32}", token), "upload", "invalid pairing response")
        headers = {"Origin": origin, "Authorization": "Bearer " + token, "X-Request-ID": secrets.token_hex(16)}

        def validate(data):
            saved = fields(data)
            require(saved.get("state") == "added" and saved.get("digest") == checksum,
                    "upload", f"route {route_index} {stage} publication receipt differs")

        def receipt(label, allow_missing=False):
            for attempt in range(2):
                try:
                    status, data = request(label, "GET", "/status", headers=headers)
                except BrowserTransportFailure:
                    conn.close()
                    if not attempt:
                        continue
                    raise
                if allow_missing and status == 404:
                    require(fields(data).get("error") == "No completed receipt.", "upload",
                            f"route {route_index} {label} unrecognized missing receipt")
                    return False
                require(status == 200, "upload", f"route {route_index} {label} receipt unavailable")
                validate(data)
                return True

        require(not receipt("initial-receipt", allow_missing=True), "upload", "request ID already has a receipt")
        for attempt in range(2):
            try:
                status, data = request("intake", "POST", "/intake", body,
                                       {**headers, "Content-Type": "application/epub+zip"}, seconds=22)
            except BrowserTransportFailure:
                conn.close()
                if receipt("recover-receipt", allow_missing=True):
                    break
                if attempt:
                    raise
                # Only an authenticated missing receipt allows one identical resend.
                continue
            require(status in (200, 201), "upload", f"route {route_index} intake rejected")
            validate(data)
            break
        receipt("verify-receipt")
        receipt("repeat-receipt")
        return {"configured_index": route_index, "preflight_count": preflights, "state": "added", "sha256": checksum}
    finally:
        conn.close()


def offline(link):
    link.ready()
    require(link.wait("fixture-count") == "2", "fixture-count", "missing duplicate-title fixture")
    link.wait("search-title")
    first = link.wait("first-page")
    # v1 changes the approved page geometry. Verify both source positions and
    # the independent rendered frames across turn, Back, reset and deep sleep.
    require(re.fullmatch(r"0,0,(?!00000000)[0-9a-f]{8}", first), "first-page","invalid initial passage or blank frame")
    second = link.wait("forward-page")
    require(re.fullmatch(r"1,0,(?!00000000)[0-9a-f]{8}",second) and second[-8:]!=first[-8:],
            "forward-page","next passage did not paint a distinct frame")
    if link.report.get("build", "").startswith("3.1.0-rrui-I6P-"):
        require((first, second) == ("0,0,1c28f03a", "1,0,9f9fdd6f"),
                "fixture-page-pixels", "the original 6PLUS fixture frames differ from the reviewed v1 pages")
    require(link.wait("back-page") == first, "back-page", "previous page did not reappear")
    link.wait("back-results")
    link.wait("search-author")
    require(link.wait("save") == second, "save", "stored position differs")
    return second


TOUCH_STEPS = ("book", "previous", "forward", "menu", "caller", "shelf", "find", "letter", "results", "details", "reopen")


def touch_loop(link, elf):
    link.overall += 270
    link.boot("touchloop", elf)
    link.ready()
    link.wait("dispatcher", timeout=12)
    samples = {}
    link.report["touch_loop"] = {"status": "IN PROGRESS", "input": "ELAN packet replay",
                                 "light_wake": "fixture timer", "samples": samples}
    previous = None
    fields = ("elapsed_ms", "raw_reports", "taps", "light_sleep_entries", "light_sleep_returns",
              "completed_full_refreshes", "completed_partial_refreshes")
    try:
        for label in TOUCH_STEPS:
            step = "touch-" + label
            raw = link.wait(step, timeout=100)
            require(re.fullmatch(r"[0-9]+(?:,[0-9]+){6}", raw), step, "invalid UI loop observation")
            sample = dict(zip(fields, map(int, raw.split(","))))
            samples[label] = sample
            if previous is not None:
                require(sample["raw_reports"] - previous["raw_reports"] >= 2 and
                        sample["taps"] == previous["taps"] + 1, step, "missing sensor or gesture queue dispatch")
                full_delta = sample["completed_full_refreshes"] - previous["completed_full_refreshes"]
                partial_delta = sample["completed_partial_refreshes"] - previous["completed_partial_refreshes"]
                require(full_delta >= 0 and partial_delta >= 0 and full_delta + partial_delta > 0,
                        step, "screen driver completed no refresh")
                if label == "letter":
                    require(partial_delta > 0, step, "keyboard keystroke did not complete a partial refresh")
                if label in ("previous", "menu", "find", "results"):
                    require(sample["elapsed_ms"] >= 7000, step, "idle touch interval too short")
                if label == "forward":
                    require(sample["elapsed_ms"] >= 15500 and
                            sample["light_sleep_entries"] > previous["light_sleep_entries"] and
                            sample["light_sleep_returns"] > previous["light_sleep_returns"], step,
                            "normal idle loop did not return from light sleep")
            previous = sample
        link.wait("touch-complete")
        require(link.frames is not None and set(link.frames.saved) == TOUCH_FRAMES, "touch-frames",
                "missing verified framebuffer captures")
        link.report["touch_loop"].update(status="PASS", frames=sorted(link.frames.saved))
    except Exception:
        link.report["touch_loop"]["status"] = "FAIL"
        raise


def network_params(link, fixture, station):
    params = (str(int(time.time())), fixture.url, fixture.sha256, fixture.ca_pem.encode().hex(),
              station.get("ssid", "").encode().hex() or "-",
              station.get("password", "").encode().hex() or "-")
    for arg in params:
        link.send(arg)


def load_station(profile):
    if not profile:
        return {}
    require(profile.stat().st_mode & 0o077 == 0, "station-profile",
            "use a private file for the temporary test station profile")
    station = json.loads(profile.read_text())
    require(isinstance(station, dict) and isinstance(station.get("ssid"), str) and
            isinstance(station.get("password", ""), str) and 1 <= len(station["ssid"].encode()) <= 32
            and len(station.get("password", "").encode()) <= 64, "station-profile",
            "expected ssid and optional password fields")
    return station


def load_fixture(profile_path):
    profile = json.loads(profile_path.read_text())
    fixture = SimpleNamespace(interface=profile.get("interface"), interfaces=profile.get("interfaces", []),
                              **{k: profile[k] for k in ("url", "sha256", "ca_pem")})
    target = urlsplit(fixture.url)
    networks = ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")
    require(target.scheme == "https" and target.port and not target.username and not target.password
            and not target.query and not target.fragment and target.hostname
            and any(ipaddress.IPv4Address(target.hostname) in ipaddress.IPv4Network(n) for n in networks)
            and re.fullmatch(r"[0-9a-f]{64}", fixture.sha256) and len(fixture.ca_pem) <= 2500
            and "-----BEGIN CERTIFICATE-----" in fixture.ca_pem, "lan-profile",
            "expected the public profile from the local HTTPS test catalog")
    return fixture


def rearm_demo(link, elf, args):
    fixture, station = load_fixture(args.lan_profile), load_station(args.station_profile)
    link.boot("rearm", elf, reset=False)
    link.ready()
    link.wait("owner-context")
    link.wait("demo-params", status="READY")
    network_params(link, fixture, station)
    link.wait("demo")
    link.wait("dispatcher", timeout=12)
    link.report["demo_ready"] = True


def cleanup_fixture(link, elf, *, lost_usb=False):
    for attempt in range(2 if lost_usb else 1):
        try:
            link.boot("cleanup", elf)
            link.wait("cleanup")
            link.report["cleanup"] = "PASS"
            return
        except Failure as exc:
            # A physical USB reattach can reset the reader before the prior stage
            # parks. Retry only bootstrap failures before fixture storage was touched.
            startup = (exc.step.startswith("i2c-") or exc.step.startswith("platform-") or
                       exc.step in ("touch-driver", "card-mount", "wait-window"))
            if not lost_usb or attempt or not startup:
                raise
            link.report["cleanup_first_startup_failure"] = {"step": exc.step, "reason": exc.reason}


def validate_physical_sensor(report):
    """Validate this original 6PLUS's sensor IRQ responses and task stack measurements."""
    sensor = report.get("touch_sensor", {})
    gestures = report.get("gesture_vectors", {})
    require(sensor.get("verified_resolution_axes_mask") == 3, "touch-sensor-axes",
            "onboard controller did not confirm both resolution commands")
    require(sensor.get("observed_irq_axes_mask") == 3, "touch-sensor-irq",
            "physical interrupt missing from a resolution response")
    require(gestures.get("status") == "PASS", "touch-gesture-vectors", "production gesture queue unverified")
    for sample in (sensor, gestures):
        free = sample.get("worker_stack_low_water_bytes")
        require(type(free) is int and free >= 1024, "touch-worker-stack",
                "touch worker retained less than the 1024-byte tested margin")


def bind_legacy(link,elf,inventory):
    base=inventory.with_suffix("")
    records=[]
    for entry in inventory.read_text().splitlines():
        checksum, filename=entry.split(maxsplit=1)
        path=Path(filename)
        if len(path.parts)!=2 or path.parts[0]!="books" or path.suffix.lower()!=".epub":
            continue
        require(re.fullmatch("[0-9a-f]{64}",checksum) and hashlib.sha256((base/path).read_bytes()).hexdigest()==checksum,
                "legacy-inventory","pre-upgrade backup hash differs")
        records.append((checksum,path.name.encode().hex()))
    require(0<len(records)<=200,"legacy-inventory","no eligible pre-upgrade snapshot records")
    link.boot("legacy",elf)
    link.wait("legacy-inventory",status="READY")
    link.send(str(len(records)))
    for digest,name in sorted(records):
        link.send(digest)
        link.send(name)
    result=link.wait("legacy-bound",timeout=180)
    require(re.fullmatch(r"[0-9]+,[0-9]+",result),"legacy-inventory","missing inventory count")
    link.report["legacy_inventory"]={"exact_matches":int(result.split(",")[0]),"backed_up":len(records)}

def exercise_controls(link, elf, args, saved):
    link.boot("resume", elf)
    link.ready()
    observed = link.wait("resume")
    expected = "999,0,00000000" if args.inject == "resume" else saved
    require(observed == expected, "resume", "book, passage or framebuffer after reset differs")
    link.report["offline"] = "PASS"
    touch_loop(link, elf)
    link.overall += 180
    link.boot("sleep", elf)
    link.ready()
    worker = link.wait("touch-gesture-vectors")
    require(worker.isdecimal() and int(worker) > 0, "touch-worker-stack", "missing post-gesture worker stack margin")
    link.report["gesture_vectors"] = {"status": "PASS", "worker_stack_low_water_bytes": int(worker)}
    require(link.wait("frontlight-off-slider-pinch") == "20,20,20", "frontlight-off-slider-pinch",
            "a two-finger gesture outside the brightness slider changed the lamp")
    require(link.wait("frontlight-slider") == "20,24,20", "frontlight-slider", "held slider did not apply expected levels")
    require(link.wait("text-size") == "12,15", "text-size", "fixture font size did not change")
    link.wait("settings-ui-save", timeout=120)
    passage = link.wait("sleep-enter")
    link.boot("wake", elf, reset=False)
    link.ready()
    link.wait("settings-ui-restore", timeout=120)
    require(link.wait("sleep-wake-cause") == "timer", "sleep-wake-cause", "unexpected wake source")
    require(link.wait("sleep-wake-page") == passage, "sleep-wake-page", "passage lost across deep sleep")
    validate_physical_sensor(link.report)
    link.report["sleep_and_controls"] = "PASS"
    link.boot("storage",elf)
    link.ready()
    link.wait("storage-ui",timeout=150)
    link.report["storage"]="PASS"
    require(link.wait("display-mode-cycles", timeout=150) == "1,4", "display-mode-cycles",
            "failed allocation recovery or repeated physical rendering changes were not verified")
    changes = [(e["requested"], e["active"], e["phase"], e["detail"]) for e in link.report.get("display_diagnostics", [])
               if e["boot"] == "storage" and e["event"] == "display-quality"]
    require(changes == [(1, 0, 1, errno.ENOMEM)] + [(1, 1, 0, 0), (0, 0, 0, 0)] * 2,
            "display-mode-cycles", "observed mode allocation, rollback and completed selections differ")
    link.report["display_mode_cycles"] = {"recovered_allocation_failure": True, "completed_mode_changes": 4}
    link.wait("display-ui",timeout=120)
    link.report["display"]="Portrait, landscape, grayscale full refresh, mono restore and manual clean passed"

LAMP_FIELDS = ("target", "first", "last", "min", "max", "reads", "powered_reads", "rail_windows",
               "shortest_window_reads", "max_gap_us", "read_errors", "disabled_reads", "full", "partial")


def lamp_metrics(value):
    # A failed sampler reports -1 for an unobserved level. Keep it for diagnostics.
    if len(value) > 80 or not re.fullmatch(r"[0-9]{1,2},(?:(?:-1|[0-9]{1,2}),){4}(?:[0-9]{1,10},){8}[0-9]{1,10}", value):
        return None
    return dict(zip(LAMP_FIELDS, map(int, value.split(","))))


def qualify_lamp_observation(link, step, record, target, *, waves=None, full_only=False, idle_dip=None):
    record.update(status="UNQUALIFIED", requested=target)
    if idle_dip is not None:
        record["expected_idle_dip"] = idle_dip
    try:
        value = link.wait(step, timeout=90)
    except Failure as failure:
        if failure.step == step and (sample := lamp_metrics(failure.reason)):
            record.update(sample)
        raise

    sample = lamp_metrics(value)
    require(sample is not None, step, "missing fourteen-field physical frontlight observation")
    record.update(sample)
    require(sample["target"] == target and sample["first"] == sample["last"] == sample["max"] == target,
            step, "measured endpoints or peak differ from the requested lamp")
    require(sample["read_errors"] == 0 and 0 < sample["max_gap_us"] <= 50000,
            step, "lamp sampling failed or exceeded the 50 ms observation gap")
    reads, powered, windows = sample["reads"], sample["powered_reads"], sample["rail_windows"]
    shortest, full, partial = sample["shortest_window_reads"], sample["full"], sample["partial"]
    require(sample["disabled_reads"] == (0 if target else reads), step, "lamp enable changed during observation")
    if idle_dip is not None:
        require(sample["min"] == idle_dip and idle_dip < target and reads >= 5 and
                (powered, windows, shortest, full, partial) == (0, 0, 0, 0, 0), step,
                "observer missed the deliberate idle dip or recorded a panel update during the control")
    else:
        require(sample["min"] == target, step, "measured lamp dipped during the refresh")
        require(windows == full + partial and windows > 0 and shortest >= 3 and
                powered >= shortest * windows and (windows > 1 or powered == shortest) and
                reads >= powered + windows + 1, step, "incomplete readings before, during or after the rail windows")
        require((waves is None or (full, partial) == waves) and (not full_only or partial == 0), step,
                "sampled panel windows do not match the expected waveform")
    record["status"] = "PASS"
    return value


def qualify_interactions(link, elf):
    link.overall += 660
    results, observations = {}, {}
    report = {"status": "INCOMPLETE", "results": results, "frontlight_observations": observations}
    link.report["interaction_checks"] = report
    link.boot("feedback", elf)
    link.ready()
    visits = ("back", "library", "drawer", "display")
    owner_level = {f"menu-light-46-{visit}": dict(target=46)
                   for visit in ("all", "power", "power-back", "library", "drawer", "display")}
    gray = {f"menu-light-gray-{visit}": dict(target=55, full_only=True) for visit in visits}
    mono = {f"menu-light-mono-{visit}": dict(target=63) for visit in visits}
    lamps = {**owner_level, "menu-light-control": dict(target=55, idle_dip=20), **gray, **mono,
             "guard-gray-drop": dict(target=32, waves=(1, 0)), "guard-mono-drop": dict(target=20, waves=(0, 1))}
    steps = ("slider-drawer", "refresh-input", "slider-menu-46", *owner_level, "slider-menu-restore",
             "grayscale-input", "slider-display", "menu-light-control", *gray,
             "slider-gray-drop", "guard-gray-drop", "slider-peak", "mono-input", *mono,
             "slider-reader", "guard-mono-drop", "feedback-fresh-back")
    for step in steps:
        if step in lamps:
            observations[step] = {}
            results[step] = qualify_lamp_observation(link, step, observations[step], **lamps[step])
            continue
        value = link.wait(step, timeout=90)
        if step.startswith("slider-"):
            match = re.fullmatch(r"([0-9]{1,2}),([0-9]{1,2}),24,0,1", value)
            require(match, step, "stationary input redrew the panel or release did not settle exactly once")
            before, after = map(int, match.groups())
            expected = {"slider-menu-46": (24, 46), "slider-menu-restore": (46, 24),
                        "slider-display": (24, 55), "slider-gray-drop": (55, 32),
                        "slider-peak": (32, 63), "slider-reader": (63, 20)}
            require(before <= 63 and before != after and (before, after) == expected.get(step, (before, 24)),
                    step, "slider did not cross the required levels")
        elif step.endswith("-input"):
            require(value == "18,0,1", step, "busy touch or held release reached the destination")
        else:
            require(value == "3", step, "fresh Back did not work on all brightness surfaces")
        results[step] = value
    require(link.frames is not None and link.frames.saved == {"busy-wait"}, "feedback-frame", "missing wait notice on the physical framebuffer")
    link.boot("resumeui", elf)
    link.ready()
    resume = link.wait("resumeui-complete", timeout=360)
    match = re.fullmatch(r"(\d+),(\d+),(\d+),([a-f0-9]{8})", resume)
    require(match and int(match[1]) >= 18 and int(match[2]) == 2 and int(match[3]) >= 1 and int(match[4], 16),
            "resumeui-complete", "missing independent input, wait window or stable passage evidence")
    report.update(status="PASS", wait_frame="busy-wait", dedicated_resume=resume)


def qualify_publisher_font(link, elf):
    from publisher_font_fixture import build
    archive, original_font = build()
    require(0 < len(archive) <= 65536, "publisher-size", "generated EPUB exceeds serial fixture limit")
    expected = sha(archive)
    link.overall += 240
    link.boot("publisher", elf)
    link.wait("publisher-intake", status="READY")
    # A failed sender must let the bounded receiver close its .part and park before cleanup.
    link.pending_reboot = True
    link.send(f"EPUB {len(archive)} {expected}")
    for offset in range(0, len(archive), 1024):
        require(link.wait("publisher-chunk", status="READY") == str(offset), "publisher-chunk", "unexpected byte offset")
        block = archive[offset:offset+1024]
        try:
            if link.s.write(block) != len(block):
                raise OSError("short write")
            link.s.flush()
        except OSError:
            link.disconnected = True
            raise Failure("publisher-transfer", "USB fixture write interrupted") from None
    card = link.wait("publisher-card")
    link.ready()
    opened = link.wait("publisher-edition")
    decoded = link.wait("publisher-decoded")
    saved = link.wait("publisher-save")
    require(card == opened == expected, "publisher-card", "published edition SHA-256 differs from generated EPUB")
    require(decoded == original_font, "publisher-decoded", "decoded bytes differ from the bundled font")
    require(re.fullmatch(r"1,0,(?!00000000)[0-9a-f]{8}",saved), "publisher-save", "missing rendered second passage")
    link.boot("fontresume", elf)
    link.ready()
    reopened = link.wait("publisher-edition")
    decoded_again = link.wait("publisher-decoded")
    resumed = link.wait("publisher-resume")
    require(reopened == expected and decoded_again == original_font, "publisher-resume", "edition or decoded font changed after reset")
    require(resumed == saved, "publisher-resume", "saved passage or framebuffer changed after reset")
    link.report["publisher_font"] = {"status": "PASS", "epub_bytes": len(archive), "epub_sha256": expected,
                                     "card_before_reset_sha256": opened, "card_after_reset_sha256": reopened,
                                     "decoded_font_sha256": decoded, "resumed_font_sha256": decoded_again,
                                     "css_registered_glyph": "R", "radio_off_on_both_boots": True, "saved_passage": saved}


def record_lan_fixture(report, stats_path):
    try:
        stats = json.loads(stats_path.read_text())
    except (OSError, ValueError):
        return
    counters = ("tcp", "tls", "tls_failed", "get", "read_client_hello", "write_server_hello", "read_client_key_exchange",
                "read_finished", "write_finished", "ui_root", "ui_libraries", "ui_other", "ui_retry_required",
                "ui_pond", "ui_editions", "ui_recent", "ui_quiet")
    report["lan_fixture_counts"] = {key: stats[key] for key in counters if type(stats.get(key)) is int}


def download_verification(link):
    if getattr(link, "stage", "") in ("native", "nativeres"):
        return link.report["native_qualification"]["download_verification"]
    return link.report["download_verification"]


def record_download_frame(link, label, page):
    body = getattr(link.frames, "passage_bodies", {}).get(label)
    if body is not None:
        download_verification(link).setdefault("passage_frames", {})[label] = {**body, "page": page}


def verify_download_frames(link, saved, restored):
    captures = download_verification(link).get("passage_frames", {})
    if captures:
        require(captures.keys() == {"download-source", "download-restored"}, "download-frames",
                "one acquired-passage capture is missing")
    for label, page in (("download-source", saved), ("download-restored", restored)):
        match = re.fullmatch(r"(\d{1,5}),(\d{1,10}),((?!00000000)[0-9a-f]{8})", page)
        require(match, "download-resume", "invalid acquired-passage locator or framebuffer fingerprint")
        if captures:
            require((int(match[1]) or int(match[2])) and captures[label]["fnv1a"] == match[3], "download-frames",
                    "captured body differs from the reported advanced passage or fingerprint")
    require(restored == saved, "download-resume", "offline downloaded title did not render the saved passage after reset")
    if captures:
        require(captures["download-source"]["sha256"] == captures["download-restored"]["sha256"], "download-frames",
                "acquired-passage pixels changed across reset")


def qualify_network(link, elf, args, station):
    with contextlib.ExitStack() as stack:
        if args.lan_profile:
            fixture = load_fixture(args.lan_profile)
        elif args.lan_bind:
            tmp = stack.enter_context(tempfile.TemporaryDirectory())
            try:
                fixture = stack.enter_context(lan_catalog.serve(args.lan_bind, Path(tmp), getattr(args,"lan_interface",None)))
            except (OSError, subprocess.SubprocessError):
                raise Failure("catalog", "temporary LAN fixture could not start", "BLOCKED") from None
            stack.callback(record_lan_fixture, link.report, Path(tmp) / "stats.json")
        else:
            raise Failure("catalog", "fixture LAN address unavailable", "BLOCKED")
        link.report["network"] = "IN PROGRESS"
        link.report["download_verification"] = {"fixture_sha256": fixture.sha256}
        stress = args.extended or args.reconnects
        if args.reconnects and not args.extended:
            link.overall += 300
        link.boot("netstress" if stress else "network", elf)
        link.ready()
        link.wait("network-params", status="READY")
        network_params(link, fixture, station)
        link.wait("catalog", timeout=540 if stress else 240)
        if getattr(args, "online_ux_checks", False) or link.report.get("online_journeys"):
            fixture_stats = args.lan_profile.parent if args.lan_profile else Path(tmp)
            online_measurements.read_lan_observations(link.report, fixture_stats / "stats.json", require)
            online_measurements.verify_suite(link.report, "lan", require)
        if stress:
            snapshots = {r["sample"] for r in link.report.get("resources", []) if r["boot"] == "netstress"}
            require({"first-join", "first-get", "reconnect-1", "reconnect-10"} <= snapshots, "reconnect-10", "missing reconnect resource samples")
            require(any(e["step"] == "reconnect-cycles" and e["value"] == "10" for e in link.trace),
                    "reconnect-10", "ten LAN join/leave cycles unverified")
            link.report["network_reconnects"] = 10
        link.wait("download-open")
        endpoint = link.wait("upload", status="READY")
        try:
            link.report["browser_upload_route"] = upload(
                endpoint, fixture, args.lan_profile.parent if args.lan_profile else None,
                link.report.setdefault("browser_upload_checks", []))
            link.send("UPLOADED " + link.run + " " + link.report["browser_upload_route"]["sha256"])
        except Exception:
            # A negative acknowledgement ends the reader's wait, stops its HTTP
            # server and radio, and parks peripherals before cleanup requests EN.
            link.pending_reboot = True
            try:
                link.send("ABORT " + link.run)
                link.report["upload_abort_sent"] = True
            except Failure:
                link.report["upload_abort_sent"] = False
            raise
        link.wait("upload")
        link.wait("temporary-ap-expiry")
        link.report["temporary_ap"]="WPA2 session start, accelerated expiry and radio teardown passed"
        downloaded = link.wait("download-save")
        record_download_frame(link,"download-source",downloaded)
        link.boot("downloaded", elf)
        link.ready()
        restored = link.wait("download-resume")
        record_download_frame(link,"download-restored",restored)
        verify_download_frames(link,downloaded,restored)
        hashes = link.report["download_verification"]
        require(hashes.get("card_after_reset_sha256") == hashes.get("card_before_reset_sha256") == fixture.sha256,
                "download-sha256", "missing independent card verification")
        missing = NETWORK_CHECKS - link.report.get("catalog_assertions", {}).keys()
        require(not missing, "catalog-assertions", "missing catalog evidence: " + ", ".join(sorted(missing)))
        link.report["network"] = "PASS"
    return fixture if args.lan_profile else None


def exercise(link, elf, args):
    offline_only = getattr(args, "offline_only", False)
    node_only = getattr(args,"native_node_revocation",None)
    route_probe = getattr(args, "native_probe", None) or node_only
    if getattr(args,"legacy_inventory",None) and not args.cleanup_run:
        bind_legacy(link,elf,args.legacy_inventory)
    link.boot("owner", elf)
    link.ready()
    prior = link.wait("owner-context")
    link.wait("dispatcher", timeout=12)
    if getattr(args,"owner_check",False) or getattr(args, "activate_qualified_native", None):
        link.report["owner_restored"]=True
        return
    if args.cleanup_run:
        try:
            cleanup_fixture(link, elf, lost_usb=True)
        finally:
            link.boot("owner", elf)
            link.ready()
            require(link.wait("owner-context") == prior, "owner-context", "personal reading context differs")
            link.wait("dispatcher", timeout=12)
            link.report["owner_restored"] = True
        return
    pending = None
    fixtures = False
    installed_fixture = None
    station = {}
    try:
        if not offline_only and not route_probe:
            station = load_station(args.station_profile)
        if args.inject == "image":
            link.boot("start", "0" * 64)
        start = "extstart" if args.extended or getattr(args, "resume_diagnostic", False) else "start"
        link.boot("missing" if args.inject == "missing" else start, elf)
        fixtures = True
        if args.inject == "serial":
            link.ready()
            link.s.close()
            link.wait("fixture-count")
        saved = offline(link)
        if not route_probe and not getattr(args, "network_only", False) and not getattr(args, "native_only", False) and not getattr(args, "native_preflight", False):
            exercise_controls(link, elf, args, saved)
        if getattr(args, "interaction_checks", False):
            qualify_interactions(link, elf)
        if getattr(args,"idle_sample",False):
            link.boot("idlesample",elf)
            link.ready()
            link.wait("idle-sample-start",status="READY")
            sample=int(link.wait("idle-sample",timeout=15))
            require(2000<=sample<=5000,"idle-sample","short timer did not expire")
            link.report["short_idle_sample_ms"]=sample
        if args.extended:
            link.overall += 2100
            link.boot("capacity", elf)
            link.ready()
            for step in ("shelf-199", "shelf-200", "search-200", "shelf-201", "recent-11", "capacity-cleanup"):
                value = link.wait(step, timeout=1400)
                if step.startswith(("shelf-", "search-")):
                    count, ms, *total = value.split(",")
                    expected = int(step.rsplit("-", 1)[1])
                    require(int(count) == expected and ms.isdecimal(), step, "invalid fixture benchmark observation")
                    label = "search_submit_to_results_ms" if step == "search-200" else "index_refresh_ms"
                    bench = {"books": expected, label: int(ms)}
                    if total:
                        require(step == "search-200" and len(total) == 1 and total[0].isdecimal() and
                                int(total[0]) >= int(ms), step, "invalid whole interaction duration")
                        bench["open_keyboard_type_and_submit_ms"] = int(total[0])
                    link.report.setdefault("card_benchmarks", []).append(bench)
            link.report["capacity"] = "PASS"
        if not route_probe and (getattr(args, "phase2_checks", False) or getattr(args, "native_profile", None)):
            link.boot("keyshift", elf)
            link.ready()
            require(link.wait("keyshift-letters") == "26", "keyshift-letters", "Shift glyphs differ")
            link.report["keyboard_shift"] = "PASS"
        if not route_probe and not offline_only and not getattr(args, "native_only", False) and not getattr(args, "native_preflight", False):
            installed_fixture = qualify_network(link, elf, args, station)
        if getattr(args, "native_profile", None):
            from native_qualification import qualify, qualify_preflight
            if not route_probe:
                qualify_preflight(link, elf, args, sys.modules[__name__])
            if node_only:
                from node_qualification import qualify_node
                qualify_node(link,elf,args,sys.modules[__name__])
            elif not getattr(args, "native_preflight", False):
                qualify(link, elf, args, sys.modules[__name__])
        if getattr(args, "publisher_font", False):
            qualify_publisher_font(link, elf)
        if getattr(args, "idle_timers", False):
            link.overall += 720
            link.boot("idletimers", elf)
            link.ready()
            idle_ten = int(link.wait("idle-10-start", status="READY"))
            started = time.perf_counter()
            ten = int(link.wait("idle-10-expiry", timeout=645))
            host_ms = round((time.perf_counter() - started) * 1000)
            require(link.wait("idle-auto-sleep") == "10", "idle-auto-sleep", "automatic shutdown did not checkpoint the 10-minute timeout")
            # The reader must produce its own next boot. An EN pulse here would mask a failed automatic sleep.
            link.boot("idlewake", elf, reset=False)
            link.ready()
            require(link.wait("idle-auto-wake") == "timer,radio-off", "idle-auto-wake", "deep-sleep timer wake or offline boot was not verified")
            idle_never = int(link.wait("idle-never-wait", status="READY"))
            time.sleep(12)
            link.send("U" * 32)
            require(link.wait("idle-never-armed", timeout=20) == "timer-off,ext0,uart0",
                    "idle-never-armed", "RTC did not confirm the untimed light-sleep wake sources")
            never = int(link.wait("idle-never-external-wake", timeout=20))
            require(idle_ten >= 15000 and idle_never >= 15000, "idle-dispatch", "ordinary inactivity interval missing")
            require(590000 <= ten <= 615000, "idle-10-expiry", "actual elapsed timeout differed")
            require(590000 <= host_ms <= 620000, "idle-10-expiry", "host elapsed time differed")
            require(11000 <= never <= 25000, "idle-never-external-wake", "external wake interval differed")
            link.report["idle_timers"] = {"ten_minute_elapsed_ms": ten, "host_elapsed_ms": host_ms,
                                          "ten_dispatch_idle_ms": idle_ten, "never_dispatch_idle_ms": idle_never,
                                          "automatic_deep_sleep_wake": "timer", "radio_off_after_wake": True,
                                          "never_timer_armed_us": 0, "never_wake_source": "uart0", "never_usb_wake_ms": never}
    except Exception as e:
        pending = e
    finally:
        # Cleanup and restore get an independent bounded deadline after a stalled suite.
        link.overall = time.monotonic() + 200
        lost_usb = link.disconnected
        if lost_usb:
            try:
                link.reconnect()
            except Failure as e:
                link.report["cleanup"] = "BLOCKED"
                raise pending or e
        if fixtures:
            try:
                cleanup_fixture(link, elf, lost_usb=lost_usb)
            except Exception as e:
                link.report["cleanup"] = "FAIL"
                pending = pending or e
        if getattr(args, "interaction_checks", False) and not pending:
            try:
                link.boot("ownerpanel", elf)
                link.ready()
                qualify_owner_panel(link)
            except Exception as e:
                pending = e
        try:
            demo = installed_fixture and not pending
            link.boot("demo" if demo else "owner", elf)
            link.ready()
            require(link.wait("owner-context") == prior, "owner-context", "personal reading context differs")
            if demo:
                link.wait("demo-params", status="READY")
                network_params(link, installed_fixture, station)
                link.wait("demo")
            link.wait("dispatcher", timeout=12)
            if getattr(args, "interaction_checks", False) and not pending:
                observe_owner_dispatcher(link)
            link.report["owner_restored"] = True
        except Exception as e:
            pending = pending or e
            # A failed startup can itself trigger a reboot. Observe it once to get
            # the owner back to reading; keep the first failure in the verdict.
            if isinstance(e, Failure) and e.step in ("platform-card", "touch-ready", "touch-driver", "wait-window"):
                link.report["owner_restore_first_failure"] = {"step": e.step, "reason": e.reason}
                try:
                    link.boot("owner", elf)
                    link.ready()
                    require(link.wait("owner-context") == prior, "owner-context", "personal reading context differs")
                    link.wait("dispatcher", timeout=12)
                    link.report["owner_restored"] = True
                except (Failure, OSError):
                    pass
    if pending:
        raise pending


def qualify_owner_panel(link):
    link.overall += 50  # The maximum-level cold trial now waits a full minute.
    result = {"status": "INCOMPLETE", "cycles": []}
    link.report["owner_display_check"] = result
    def lamp_sample(step, light, enabled, raw):
        expected = (1, 63 - light) if light else (0, -1)
        require((enabled, raw) == expected, step, "physical lamp enable or DAC readback differs from requested brightness")
        return {"enabled": bool(enabled), "dac_raw": raw if enabled else None}

    state = link.wait("owner-panel-settings", status="READY", timeout=15)
    match = re.fullmatch(r"(-?\d{1,3}),(-?\d{1,3}),(\d{1,2})", state)
    require(match, "owner-panel-settings", "missing saved and effective owner light")
    flag, stored, selected = map(int, match.groups())
    require(0 <= selected <= 63 and (flag != 1 or not 0 <= stored <= 63 or selected == stored),
            "owner-panel-settings", "selected light differs from the valid saved card preference")
    result.update(saved_flag=flag, card_level=stored, saved_light=selected)
    settings = [("saved", selected)]
    if selected != 55:
        settings.append(("review", 55))
    settings.append(("max", 63))
    for setting, target in settings:
        for temperature in ("cold", "warm"):
            step = f"owner-panel-{setting}-{temperature}"
            long_idle = setting == "max" and temperature == "cold"
            value = link.wait(step, status="READY", timeout=95 if long_idle else 36)
            match = re.fullmatch(r"(\d{1,2}),([13]),(\d{1,8}),([01]),(-1|\d{1,3})", value)
            require(match, step, "missing brightness, display mode, idle interval or physical lamp reading")
            light, bits, gap, enabled, raw = map(int, match.groups())
            if not result["cycles"]:
                result["pixel_bits"] = bits
            warm = temperature == "warm"
            require(light == target and 0 <= light <= 63 and bits == result["pixel_bits"], step,
                    "display mode or requested owner brightness changed")
            cold_minimum = 60000 if long_idle else 10000
            require(gap <= 1000 if warm else gap >= cold_minimum, step, "panel idle interval does not qualify")
            cycle = {"setting": setting, "start": temperature, "light": light, "idle_ms": gap}
            result["cycles"].append(cycle)
            cycle["lamp_before"] = lamp_sample(step, light, enabled, raw)
            expected = (0, 1) if warm and bits == 1 else (1, 0)
            during = cycle["lamp_during"] = {}
            qualify_lamp_observation(link, f"owner-light-{setting}-{temperature}", during, light, waves=expected)
            value = link.wait(step, timeout=35)
            match = re.fullmatch(r"([01]),([01]),(\d{1,8}),([01]),(-1|\d{1,3})", value)
            require(match, step, "missing completed waveform counts, duration or physical lamp reading")
            full, partial, duration, enabled, raw = map(int, match.groups())
            cycle["lamp_after"] = lamp_sample(step, light, enabled, raw)
            require((full, partial) == expected and duration > 0, step,
                    "power-good and completed production waveform were not verified")
            # The fixture starts its sampler before the waveform timer and stops it afterwards.
            if duration * 1000 > during["reads"] * during["max_gap_us"]:
                during["status"] = "UNQUALIFIED"
                raise Failure(step, "sample count and maximum gap cannot cover the reported waveform duration")
            cycle.update(full=full, partial=partial, waveform_ms=duration, power_good_verified=True)
    value = link.wait("owner-panel", timeout=15)
    link.pending_reboot = True  # The owner probe parks its peripherals before the next boot.
    match = re.fullmatch(r"(\d{1,2}),(\d{1,2}),(book|library),1,1,([01]),(-1|\d{1,3})", value)
    require(match and int(match[1]) == int(match[2]) == result["saved_light"], "owner-panel",
            "owner brightness, caller or saved reading position was not restored")
    result["restored_lamp"] = lamp_sample("owner-panel", int(match[2]), int(match[4]), int(match[5]))
    result.update(restored_light=int(match[2]), caller=match[3], preference_verified=True, position_verified=True)
    result["warm_waveform"] = "partial" if result["pixel_bits"] == 1 else "full-grayscale"
    result["status"] = "PASS"


def observe_owner_dispatcher(link, seconds=60):
    from reader_trace import diagnostic
    deadline = time.monotonic() + seconds
    fatal = {"rom-reset", "app-start", "panic", "abort", "brownout", "task-watchdog", "stack-overflow"}
    while time.monotonic() < deadline:
        raw = link.s.readline()
        if not raw:
            continue
        event = diagnostic(raw)
        early_boot = event and event["event"] == "app" and event["args"][1:2] == [1]
        if event and (event["event"] in fatal or early_boot):
            link.report["owner_stability_failure"] = event
            raise Failure("owner-stability", "owner dispatcher restarted or faulted during passive observation")
    link.report["owner_stability_seconds"] = seconds


def start_review(serial, report, log_path):
    offline_only = report.get("qualification_scope") == "offline-only"
    expected_network = "NOT RUN" if offline_only else "PASS"
    final_boots = ("owner",) if offline_only else ("demo", "owner")
    scopes_passed = (report.get("offline") == "PASS" and report.get("network") == expected_network and
                     report.get("touch_loop", {}).get("status") == "PASS")
    if report.get("owner_activation") == "PASS":
        evidence = report.get("activation_evidence", {})
        native_passed = report.get("native") == "PASS" or (evidence.get("native") == "PASS" and
                        re.fullmatch(r"[0-9a-f]{24}", evidence.get("native_run", "")))
        scopes_passed = native_passed and all(
            evidence.get(k) == "PASS" for k in ("offline", "network", "touch_loop"))
        final_boots = ("owner",)
    require(scopes_passed and report.get("owner_restored") and
            report.get("dispatcher_ready") and report["dispatcher_ready"][-1]["boot"] in final_boots,
            "review-listener", "completed tests and a live owner dispatcher are required")
    from reader_trace import start_review_listener
    try:
        start_review_listener(serial.fileno(), log_path)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError):
        report["review_listener"] = "FAIL"
        raise Failure("review-listener", "could not start passive monitoring") from None
    report["review_listener"] = "STARTED"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build-dir", type=Path, required=True)
    scope = p.add_mutually_exclusive_group()
    scope.add_argument("--native-preflight", action="store_true", help="exercise fresh private challenges, cancel, expiry and radio-off without owner interaction")
    scope.add_argument("--native-only", action="store_true", help="verify the installed image and run the native device suite with isolated reading state")
    scope.add_argument("--native-node-revocation", type=Path, metavar="CORE", help="verify one separate ephemeral node against a completed native core report")
    p.add_argument("--native-core-sha256", help="SHA-256 of the unmodified native core report")
    p.add_argument("--defer-node-revocation", action="store_true", help="run all native checks except disposable-node enrollment")
    p.add_argument("--native-node-receipt",type=Path,help="completed standalone node-expiry receipt for saved-report activation")
    p.add_argument("--native-node-receipt-sha256",help="SHA-256 of the standalone receipt")
    scope.add_argument("--network-only", action="store_true",
                       help="after qualifying the disposable two-book shelf, run only acquisition and intake")
    scope.add_argument("--native-probe", choices=("automatic", "derp", "revoked"),
                       help="diagnose one trusted EPUB acquisition with the existing reader identity on the installed image")
    scope.add_argument("--offline-only", action="store_true",
                       help="run the selected offline checks and restore the owner profile without using a LAN fixture")
    scope.add_argument("--resume-diagnostic", action="store_true",
                       help="repeat the extended fixture setup, settings and dedicated Library Resume on the installed image")
    scope.add_argument("--activate-qualified-native", nargs=3, type=Path,
                       metavar=("OFFLINE_REPORT", "LAN_REPORT", "NATIVE_REPORT"),
                       help="apply a previously qualified reader identity after all three physical suites pass on the installed image")
    p.add_argument("--interaction-checks", action="store_true", help="replay contacts during full refresh, grayscale, brightness drags and dedicated Library Resume")
    p.add_argument("--phase2-checks", action="store_true", help="also compare all 26 Shift glyphs on the physical reader")
    p.add_argument("--native-profile", type=Path, help="0600 restricted catalog profile for the physical reader's own tunnel")
    p.add_argument("--travel-station", type=Path, help="0600 temporary native test station credentials; otherwise use the reader's configured station")
    p.add_argument("--nas-lan-address", help="known NAS LAN IPv4 to block and verify at the reader's Wi-Fi interface")
    p.add_argument("--native-auth-key-file", type=Path, help="optional mode-0600 single-use tagged reader enrollment key")
    p.add_argument("--native-revocation-key-file", type=Path, help="optional separate single-use tagged enrollment key for the sacrificial RAM-only node")
    p.add_argument("--native-revocation-report", type=Path,
                   help="revalidate a completed physical node expiry from the authorized interrupted same-image run")
    p.add_argument("--native-revocation-sha256", type=str.lower,
                   help="expected SHA-256 of the original public revocation report bytes")
    p.add_argument("--catalog-binding-file", type=Path, help="owner-only 32-byte HMAC key for on-reader catalog credential receipts")
    p.add_argument("--catalog-key-evidence", type=Path, help="public manifest of five independent physical catalog key receipts")
    p.add_argument("--catalog-key-evidence-sha256", type=str.lower, help="expected SHA-256 of the catalog key manifest")
    p.add_argument("--activate-with", nargs=2, type=Path, metavar=("OFFLINE_REPORT", "LAN_REPORT"),
                   help="after live native qualification, verify both same-image reports and activate the handoff identity")
    p.add_argument("--owner-reference", type=Path, help="compare normal owner state against a registered preflash report")
    p.add_argument("--online-ux-checks", action="store_true", help="require measured Online navigation, progress and e-paper completions")
    p.add_argument("--native-owner-reference", type=Path, help="verified activation receipt for the reader's existing native identity")
    p.add_argument("--native-owner-sha256", type=str.lower, help="expected SHA-256 of that activation receipt")
    p.add_argument("--private-login-display", action="store_true", help="allow a local private desktop display during reader enrollment")
    p.add_argument("--publisher-font", action="store_true", help="stream a compact IDPF-obfuscated EPUB and verify its rendered face and offline resume")
    p.add_argument("--idle-sample",action="store_true",help="characterize a separate three-second fixture timer before the full idle test")
    p.add_argument("--idle-timers", action="store_true", help="measure the real ten-minute timeout and externally wake Never")
    p.add_argument("--owner-check", action="store_true", help="verify the running owner profile and dispatcher without starting fixtures")
    p.add_argument("--legacy-inventory",type=Path,help="pre-upgrade card-files.sha256 with matching local card-files directory")
    p.add_argument("--baud", type=int, choices=(115200, 230400, 460800), default=115200)
    p.add_argument("--live", action="store_true", help="print redacted serial test progress as it arrives")
    p.add_argument("--extended", action="store_true", help="add physical-card capacity checks and, when testing networking, ten LAN reconnections")
    p.add_argument("--reconnects", action="store_true", help="include ten verified LAN joins and reads in the standard suite")
    p.add_argument("--port", default=os.getenv("READER_PORT"), required=not os.getenv("READER_PORT"))
    p.add_argument("--expected-mac", default=os.getenv("READER_MAC"), required=not os.getenv("READER_MAC"))
    p.add_argument("--backup", type=Path, help="verified working-reader full flash backup")
    p.add_argument("--backup-sha256")
    p.add_argument("--demo-only", action="store_true", help="on natural wake, verify installed reader and reload the RAM-only LAN demo")
    network = p.add_mutually_exclusive_group()
    network.add_argument("--lan-profile", type=Path, help="running LAN fixture public.json; enable its demo on final boot")
    p.add_argument("--station-profile", type=Path, help="0600 local JSON with temporary test SSID and password")
    p.add_argument("--cleanup-run", help="after a cable interruption, clean only the named run and restore the owner profile")
    p.add_argument("--inject", choices=["image", "resume", "missing", "serial"], help="demonstrate a controlled failure on an installed candidate")
    network.add_argument("--lan-bind", help="workstation LAN IPv4 address for temporary HTTPS catalog")
    p.add_argument("--lan-interface", action="append", help="interface for the private temporary LAN fixture")
    p.add_argument("--test-only", action="store_true", help="verify installed bytes and run without rewriting")
    p.add_argument("--reports", type=Path, help="local report directory (default build-dir/test-reports)")
    p.add_argument("--review-log", type=Path, help="keep a passive redacted trace of the final review on the same USB session")
    args = p.parse_args()
    if bool(args.native_owner_reference) != bool(args.native_owner_sha256) or (args.native_owner_reference and
            (not re.fullmatch(r"[0-9a-f]{64}", args.native_owner_sha256) or not args.test_only or not args.owner_reference or
             not args.native_profile or args.native_auth_key_file or
             not (args.native_only or args.native_probe or args.native_node_revocation or args.activate_qualified_native))):
        p.error("existing native identity requires --native-owner-reference, --native-owner-sha256 and a matched native suite")
    if (bool(args.catalog_key_evidence) != bool(args.catalog_key_evidence_sha256) or
            (args.catalog_key_evidence_sha256 and not re.fullmatch("[0-9a-f]{64}", args.catalog_key_evidence_sha256))):
        p.error("--catalog-key-evidence requires its --catalog-key-evidence-sha256")
    if args.defer_node_revocation and (not (args.native_only and args.test_only and args.owner_reference) or
            args.native_auth_key_file or args.native_revocation_key_file or args.private_login_display or
            args.native_revocation_report or args.catalog_key_evidence or args.activate_with):
        p.error("--defer-node-revocation requires unattended --native-only --test-only --owner-reference")
    if (bool(args.native_node_revocation)!=bool(args.native_core_sha256) or
            args.native_core_sha256 and not re.fullmatch("[0-9a-f]{64}",args.native_core_sha256)):
        p.error("--native-node-revocation requires its exact --native-core-sha256")
    if args.native_node_revocation and (not (args.test_only and args.native_profile and args.owner_reference) or
            args.native_auth_key_file or bool(args.private_login_display)==bool(args.native_revocation_key_file) or
            args.inject or args.extended or args.publisher_font or args.reconnects or args.review_log):
        p.error("--native-node-revocation requires installed firmware, owner reference, and one disposable authorization method")
    if (bool(args.native_node_receipt)!=bool(args.native_node_receipt_sha256) or
            args.native_node_receipt_sha256 and not re.fullmatch("[0-9a-f]{64}",args.native_node_receipt_sha256) or
            args.native_node_receipt and (not args.activate_qualified_native or args.native_revocation_report or args.catalog_key_evidence)):
        p.error("--native-node-receipt requires its SHA-256 and --activate-qualified-native with the matching core")
    if args.native_probe == "revoked" and not args.catalog_binding_file:
        p.error("--native-probe revoked requires --catalog-binding-file")
    if args.catalog_binding_file and not (args.test_only and args.owner_reference and
            (args.native_probe in ("automatic","revoked") or args.native_only and args.catalog_key_evidence)):
        p.error("--catalog-binding-file requires an installed-image catalog key probe or native qualification with --owner-reference")
    if args.catalog_key_evidence and not (args.test_only and args.owner_reference and
            (args.native_only and args.catalog_binding_file or args.activate_qualified_native)):
        p.error("--catalog-key-evidence requires full installed native qualification and catalog binding, or saved-report activation")
    if (bool(args.native_revocation_report) != bool(args.native_revocation_sha256) or
            (args.native_revocation_sha256 and not re.fullmatch("[0-9a-f]{64}", args.native_revocation_sha256))):
        p.error("--native-revocation-report requires its --native-revocation-sha256")
    if args.native_revocation_report and (not args.test_only or not args.owner_reference or
            not (args.native_only or args.activate_qualified_native) or args.activate_with or args.inject or
            args.private_login_display or args.native_auth_key_file or args.native_revocation_key_file):
        p.error("--native-revocation-report requires an unattended installed-image native run or saved-report activation with --owner-reference")
    if args.activate_qualified_native and (not args.test_only or not args.native_profile or not args.owner_reference or
            args.activate_with or args.owner_check or args.demo_only or args.cleanup_run or args.inject or args.extended or
            args.private_login_display or args.native_auth_key_file or args.native_revocation_key_file):
        p.error("saved-report activation requires --test-only, --native-profile and --owner-reference")
    if args.resume_diagnostic:
        if (not args.test_only or args.inject or args.review_log or args.extended or args.publisher_font or
                args.phase2_checks or args.idle_timers or args.idle_sample):
            p.error("--resume-diagnostic requires --test-only and targets the settings, feedback and resume checks")
        args.offline_only = True
        args.interaction_checks = True
    if args.activate_with and not (args.native_only and args.test_only and args.native_profile and
                                   not args.inject and not args.cleanup_run):
        p.error("--activate-with requires --native-only --test-only --native-profile and a successful full native run")
    if args.native_only and (not args.native_profile or not args.test_only):
        p.error("--native-only requires --native-profile and --test-only")
    if args.native_probe and (not args.test_only or not args.native_profile or args.native_auth_key_file or
                              args.native_revocation_key_file or args.private_login_display or args.review_log or
                              args.interaction_checks or args.extended or args.publisher_font or args.idle_timers or
                              args.idle_sample or args.phase2_checks or args.reconnects):
        p.error("--native-probe requires --test-only, --native-profile and an existing identity; it runs one acquisition")
    if args.native_preflight and (not args.native_profile or args.native_auth_key_file or
                                  args.native_revocation_key_file or args.private_login_display):
        p.error("--native-preflight requires --native-profile and automatic, unapproved challenges")
    if not args.activate_qualified_native and bool(args.native_profile) != bool(args.nas_lan_address):
        p.error("--native-profile and --nas-lan-address are required together")
    if args.native_profile and (args.demo_only or args.owner_check or args.cleanup_run or args.inject or args.offline_only):
        p.error("native qualification requires a complete fixture run")
    if (args.travel_station or args.native_auth_key_file or args.native_revocation_key_file or args.private_login_display) and not args.native_profile:
        p.error("native provisioning arguments require --native-profile")
    if args.offline_only and (args.demo_only or args.cleanup_run or args.owner_check or args.reconnects):
        p.error("--offline-only is incompatible with --demo-only, --cleanup-run, --owner-check and --reconnects")
    if args.review_log is not None and (args.demo_only or args.cleanup_run or args.inject):
        p.error("--review-log requires a complete successful physical test suite")
    if args.demo_only and (not args.lan_profile or args.cleanup_run or args.inject or args.extended or args.reconnects):
        p.error("--demo-only requires --lan-profile and cannot run a fixture suite or cleanup")
    if not re.fullmatch(r"(?:[a-f\d]{2}:){5}[a-f\d]{2}", args.expected_mac.lower()):
        p.error("expected the registered reader MAC")
    if not args.demo_only and (not args.backup or not args.backup_sha256):
        p.error("flash and verify operations require --backup and --backup-sha256")
    if args.inject and not args.test_only:
        p.error("--inject requires --test-only")
    if args.cleanup_run and (not args.test_only or args.inject or not re.fullmatch("[a-f0-9]{24}", args.cleanup_run)):
        p.error("--cleanup-run requires a 24-digit hex run ID, --test-only and no injected fault")
    run = args.cleanup_run or secrets.token_hex(12)
    if args.live:
        print(f"Registered fixture run {run}", flush=True)
    reports = args.reports or args.build_dir / "test-reports"
    reports.mkdir(parents=True, exist_ok=True)
    operation = "cleanup" if args.cleanup_run else ("verify-installed" if args.test_only else "flash-and-test")
    if args.demo_only:
        operation = "demo-rearm"
    if args.owner_check:
        operation="owner-check"
    if args.activate_qualified_native:
        operation = "activate-qualified-native"
    report = {"run": run, "operation": operation, "offline": "NOT RUN", "network": "NOT RUN", "native": "NOT RUN", "owner_restored": False, "events": []}
    if args.offline_only:
        report["qualification_scope"] = "resume-diagnostic" if args.resume_diagnostic else "offline-only"
    try:
        image, table, elf, digest, build = build_image(args.build_dir)
        report.update({"build": build, "app_sha256": digest, "elf_sha256": elf, "app_bytes": image.stat().st_size,
                       "factory_slot_bytes": SLOT, "factory_free_bytes": SLOT - image.stat().st_size})
        if args.native_owner_reference:
            from native_owner_reference import load_reference
            report["native_owner_reference"] = load_reference(args.native_owner_reference, args.native_owner_sha256,
                                                                sys.modules[__name__])
        reference = None
        if args.owner_reference and not args.demo_only:
            from owner_reference import OwnerReference
            reference = OwnerReference(args.owner_reference, require)
        import serial
        # Coordinate repeated runners by resolved character device identity, including aliases.
        dev = Path(args.port).resolve(strict=True)
        require(dev.is_char_device(), "identity", "registered USB path is not a character device")
        lockdir = Path(os.getenv("XDG_RUNTIME_DIR", tempfile.gettempdir()))
        lock_path = lockdir / f"ribbit-flash-{os.getuid()}-{dev.stat().st_rdev}.lock"
        with os.fdopen(os.open(lock_path, os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600), "r+") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            if not args.demo_only:
                identify_and_flash(args, image, table)
                report["flash_verified"] = True
            s = serial.Serial(None, 115200, timeout=.5, write_timeout=3, exclusive=True)
            s.dtr = s.rts = False
            s.port = args.port
            with s:
                link = Link(s, run, report, args.live, args.expected_mac, reports / "frames" / run, reference)
                if args.demo_only:
                    rearm_demo(link, elf, args)
                else:
                    exercise(link, elf, args)
                    if args.activate_with or args.activate_qualified_native:
                        from native_activation import activate
                        activate(link, elf, args, sys.modules[__name__])
                    if reference is not None:
                        reference.finish(link, require)
                    if args.review_log is not None:
                        start_review(s, report, args.review_log)
        report["status"] = "PASS"
    except Failure as e:
        report.update(status=e.status, first_failing_step=e.step, reason=e.reason)
        if "native_route_probe" in report:
            report["native_route_probe"]["status"] = e.status
        if report.get("native_preflight", {}).get("status") == "IN PROGRESS":
            report["native_preflight"]["status"] = e.status
            if not args.native_preflight:
                report["native"] = "BLOCKED"
        if report["native"] == "IN PROGRESS": report["native"] = e.status
        if not args.offline_only and (report["network"] == "IN PROGRESS" or e.step == "catalog"):
            report["network"] = e.status
        elif not args.native_probe and report["offline"] == "NOT RUN" and any(x["boot"] in ("start", "extstart", "missing") for x in report["events"]):
            report["offline"] = e.status
    except (OSError, ValueError, KeyError, ImportError, http.client.HTTPException) as e:
        report.update(status="FAIL", first_failing_step="runner", reason=f"{type(e).__name__}: runner dependency, input or I/O error")
        if "native_route_probe" in report:
            report["native_route_probe"]["status"] = "FAIL"
        if report.get("native_preflight", {}).get("status") == "IN PROGRESS":
            report["native_preflight"]["status"] = "FAIL"
        if report["native"] == "IN PROGRESS": report["native"] = "FAIL"
        if report.get("native_node_revocation",{}).get("status") == "IN PROGRESS":
            report["native_node_revocation"]["status"] = "FAIL"
        if report["network"] == "IN PROGRESS":
            report["network"] = "FAIL"
    path = reports / ((run + "-cleanup-" + secrets.token_hex(4) if args.cleanup_run else run) + ".json")
    with path.open("x") as f:
        json.dump(report, f, indent=2)
        f.write("\n")
    print(report["status"], report.get("first_failing_step", ""), path)
    return 0 if report["status"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
