"""Correlate the registered reader's external EN pulse with its actual boot chain."""
import re
import time


# Fixed public names from the original ESP32 ROM RESET_REASON enumeration.
ROM_REASONS = {
    b"POWERON_RESET": "power-on", b"SW_RESET": "software", b"SW_CPU_RESET": "software-cpu",
    b"DEEPSLEEP_RESET": "deep-sleep", b"OWDT_RESET": "legacy-watchdog", b"SDIO_RESET": "sdio",
    b"TG0WDT_SYS_RESET": "timer0-system-watchdog", b"TG1WDT_SYS_RESET": "timer1-system-watchdog",
    b"RTCWDT_SYS_RESET": "rtc-system-watchdog", b"INTRUSION_RESET": "intrusion",
    b"TGWDT_CPU_RESET": "timer-cpu-watchdog", b"RTCWDT_CPU_RESET": "rtc-cpu-watchdog",
    b"EXT_CPU_RESET": "external-cpu", b"RTCWDT_BROWN_OUT_RESET": "brownout",
    b"RTCWDT_RTC_RESET": "rtc-watchdog",
}
RESET_FIELD = re.compile(rb"(?<![A-Za-z0-9_])rst:[ \t]*(0x[0-9A-Fa-f]{1,2})(?=[ \t,(])")
STRAP_FIELD = re.compile(rb"(?<![A-Za-z0-9_])boot:[ \t]*(0x[0-9A-Fa-f]{1,2})(?=[ \t,()]|$)")
FATAL_TEXT = (b"panic'ed", b"guru meditation", b"abort()", b"brownout detector", b"watchdog got triggered",
              b"stack canary", b"stack overflow", b"backtrace:", b"invalid header")


def observe_line(raw, app_wait_seen):
    line = raw.strip()
    rom = re.fullmatch(rb"rst:(0x[0-9a-fA-F]{1,2}) \(([A-Z0-9_]{1,32})\),\s*boot:(0x[0-9a-fA-F]{1,2}) \(([A-Z0-9_]{1,32})\)", line)
    if rom:
        code, strap = int(rom[1], 16), int(rom[3], 16)
        reason = {b"POWERON_RESET": "power-on", b"RTCWDT_RTC_RESET": "rtc-watchdog"}.get(rom[2], "other")
        return dict(event="rom", code=code, reason=reason, strap=strap,
                    mode="SPI_FAST_FLASH_BOOT" if rom[4] == b"SPI_FAST_FLASH_BOOT" else "other")
    error = re.fullmatch(rb"flash read err,\s*(?:0x)?([0-9a-fA-F]{1,8})", line)
    if error:
        return dict(event="flash-read", address=int(error[1], 16))
    if line == b"ets_main.c 371":
        return dict(event="rom-flash-exit")
    mode = re.fullmatch(rb"mode:(DIO|DOUT|QIO|QOUT),\s*clock div:([0-9]{1,3})", line)
    if mode:
        return dict(event="flash-mode", mode=mode[1].decode(), div=int(mode[2]))
    boot = re.fullmatch(rb"RRTRACE app ([0-9]{1,12}),1,([0-9]{1,2}),(-?[0-9]{1,2})", line)
    if boot:
        return dict(event="app-boot", sdk=int(boot[2]), wake=int(boot[3]))
    sdk = re.fullmatch(rb"RR-RESET ([0-9]{1,2})", line)
    if sdk:
        return dict(event="sdk", reason=int(sdk[1]))
    if line == b"RR1 WAIT":
        return dict(event="wait")
    if any(token in line for token in (b"panic'ed", b"Guru Meditation", b"abort() was called",
            b"Brownout detector", b"watchdog got triggered", b"Stack canary", b"stack overflow",
            b"Backtrace:", b"rst:", b"RR-RESET", b"RR1 WAIT", b"flash read err", b"invalid header")):
        return dict(event="invalid-boot")
    if not app_wait_seen and line.startswith((b"RR1 ", b"RRFRAME ", b"RRPRIVATE ", b"RR-I2C", b"RR-ACK", b"RRTRACE app ")):
        return dict(event="intervening-app")
    return None


