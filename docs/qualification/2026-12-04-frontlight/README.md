# Steady frontlight on the original Inkplate 6PLUS

The registered original blue reader runs `3.1.2-rrui-I6P-20261204-0833Z`. Its saved frontlight is 46 of 63. The firmware restores the selection after the first physical display update at boot and keeps it through subsequent menu changes. The three brightness sliders retain their native 0–63 range and apply the chosen level during the drag.

| Owner Library at level 46 | Previous 2346Z | Initial repair 0708Z | Installed 0833Z |
| --- | ---: | ---: | ---: |
| Full redraw after 10 seconds idle | 3,099 ms | 1,358 ms | 1,354 ms |
| Next partial redraw | 2,345 ms | 665 ms | 665 ms |

Across six full and partial owner Library refreshes at 46, 55 and 63, the initial repair recorded 621 enable-pin and DAC readings. Each matched the selected level. The largest gap was 13.093 ms. The maximum-brightness full refresh followed a 60-second idle. The installed build repeated the six refreshes and restored the Library, saved reading state, card preference and physical lamp setting. [Before and after measurements](owner-panel.json) · [Installed build test](passage-investigation.json)

## Reproducing the brightness dip

The owner selected 46 of 63. The card and clock agreed. The previous firmware deliberately reduced every high-brightness refresh to level 12, waited at least 1.6 seconds and ramped back to the selection. Its owner test sampled the DAC before and after the waveform. Both readings matched even when the lamp had visibly dimmed. The hands-on listener captured only an automatic sleep refresh before USB disconnected.

On the connected original board, removing the reduction alone caused a power-on reset at 46 on the first full refresh after ten seconds idle. The diagnostic retained the raw wiper value 17 up to rail startup. Restoring the original board’s panel power sequence and separating initial lamp turn-on from the first waveform allowed operation at maximum brightness. With the first owner Library frame completed at lamp-off, the next two full and two partial waveforms returned true power-good at 63. Separate runs included ten and ninety seconds at maximum with the panel off before a full refresh. Earlier processor-sleep experiments still reset at 63, even with power-good confirmed before output enable. The diagnostic images were temporary. [Bench comparisons](bench-comparisons.json)

