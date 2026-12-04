import copy
from collections import deque
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from cold_reset import (BootTrace, SoftwareFallback, classify, classify_physical, control_duration,
                        observe_line, physical_observation, release_line)
import flash_and_test as runner


RUN, ELF = "a" * 24, "b" * 64
POR = b"rst:0x1 (POWERON_RESET),boot:0x32 (SPI_FAST_FLASH_BOOT)"
WDT = b"rst:0x10 (RTCWDT_RTC_RESET),boot:0x32 (SPI_FAST_FLASH_BOOT)"
# The measured original 6PLUS's stock-ROM retry, including the normal app
# Boot breadcrumb emitted before RR-RESET. Times are relative to EN release.
RETRY = [(9647, POR), (13879, b"flash read err, 1000"), (13964, b"ets_main.c 371"),
         (358428, WDT), (369257, b"mode:DIO, clock div:2"), (2510810, b"RRTRACE app 615,1,7,0"),
         (2510898, b"RR-RESET 7"), (2510991, b"RR1 WAIT")]


def trace(lines, matched_run=RUN):
    base = 4_150_000_000
    stamps = iter([0, 4_000_000_000, base] + [base + t * 1_000 for t, _ in lines])
    recorded = BootTrace(RUN, ELF)
    with patch("time.monotonic_ns", side_effect=lambda: next(stamps)):
        recorded.park()
        recorded.check_park(runner.require)
        recorded.assert_en()
        recorded.release_en()
        for _, raw in lines:
            recorded.observe(raw)
    recorded.record.update(matched_run=matched_run, matched_elf=ELF)
    return recorded.record