def release_line(raw, app_wait_seen):
    """Extract independent complete ROM fields from a damaged line without retaining its bytes."""
    line = raw.strip()
    if any(token in line.lower() for token in FATAL_TEXT):
        return {"event": "invalid-boot"}
    whole = observe_line(line, app_wait_seen)
    if whole is not None and whole["event"] == "rom":
        name = line.split(b"(", 1)[1].split(b")", 1)[0]
        whole.update(source="uart-rom-banner", code_valid=True, reason_valid=name in ROM_REASONS,
                     strap_valid=True, mode_valid=True, reason=ROM_REASONS.get(name, "other"))
        return whole
    if whole is not None and whole["event"] != "invalid-boot":
        return whole
    if not app_wait_seen and any(token in line for token in (b"RR1 ", b"RR-RESET", b"RRTRACE ", b"RRFRAME ", b"RRPRIVATE ")):
        return {"event": "intervening-app"}
    if b"rst:" not in line:
        return whole
    if line.count(b"rst:") != 1 or line.count(b"boot:") > 1:
        return {"event": "invalid-boot"}
    code = RESET_FIELD.search(line)
    strap = STRAP_FIELD.search(line)
    reasons = [name for token, name in ROM_REASONS.items() if b"(" + token + b")" in line]
    if len(reasons) > 1:
        return {"event": "invalid-boot"}
    mode = re.search(rb"\((SPI_FAST_FLASH_BOOT|SPI_FLASH_BOOT|DOWNLOAD_BOOT)\)", line)
    event = dict(event="rom-fields", source="uart-rom-reset-field", code_valid=code is not None,
                 reason_valid=bool(reasons), strap_valid=strap is not None, mode_valid=mode is not None)
    if code:
        event["code"] = int(code[1], 16)
    if reasons:
        event["reason"] = reasons[0]
    if strap:
        event["strap"] = int(strap[1], 16)
    if mode:
        event["mode"] = mode[1].decode("ascii")
    return event


class BootTrace:
    def __init__(self, run, elf):
        self.record = {"source_run": run, "source_elf": elf, "events": []}
        self.park_ns = self.assert_ns = self.release_ns = None
        self.wait_seen = False

    def park(self):
        self.park_ns = time.monotonic_ns()

    def check_park(self, require):
        require(self.park_ns is not None and self.assert_ns is None, "native-cold-reset",
                "external reset requires one freshly verified native fixture park")

    def assert_en(self):
        self.assert_ns = time.monotonic_ns()
        self.record["park_to_en_us"] = (self.assert_ns - self.park_ns) // 1000

    def release_en(self):
        self.release_ns = time.monotonic_ns()
        self.record["en_hold_us"] = (self.release_ns - self.assert_ns) // 1000

    def observe(self, raw):
        if self.release_ns is None:
            return
        item = release_line(raw, self.wait_seen)
        if item is None:
            return
        self.wait_seen |= item["event"] == "wait"
        item["after_en_us"] = (time.monotonic_ns() - self.release_ns) // 1000
        if len(self.record["events"]) < 24:
            self.record["events"].append(item)
        else:
            self.record["overflow"] = True


class SoftwareFallback:
    """Observe the fixture's unconditional software restart without pulsing EN."""

    def __init__(self, run, elf, source_stage="nativeprep"):
        self.record = dict(source_run=run, source_elf=elf, source_stage=source_stage,
                           events=[], host_en_pulses=0)
        self.park_ns = None
        self.wait_seen = False

    def park(self):
        self.park_ns = time.monotonic_ns()

    def observe(self, raw):
        if self.park_ns is None or self.wait_seen:
            return
        item = observe_line(raw, False)
        if item is None:
            return
        self.wait_seen = item["event"] == "wait"
        item["after_park_us"] = (time.monotonic_ns() - self.park_ns) // 1000
        if len(self.record["events"]) < 24:
            self.record["events"].append(item)
        else:
            self.record["overflow"] = True


def control_duration(control, run, elf, require):
    """Verify the unforced native preflight restart on the same run and app."""
    return _control_duration(control, run, elf, require, ("nativeprep", "native"))