The application now sends byte-valued commands for panel logic and the power sequencer, waits 100 ms for the logic supply, and asserts VCOM after verified power-good. It releases VCOM before shutdown. The boot gate reads the panel control pins, PMIC power-good and lamp enable after the first successful waveform. It applies the saved brightness once the panel is off. Menu, orientation and display-mode changes share the same gate for the rest of that boot. Routine redraws read the selected level and issue a lamp write only if the hardware no longer matches it. [Original 6PLUS driver](https://github.com/SolderedElectronics/Inkplate-Arduino-library/blob/11.2.2/src/boards/Inkplate6PLUS/Inkplate6PLUSDriver.cpp#L545-L623) · [TI TPS65186 sequencing](https://www.ti.com/lit/ds/symlink/tps65186.pdf#page=17)

## Release checks

The fixture replays contact reports through the real touch worker and controller dispatcher. An independent task samples the physical lamp-enable pin and DAC while the main task redraws the e-paper. Each accepted capture includes readings before, during and after every panel output-enable interval. The host rejects a missed interval, a read error, a drop from the selection or a sampling gap beyond 50 ms. A deliberate idle excursion from 55 to 20 and back to 55 verifies that the observer can catch a dip between identical endpoints.

| Disposable profile | Physical menu route |
| --- | --- |
| Owner’s level 46, monochrome | Drawer → All Settings → Power → All Settings → Library → drawer → Display |
| Level 55, grayscale | Display → drawer → Library → drawer → Display |
| Level 63, monochrome | Display → drawer → Library → drawer → Display |

The host test exercises all 64 brightness selections through a completed menu frame and checks for a lamp write, repair or delay. On the reader, the release checks also cover the first redraw after lowering the Display slider to 32 and the reader Light slider to 20. Repeated stationary contact samples must produce zero redraws until release, followed by one update. A separate Resume test verifies that input during the busy notice cannot navigate away from the restored passage. [Physical USB results](qualification.json)

Both complete runs passed on the installed 0833Z image. The extended offline run `d67b05b7bc4eaafa13b163c7` collected 2,011 lamp readings across 14 menu transitions. The private run collected 2,012 across the same transitions. All 4,023 readings matched the selection, with zero read errors and a longest interval of 32.525 ms. The first redraw after each slider release held the newly selected level. The earlier 0708Z offline run independently measured the same routes at 2,017 points. [Physical verdicts and sampling intervals](qualification.json)

The offline run recovered eleven reading positions and a publisher-font passage, verified the Library at 199, 200 and 201 books, and timed automatic sleep at 600,000 ms. It woke with the radio off and also verified an external wake with the “Never” timeout. Both final runs restored the owner's Library, saved position and brightness of 46, then observed the dispatcher for 60 seconds. The final offline run handed its existing USB connection to the passive listener at `reports/ui-v1-frontlight/hands-on-trace.jsonl`. [Offline and owner results](qualification.json)

## Investigating the downloaded passage

Two complete 0708Z private runs passed the lamp checks, catalog requests, ten Wi-Fi reconnects and browser upload. Both overall verdicts were **FAIL**. The acquired test book had the same SHA-256 and saved position `(1, 0)` across reboot. The page-body fingerprint was `90074b8b` before reboot and `fd78ab3b` afterward. The host rejected the difference. Four earlier private runs and a desktop render using the exact book and pinned FreeType 2.14.3 reproduced `fd78ab3b`. The two failing runs retained fingerprints only for those pages. [Run IDs, verdicts and raw report hashes](passage-investigation.json)

The capture-enabled fixture saves both untouched pages after checking the nonce-owned test directory and the SHA-256 of the acquired book. The host verifies each framebuffer's CRC and passage fingerprint and compares the SHA-256 of all 84,896 native bytes in the reading area. The 0810Z ten-reconnect run and a separate touch, sleep, storage and acquisition run each matched the desktop reference in all 776,192 portrait pixels. A diagnostic build also returned to Chapter Two twelve times with the same result. [Isolated comparisons](passage-investigation.json)

Two instrumented runs stopped after a single invalid lamp reading, one at 55 and one at 63. All completed readings on those two transitions matched the selection. The original monitor collapsed a hardware error or invalid wiper value into a single counter. It also imposed separate 20 ms transfer timeouts. The revised monitor uses the remaining time in the same 50 ms observation window and retains the failing I²C register, status and timing. An unsuccessful read or excessive actual gap still fails qualification. A separate diagnostic boot lost acknowledgements from the internal I/O expander after display setup. The RTC continued to respond, and cleanup and owner restoration both succeeded. [Diagnostic runs](passage-investigation.json)

On 0833Z, full private run `51adc92ba5127725ac10ee7c` repeated the original sequence and passed. All 14 menu transitions held their selected levels across 2,012 independent readings. The longest interval was 32.525 ms. After all 17 catalog checks, ten reconnects and a paired browser upload, the captured pages before and after reboot each matched the independent Chapter Two reference in all 776,192 pixels. The earlier 0708Z discrepancy did not recur in this sequence. Its cause remains unknown. [Physical comparison](passage-investigation.json)

## Git history

| Commit on `ribbitreader/catalog` | Reason for the change |
| --- | --- |
| `b2d65ab` | Observe the enabled lamp and its actual wiper during menu updates, including a deliberately introduced dip between matching endpoints. |
| `bf2f534` | Send the original board's power-sequence register bytes and verify the selected lamp level through a panel refresh. |
| `49e97b7` | Wait for the first completed physical frame and confirmed rail shutdown before turning on the saved lamp. |
| `76eceb0` | Test the owner's level-46 navigation route and the first full redraw after one minute at maximum brightness. |
| `bef9f26` | Capture both acquired test pages across reboot so a future discrepancy can be located on screen. |
| `85bd549` | Keep the real 50 ms sampling limit and identify the endpoint if a hardware read fails. This is the source of the installed application. |
| `8fea7aa` | Exercise all 64 steady menu settings in the host test. |

## Reproduce the qualification

The app SHA-256 is `e7b6b7f5ccdd5a52e2fe4587a644d68c4a1173160936164fb8a79b24d02da2e8`. It was built from firmware commit `85bd549` with ESP-IDF 5.5.4 and the original `INKPLATE_6PLUS` target. The pinned vendor revision is `7eed505`. CMake applies the original-board power changes to a build-local copy. The image, ELF, SDK configuration and partition map are archived at `firmware/.phase1/images/e7b6b7f5ccdd5a52/` in the outer workspace. The initial repair used commit `76eceb0` and is archived separately at `firmware/.phase1/images/7e4aaf2b593d11a2/`.

The handoff image, SHA-256 file and source manifest are under `firmware/candidates/ui-v1/3.1.2-rrui-I6P-20261204-0833Z/` in the outer workspace. Use the registered board and backup arguments from the previous handoff with the build archive. Run `--test-only --offline-only --extended --interaction-checks --publisher-font --idle-sample --idle-timers` for the offline gate. The private acquisition run uses `--test-only --reconnects --interaction-checks` and the private station and temporary HTTPS fixture. For the last run, supply a fresh path to `--review-log` to retain the live USB connection. Raw reports and fixture framebuffer captures are under `reports/ui-v1-frontlight/device/`. [USB setup and command](../2026-12-03-reader-feedback/README.md#repeat-the-hardware-qualification)

For visual acceptance, leave the lamp at 46, open All Settings, choose Power, go Back, and open Display. Watch the illuminated margin during those changes. The bench measures the lamp’s electrical setting. This on-glass check covers perceived brightness.