class NativeColdReset(unittest.TestCase):
    def classify(self, record, reason):
        return classify(record, RUN, ELF, reason, runner.require)

    def refused(self, lines, reason="7"):
        with self.assertRaises(runner.Failure) as failure:
            self.classify(trace(lines), reason)
        self.assertEqual(failure.exception.step, "native-cold-reset")

    def test_measured_precise_preapp_retry_and_two_direct_reasons(self):
        self.assertEqual(self.classify(trace(RETRY), "7"), "power-on-with-rom-flash-retry")
        for sdk, outcome in ((1, "power-on"), (2, "external")):
            with self.subTest(reason=sdk):
                normal = [(9100, POR), (15000, b"mode:DIO, clock div:2"),
                          (2100000, f"RRTRACE app 615,1,{sdk},0".encode()),
                          (2100100, f"RR-RESET {sdk}".encode()), (2100200, b"RR1 WAIT")]
                self.assertEqual(self.classify(trace(normal), str(sdk)), outcome)

    def test_failure_keeps_only_typed_fields(self):
        for raw in (b"RRTRACE app 9,7,4,5", b"extra rst:0x10 (SECRET)", b"invalid header: 0xdeadbeef",
                    b"panic'ed (forbidden raw data)", b"RRPRIVATE secret example"):
            result = observe_line(raw, False)
            self.assertIn(result["event"], ("invalid-boot", "intervening-app"))
            self.assertEqual(len(result), 1)

    def test_gpio12_vendor_park_replays_both_recorded_original_reader_trials(self):
        # 1793dc6c081ebb730445618d-cleanup-50ede2dd.json recorded these seven
        # typed events and times without collecting the optional app breadcrumb.
        lines = [raw for _, raw in RETRY if not raw.startswith(b"RRTRACE ")]
        for hold, times in ((150990, (9565,13922,14019,359290,370186,2511411,2511471)),
                            (801043, (9514,13811,13909,358968,369871,2511348,2511436))):
            with self.subTest(en_hold_us=hold):
                replay = trace(list(zip(times, lines, strict=True)))
                replay["en_hold_us"] = hold
                self.assertEqual(self.classify(replay, "7"), "power-on-with-rom-flash-retry")

    def test_no_generic_watchdog_or_warm_reset_can_qualify(self):
        for reason, code, name in ((3, 3, "SW_RESET"), (5, 8, "TG1WDT_SYS_RESET"),
                                   (7, 16, "RTCWDT_RTC_RESET"), (8, 5, "DEEPSLEEP_RESET")):
            with self.subTest(reason=reason):
                self.refused([(10000, f"rst:0x{code:x} ({name}),boot:0x32 (SPI_FAST_FLASH_BOOT)".encode()),
                              (2100000, f"RR-RESET {reason}".encode()), (2100100,b"RR1 WAIT")], str(reason))
        self.refused([(10000,POR),(2100000,b"RR-RESET 7"),(2100100,b"RR1 WAIT")])

    def test_missing_misordered_or_interleaved_retry_markers_fail(self):
        for i in (0, 1, 2, 3, 4, 6, 7):
            with self.subTest(missing=i):
                self.refused(RETRY[:i] + RETRY[i+1:])
        for raw in (b"RR1 WAIT", b"RRTRACE app 3,1,1,0", b"RRTRACE app 3,6,1,0",
                    b"RR-RESET 1", b"rst:0x3 (SW_RESET),boot:0x32 (SPI_FAST_FLASH_BOOT)",
                    b"Guru Meditation Error", b"invalid header: 0xffff", b"RR1 invalid private data"):
            with self.subTest(intervening=raw):
                self.refused(RETRY[:3] + [(20000,raw)] + RETRY[3:])
        self.refused(RETRY[:2] + [RETRY[3],RETRY[2]] + RETRY[4:])
        self.refused(RETRY + [(3020000,b"RR1 WAIT")])

    def test_wrong_address_image_strap_reason_or_timing_fails(self):
        for idx, replacement in ((0, (9650, POR.replace(b"POWERON_RESET",b"OTHER"))),
                                (1, (13879,b"flash read err, 8000")),
                                (3, (358428,WDT.replace(b"0x32",b"0x12"))),
                                (3, (19500,WDT)), (4,(369257,b"mode:QIO, clock div:1")),
                                (5,(2510810,b"RRTRACE app 600,1,3,0"))):
            with self.subTest(at=idx, replacement=replacement):
                changed = RETRY.copy()
                changed[idx] = replacement
                self.refused(changed)
        self.refused(RETRY, "3")
        for key,value in (("source_elf","c"*64), ("matched_elf","c"*64), ("matched_run","c"*24),
                          ("source_run","c"*24), ("en_hold_us",0), ("park_to_en_us",1), ("overflow",True)):
            data = copy.deepcopy(trace(RETRY))
            data[key] = value
            with self.subTest(swapped=key), self.assertRaises(runner.Failure):
                self.classify(data, "7")

    def test_nativeres_refuses_unverified_native_source_without_accessing_serial(self):
        for stage,pending,old_elf in (("native",False,ELF), ("native",True,"c"*64), ("owner",True,ELF)):
            link = runner.Link(object(), RUN, {"events":[]})
            link.stage,link.pending_reboot,link.matched_elf = stage,pending,old_elf
            with self.subTest(prior=stage),self.assertRaises(runner.Failure) as failure:
                link.boot("nativeres", ELF)
            self.assertEqual(failure.exception.step,"native-cold-reset")

    def wire_boot(self, chunks, control=None):
        class Serial:
            def __init__(self):
                self.ns = 0
                self.lines = deque([(0, f"RR1 {RUN} reset-ready READY -".encode())])
                self.chunks = deque()
                self.bytes = bytearray()
                self.rts_low = False
                self.commands = []
                self.flushes = []
                self.release_ns = None

            @property
            def rts(self):
                return self.rts_low

            @rts.setter
            def rts(self, value):
                if self.rts_low and not value:
                    self.release_ns = self.ns
                    self.chunks.extend((self.ns + us * 1000, part) for us, part in chunks)
                    # Bytes can already be in the host FIFO before the RTS ioctl returns.
                    self.arrivals()
                self.rts_low = value

            def arrivals(self):
                while self.chunks and self.chunks[0][0] <= self.ns:
                    self.bytes.extend(self.chunks.popleft()[1])

            @property
            def in_waiting(self):
                self.arrivals()
                return len(self.bytes)

            def read(self, size):
                if not self.bytes:
                    if not self.chunks:
                        self.ns+=500_000_000
                        return b""
                    self.ns = max(self.ns,self.chunks[0][0])
                    self.arrivals()
                size = min(size,len(self.bytes))
                raw = bytes(self.bytes[:size])
                del self.bytes[:size]
                return raw

            def reset_input_buffer(self):
                self.flushes.append((self.ns,self.rts_low))
                self.lines.clear()
                self.bytes.clear()

            def read_until(self, _, __):
                when, raw = self.lines.popleft()
                self.ns = max(self.ns, when)
                return raw + b"\n"

            def write(self, value):
                command = value.decode().strip()
                self.commands.append(command)
                if command == f"RR1 {RUN} nativeres":
                    self.lines.append((self.ns, f"RR1 {RUN} identity PASS {ELF}".encode()))
                else:
                    self.lines.append((self.ns, f"RR1 {RUN} native-reset-cause OBSERVED 7".encode()))

            def flush(self):
                pass

            def sleep(self, duration):
                self.ns += round(duration * 1_000_000_000)

        serial = Serial()
        verification = {}
        report = {"events": [{"boot":"native", "step":"download-save", "status":"PASS", "value":"1,0,12345678"}],
                  "native_qualification": {"download_verification": verification}}
        link = runner.Link(serial, RUN, report)
        if control is not None:
            link.software_fallback=SoftwareFallback(RUN,ELF)
            link.software_fallback.record=control
        link.stage, link.matched_elf, link.pending_reboot = "native", ELF, True
        with patch("time.sleep", side_effect=serial.sleep), patch("time.monotonic_ns", side_effect=lambda: serial.ns):
            link.boot("nativeres", ELF)
            reason = link.wait("native-reset-cause", status="OBSERVED")
        self.assertEqual(serial.commands, [f"RR1 {RUN} nativeres", f"MATCH {RUN} {ELF}"])
        self.assertTrue(link.hardware_reset_sent)
        self.assertEqual(len(serial.flushes),1)
        when,asserted=serial.flushes[0]
        self.assertTrue(asserted)
        self.assertGreaterEqual(serial.release_ns-when,150_000_000)
        return verification["cold_boot_evidence"],reason

    def test_wire_qualifies_only_after_run_bound_park_and_image_handshake(self):
        record,reason=self.wire_boot([(us,line+b"\n") for us,line in RETRY])
        self.assertEqual(self.classify(record, reason), "power-on-with-rom-flash-retry")

    def test_immediate_release_fragments_bare_cr_and_combined_records_survive_boot(self):
        chunks=[(0,POR[:13]),(1300,POR[13:]+b"\rflash read err, 1000\rets_main.c 371\r\n"),
                (358428,WDT+b"\rmode:DIO, clock div:2\r"),
                (2510000,b"RRTRACE app 615,1,7,0\rRR-RESET 7\rRR1 WAIT\r\n")]
        record,reason=self.wire_boot(chunks)
        self.assertEqual(self.classify(record,reason),"power-on-with-rom-flash-retry")
        self.assertEqual(record["uart_capture"]["first_byte_us"],0)
        self.assertEqual(record["uart_capture"]["bytes_first_750ms"],sum(len(data) for _,data in chunks[:3]))

    def test_silent_rom_diagnostics_never_substitute_for_cold_proof(self):
        record,reason=self.wire_boot([(us,line+b"\n") for us,line in RETRY if us>2_000_000])
        self.assertEqual(record["uart_capture"]["bytes_first_2s"],0)
        self.assertGreater(record["uart_capture"]["first_byte_us"],2_000_000)
        with self.assertRaises(runner.Failure):
            self.classify(record,reason)

    def measured_control(self):
        class Unforced:
            def __init__(self):
                self.ns=0
                self.lines=deque([(0,f"RR1 {RUN} reset-ready READY -".encode()),
                    (14_100_000_000,b"RRTRACE app 600,1,3,0"),(14_100_100_000,b"RR-RESET 3"),
                    (14_100_200_000,b"RR1 WAIT")])
                self.commands=[]
            def read_until(self,_,__):
                self.ns,raw=self.lines.popleft()
                return raw+b"\n"
            def write(self,raw):
                self.commands.append(raw)
                if raw==f"RR1 {RUN} nativecore\n".encode():
                    self.lines.append((self.ns+1000,f"RR1 {RUN} identity PASS {ELF}".encode()))
            def flush(self): pass
        serial=Unforced()
        report={"events":[dict(boot="nativeprep",step="preflight-complete",status="PASS",value="-")],
                "native_qualification":{"download_verification":{}}}
        link=runner.Link(serial,RUN,report,mac="00:00:00:00:00:00")
        link.stage,link.matched_elf,link.pending_reboot="nativeprep",ELF,True
        link.defer_node_revocation=True
        with patch("time.monotonic_ns",side_effect=lambda:serial.ns):
            link.boot("native",ELF)
        control=link.software_fallback.record
        self.assertEqual(control_duration(control,RUN,ELF,runner.require),14_100_200)
        self.assertFalse(link.hardware_reset_sent)
        self.assertEqual(serial.commands,[f"RR1 {RUN} nativecore\n".encode(),
                                          f"MATCH {RUN} {ELF} 00:00:00:00:00:00\n".encode()])
        return control

    def test_same_run_unforced_fallback_and_monitored_long_en_release(self):
        control=self.measured_control()
        silent=[(us,line+b"\n") for us,line in RETRY if us>2_000_000]
        record,reason=self.wire_boot(silent,control)
        self.assertEqual(classify_physical(record,RUN,ELF,reason,runner.require),"external-en-inhibit-release-rom-silent")
        self.assertEqual(record["during_en"]["reads"],44)
        self.assertEqual(record["before_en"]["reads"],8)
        # Full ROM still takes the exact stock retry path with a long observed EN hold.
        complete,reason=self.wire_boot([(us,line+b"\n") for us,line in RETRY],control)
        self.assertEqual(classify_physical(complete,RUN,ELF,reason,runner.require),"power-on-with-rom-flash-retry")
        for field in ("prior-run","fallback-elapsed","firmware-cause","unforced","overlap","during-bytes",
                      "unobserved-second","prior-short","unknown-boot-text","late-app","truncated-rom","new-elf"):
            with self.subTest(issue=field):
                altered=copy.deepcopy(record)
                ca=altered["software_control"]
                if field=="prior-run": ca["source_run"]="d"*24
                if field=="fallback-elapsed": ca["events"][0]["after_park_us"]=1000
                if field=="firmware-cause": ca["events"][0]["sdk"]=7
                if field=="unforced": ca["host_en_pulses"]=1
                if field=="overlap": altered["before_en"]["bytes"]=1
                if field=="during-bytes": altered["during_en"]["bytes"]=1
                if field=="unobserved-second": altered["during_en"]["max_gap_us"]=1_005_000
                if field=="prior-short": altered["en_hold_us"]=150000
                if field=="unknown-boot-text": altered["uart_capture"]["unknown_pre_wait_lines"]=1
                if field=="late-app": altered["events"][0]["after_en_us"]=5_500_000
                if field=="truncated-rom": altered["events"].insert(0,dict(event="rom",code=1,after_en_us=9500))
                if field=="new-elf": altered["matched_elf"]="d"*64
                with self.assertRaises(runner.Failure):
                    classify_physical(altered,RUN,ELF,"7",runner.require)

    def test_en_cannot_rearm_after_release(self):
        evidence = BootTrace(RUN, ELF)
        with self.assertRaises(runner.Failure):
            evidence.check_park(runner.require)
        evidence.park()
        evidence.check_park(runner.require)
        evidence.assert_en()
        evidence.release_en()
        with self.assertRaises(runner.Failure):
            evidence.check_park(runner.require)

    def measured_partial(self, first, extra=(), app=None):
        # Real C9 release timings from b3cc4a419777be25fb3e9c39. The prior
        # report contains no raw UART. These damaged bytes are explicit test inputs.
        chunks = [(3983, b"ets Jun  8 2016 00:22:57\r\n"), (9537, first + b"\r"),
                  (13700, b"flash read err, 1000\r"), (13811, b"e\x80s_ma\x9fn. 71\r"),
                  *extra, (2513975, app or b"RRTRACE app 613,1,7,0\r"), (2514004, b"RR-RESET 7\r"),
                  (2514082, b"RR1 WAIT\r")]
        return self.wire_boot(chunks, self.measured_control())

    def test_actual_release_timing_with_partial_fields_qualifies_only_physical_cold_boot(self):
        banner = b"\x80rst:0x1 (POWERON_RESET),boot:0x32 (SPI_FAST_FL\x9a"
        for raw, expected in ((banner, (True, True)), (b"\xb2rst:0x1 (POWE\x00ON_RE\xfc", (False, False))):
            with self.subTest(banner=raw):
                proof, reason = self.measured_partial(raw)
                field = proof["events"][0]
                self.assertEqual((field["code"], field["reason_valid"], field["strap_valid"]), (1, *expected))
                self.assertTrue(field["code_valid"])
                self.assertFalse(field["mode_valid"])
                outcome = classify_physical(proof, RUN, ELF, reason, runner.require)
                self.assertEqual(outcome, "external-en-inhibit-release-partial-rom")
                self.assertEqual(physical_observation(outcome), dict(external_en="verified",
                    rom_observation="partial-rom-fields", intervening_reset="unclassified"))
                self.assertTrue(any(item["nonprinting"] > 0 for item in proof["uart_capture"]["early_lines"]))
                self.assertNotIn("SECRET", str(release_line(b"rst:0x1 (SECRET) after private text", False)))

    def test_partial_banner_requires_intact_por_and_rejects_contradictions(self):
        cases = ((b"rst:0x1", ()), (b"rst:0x10x (RTCWDT_RTC_RESET)", ()),
                 (b"rst:0x1F (POWERON_RESET)", ()), (b"rst:0x1 (SW_CPU_RESET),boot:0x32", ()),
                 (b"rst:0x1 (POWERON_RESET),boot:0x12 (SPI_FAST_FL", ()),
                 (b"rst:0x10 (RTCWDT_RTC_RESET),boot:0x32", ()),
                 (b"rst:0x1 (POWERON_RESET)", ((359000, b"rst:0x3 (SW_RESET),boot:0x32\r"),)),
                 (b"rst:0x1 (POWERON_RESET)", ((359000, b"RRTRACE app 12,1,3,0\r"),)),
                 (b"rst:0x1 (POWERON_RESET)", ((359000, b"garbled Backtrace: no addresses\r"),)))
        for first, extra in cases:
            with self.subTest(first=first, extra=extra):
                record, reason = self.measured_partial(first, extra)
                with self.assertRaises(runner.Failure):
                    classify_physical(record, RUN, ELF, reason, runner.require)
        cold, reason = self.measured_partial(b"rst:0x1 (POWERON_RESET)", app=b"RRTRACE app 613,1,7,4\r")
        with self.assertRaises(runner.Failure):
            classify_physical(cold, RUN, ELF, reason, runner.require)
        for raw in (b"rst:0x1 (POWERON_RESET) brownout detector was triggered", b"PANIC'ED: rst:0x1 ("):
            self.assertEqual(release_line(raw, False), {"event": "invalid-boot"})

    def test_historical_partial_capture_stays_unqualified(self):
        record, reason = self.measured_partial(b"rst:0x1 (POWERON_RESET)")
        record["events"][0] = dict(event="invalid-boot", after_en_us=9537)
        record["uart_capture"] = dict(discarded_during_en=0, bytes=2438, unknown_pre_wait_lines=16,
            bytes_first_750ms=399, bytes_first_2s=730, first_byte_us=3983)
        with self.assertRaises(runner.Failure):
            classify_physical(record, RUN, ELF, reason, runner.require)

    def test_saved_release_rechecks_both_fixture_parks_against_the_measured_control(self):
        from native_activation import check_acquisitions
        from test_split_node_qualification import core_report, event

        core = core_report()
        core["elf_sha256"] = ELF
        for row in core["events"]:
            if row["step"] == "identity":
                row["value"] = ELF
        warm = self.measured_control()
        record, reason = self.wire_boot([(us, raw + b"\n") for us, raw in RETRY if us > 2_000_000], warm)
        verification = core["native_qualification"]["download_verification"]
        verification.update(software_reset_control=warm, cold_boot_evidence=record, isolated_sdk_reason=int(reason),
                            cold_reset="external-en-inhibit-release-rom-silent",
                            physical_reset=physical_observation("external-en-inhibit-release-rom-silent"))
        for stage, expected in (("native", [event("nativeprep", "preflight-complete"),
                                            event("nativeprep", "reset-ready", status="READY")]),
                                ("nativeres", [event("native", "reset-ready", status="READY")])):
            start = next(i for i, row in enumerate(core["events"]) if row["boot"] == stage and row["step"] == "identity")
            core["events"][start:start] = expected
        check_acquisitions(core, runner.require)
        for issue in ("missing-park", "duplicate-park", "missing-control", "different-duration", "diagnostic-receipt"):
            changed = copy.deepcopy(core)
            proof = changed["native_qualification"]["download_verification"]
            if issue == "missing-park":
                changed["events"] = [row for row in changed["events"] if row["step"] != "reset-ready"]
            if issue == "duplicate-park":
                changed["events"].append(event("nativeprep", "reset-ready", status="READY"))
            if issue == "missing-control":
                proof["cold_boot_evidence"].pop("software_control")
            if issue == "different-duration":
                proof["software_reset_control"] = copy.deepcopy(warm)
                proof["software_reset_control"]["events"][-1]["after_park_us"] += 1
            if issue == "diagnostic-receipt":
                proof["software_reset_control"]["source_stage"] = "cleanup"
            with self.subTest(issue=issue), self.assertRaises(runner.Failure):
                check_acquisitions(changed, runner.require)


if __name__=="__main__":
    unittest.main()