def _control_duration(control, run, elf, require, stages):
    step = "native-cold-control"
    require(control.get("source_run") == control.get("matched_run") == run and
            control.get("source_elf") == control.get("matched_elf") == elf and
            (control.get("source_stage"), control.get("matched_stage")) == stages and
            control.get("host_en_pulses") == 0 and
            not control.get("overflow") and not control.get("interrupted"), step,
            "missing uninterrupted same-image, same-run unforced fallback")
    events = control["events"]
    pattern = [e["event"] for e in events]
    prefix = pattern[:-3]
    require(pattern[-3:] == ["app-boot", "sdk", "wait"] and
            prefix in ([], ["rom"], ["flash-mode"], ["rom", "flash-mode"]) and
            events[-3].get("sdk") == events[-2].get("reason") == 3 and events[-3].get("wake") == 0,
            step, "the unforced fallback did not reach a fresh software-reset application")
    if "rom" in prefix:
        require(events[0].get("code") in (3, 12) and events[0].get("mode") == "SPI_FAST_FLASH_BOOT",
                step, "unexpected reset before the fallback software boot")
    times = [e["after_park_us"] for e in events]
    require(all(type(t) is int for t in times) and times == sorted(times) and
            11_500_000 <= times[0] <= times[-1] <= 20_000_000 and times[-1] - times[-3] <= 250_000,
            step, "unforced application fallback did not follow the measured twelve-second firmware park")
    return times[-1]


def classify(record, run, elf, firmware_reason, require):
    return _classify(record, run, elf, firmware_reason, require, 100_000, 2_000_000)


def _classify(record, run, elf, firmware_reason, require, min_hold, max_hold):
    step = "native-cold-reset"
    require(record.get("source_run") == record.get("matched_run") == run and
            record.get("source_elf") == record.get("matched_elf") == elf and
            record.get("park_to_en_us", 0) >= 4_000_000 and min_hold <= record.get("en_hold_us", 0) <= max_hold and
            not record.get("overflow"), step, "missing run-bound parked EN pulse or matching verified application")
    events = record["events"]
    times = [obj["after_en_us"] for obj in events]
    pattern = [obj["event"] for obj in events]
    require(times and all(0 <= t <= 15_000_000 for t in times) and times == sorted(times) and
            pattern[-2:] == ["sdk", "wait"] and str(events[-2]["reason"]) == firmware_reason,
            step, "incomplete reset evidence or inconsistent SDK observation")
    # The app emits Boot before the handshake. Capture it when present and reject
    # an earlier app, including one which got as far as Boot without issuing WAIT.
    if "app-boot" in pattern:
        require(pattern.count("app-boot") == 1 and pattern[-3] == "app-boot" and
                str(events[-3]["sdk"]) == firmware_reason, step, "intervening or inconsistent app boot")
    observed = [obj for obj in events if obj["event"] != "app-boot"]
    shape = [obj["event"] for obj in observed]
    if firmware_reason in ("1", "2"):
        normal = [obj for obj in observed if obj["event"] != "flash-mode"]
        shapes = [obj["event"] for obj in normal]
        require(shape in (["sdk", "wait"], ["rom", "sdk", "wait"], ["flash-mode", "sdk", "wait"],
                          ["rom", "flash-mode", "sdk", "wait"]) and
                (shapes[0] != "rom" or
                 (normal[0]["code"] == 1 and normal[0]["reason"] == "power-on" and
                  normal[0]["mode"] == "SPI_FAST_FLASH_BOOT")), step, "unexpected events on an ordinary cold boot")
        return "power-on" if firmware_reason == "1" else "external"
    require(firmware_reason == "7" and
            shape == ["rom", "flash-read", "rom-flash-exit", "rom", "flash-mode", "sdk", "wait"],
            step, "watchdog without the complete observed pre-application ROM flash retry")
    first, error, exit_line, second, flash, sdk, wait = observed
    require((first["code"], first["reason"], second["code"], second["reason"]) == (1, "power-on", 16, "rtc-watchdog") and
            first["mode"] == second["mode"] == "SPI_FAST_FLASH_BOOT" and first["strap"] == second["strap"] == 0x32 and
            error["address"] == 0x1000 and (flash["mode"], flash["div"]) == ("DIO", 2), step,
            "reset cause, boot strap, failed offset or stock flash mode differs from the measured reader")
    # This board produced the first banner at 9.6 ms, failed at 13.9 ms,
    # retried at 358 ms and reached the app's WAIT at 2.51 s on both trials.
    require(first["after_en_us"] <= 250_000 and error["after_en_us"] - first["after_en_us"] <= 200_000 and
            exit_line["after_en_us"] - error["after_en_us"] <= 100_000 and
            100_000 <= second["after_en_us"] - error["after_en_us"] <= 1_500_000 and
            flash["after_en_us"] - second["after_en_us"] <= 250_000 and
            100_000 <= sdk["after_en_us"] - second["after_en_us"] <= 10_000_000 and
            wait["after_en_us"] - sdk["after_en_us"] <= 250_000, step, "pre-application retry timing differs")
    return "power-on-with-rom-flash-retry"


def _quiet(sample, minimum, require):
    interval = sample.get("span_us", 0)
    reads = sample.get("reads", 0)
    longest = sample.get("max_gap_us", 0)
    require(all(type(x) is int for x in (interval, reads, longest)) and sample.get("bytes") == 0 and
            minimum <= interval <= minimum + 2_000_000 and 0 < longest <= 1_000_000 and
            reads >= minimum // 1_000_000 and interval <= reads * longest,
            "native-cold-reset", "continuous bounded UART observation during hardware hold is unverified")
    return interval


def classify_physical(record, run, elf, firmware_reason, require):
    """Qualify either an observed cold boot or a held reset against this native run's software control."""
    if "software_control" not in record:
        return classify(record, run, elf, firmware_reason, require)
    fallback = control_duration(record["software_control"], run, elf, require)
    return _classify_held(record, run, elf, firmware_reason, require, fallback, 22_000_000)


def physical_observation(outcome):
    rom, intervening = {
        "external-en-inhibit-release-partial-rom": ("partial-rom-fields", "unclassified"),
        "external-en-inhibit-release-rom-silent": ("silent", "unclassified"),
        "power-on-with-rom-flash-retry": ("complete-flash-retry", "rtc-watchdog"),
        "power-on": ("ordinary-cold-start", "none-observed"),
        "external": ("ordinary-cold-start", "none-observed"),
    }[outcome]
    return dict(external_en="verified", rom_observation=rom, intervening_reset=intervening)


def classify_cleanup_rehearsal(record, run, elf, firmware_reason, hold_s, require):
    """Measure the two diagnostic cleanup resets independently of native release qualification."""
    require(hold_s in (22, 26), "cold-rehearsal", "unrecognized diagnostic hold duration")
    fallback = _control_duration(record["software_control"], run, elf, require, ("cleanup", "cleanup"))
    return _classify_held(record, run, elf, firmware_reason, require, fallback, hold_s * 1_000_000)


def _classify_held(record, run, elf, firmware_reason, require, fallback, minimum_hold):
    """Verify uninterrupted inhibition past the unforced fallback, then correlate boot with EN release."""
    step = "native-cold-reset"
    quiet = _quiet(record.get("before_en", {}), 4_000_000, require)
    held = _quiet(record.get("during_en", {}), minimum_hold, require)
    duration = record.get("en_hold_us", 0)
    park = record.get("park_to_en_us", 0)
    require(held <= duration <= held + 250_000 and quiet <= park <= quiet + 250_000 and
            park + held >= fallback + 3_000_000 and record.get("source_run") == record.get("matched_run") == run and
            record.get("source_elf") == record.get("matched_elf") == elf and not record.get("overflow"), step,
            "the same-image external reset did not inhibit the measured firmware fallback")
    events = record["events"]
    shape = [e["event"] for e in events]
    app = ["app-boot", "sdk", "wait"]
    retry = ["rom", "flash-read", "rom-flash-exit", "rom", "flash-mode"]
    if record.get("uart_capture", {}).get("release_parser") == 2:
        require(shape[-3:] == app and events[-3].get("wake") == 0, step,
                "fresh application reported a wake or incomplete reset sequence")
    if firmware_reason != "7" or shape[-3:] != app or shape[:-3] == retry:
        # Retain the ordinary/stock-ROM sequence, strap, flash address and timing checks.
        return _classify(record, run, elf, firmware_reason, require, minimum_hold, minimum_hold + 2_250_000)
    capture = record.get("uart_capture", {})
    times = [e["after_en_us"] for e in events]
    startup = events[-3]
    require(startup.get("sdk") == events[-2].get("reason") == 7 and startup.get("wake") == 0 and
            all(type(x) is int for x in times) and times == sorted(times) and
            1_500_000 <= times[-3] <= 4_000_000 and times[-1] - times[-3] <= 250_000 and
            capture.get("discarded_during_en") == 0 and
            type(capture.get("first_byte_us")) is int and 0 <= capture["first_byte_us"] <= times[0] and
            all(type(capture.get(k)) is int for k in ("bytes_first_750ms", "bytes_first_2s", "bytes")) and
            0 <= capture["bytes_first_750ms"] <= capture["bytes_first_2s"] <= capture["bytes"] and
            capture["bytes"] >= 32, step,
            "missing clean release-correlated application startup after board-level inhibition")
    if shape[:-3]:
        _partial_power_on(events[:-3], capture, require)
        return "external-en-inhibit-release-partial-rom"
    require(capture.get("unknown_pre_wait_lines") == 0, step, "unclassified text before a claimed silent ROM")
    return "external-en-inhibit-release-rom-silent"


def _partial_power_on(prefix, capture, require):
    """Require a literal early POR field. Classify the physical reset while leaving missing ROM stages unknown."""
    step = "native-cold-reset"
    early = capture.get("early_lines", [])
    require(capture.get("release_parser") == 2 and capture.get("early_lines_omitted") == 0 and
            0 < len(early) <= 32 and type(capture.get("unknown_pre_wait_lines")) is int and
            capture["unknown_pre_wait_lines"] >= 0 and capture["bytes_first_750ms"] > 0 and
            all(type(row.get("length")) is int and 0 < row["length"] < 2048 and
                type(row.get("nonprinting")) is int and 0 <= row["nonprinting"] <= row["length"] and
                type(row.get("after_en_us")) is int and 0 <= row["after_en_us"] <= 750_000 for row in early),
            step, "missing fresh bounded UART observations for a partial ROM banner")
    positions = []
    por_time = None
    for row in prefix:
        kind = row["event"]
        stamp = row["after_en_us"]
        require(0 <= stamp <= 1_500_000, step, "unexpected event between ROM and fresh application")
        if kind in ("rom", "rom-fields"):
            source = "uart-rom-banner" if kind == "rom" else "uart-rom-reset-field"
            require(row.get("source") == source and all(type(row.get(k + "_valid")) is bool for k in
                    ("code", "reason", "strap", "mode")) and
                    (not row["strap_valid"] or row.get("strap") == 0x32) and
                    (not row["mode_valid"] or row.get("mode") == "SPI_FAST_FLASH_BOOT"),
                    step, "unexpected ROM source, boot strap, or boot mode")
            code = row.get("code") if row["code_valid"] else None
            reason = row.get("reason") if row["reason_valid"] else None
            if code is None and reason is None:
                continue  # Unreadable reset fields do not establish a cause.
            if por_time is None:
                require(code == 1 and reason in (None, "power-on") and stamp <= 250_000 and
                        any(item.get("kind") == kind and 0 <= stamp - item["after_en_us"] <= 10_000 for item in early),
                        step, "no correctly delimited early power-on reset code")
                por_time = stamp
                position = 0
            else:
                require(code in (None, 16) and reason in (None, "rtc-watchdog") and
                        100_000 <= stamp - por_time <= 1_500_000, step, "contradictory ROM reset after power-on")
                position = 3
        elif kind == "flash-read":
            require(por_time is not None and row.get("address") == 0x1000 and stamp - por_time <= 200_000,
                    step, "unexpected flash read offset or time")
            position = 1
        elif kind == "rom-flash-exit":
            position = 2
        elif kind == "flash-mode":
            require((row.get("mode"), row.get("div")) == ("DIO", 2), step, "unexpected stock flash mode")
            position = 4
        else:
            require(False, step, "panic or intervening application during physical restart")
        require(not positions or positions[-1] < position, step, "contradictory ROM stage ordering")
        positions.append(position)
    require(por_time is not None and positions[0] == 0, step, "partial ROM capture lacks observed power-on")
