# Steady frontlight on the original Inkplate 6PLUS

The registered original blue reader runs `3.1.2-rrui-I6P-20261204-0708Z`. Its saved frontlight is 46 of 63. The firmware restores the selection after the first physical display update at boot and keeps it through subsequent menu changes. The three brightness sliders retain their native 0–63 range and apply the chosen level during the drag.

| Owner Library at level 46 | Previous 2346Z | Installed 0708Z |
| --- | ---: | ---: |
| Full redraw after 10 seconds idle | 3,099 ms | 1,358 ms |
| Next partial redraw | 2,345 ms | 665 ms |

Across six full and partial owner Library refreshes at 46, 55 and 63, the bench collected 621 enable-pin and DAC readings. Each matched the selected level. The largest gap was 13.093 ms. The maximum-brightness full refresh followed a 60-second idle. The test verified the same Library, saved reading state, card preference and physical brightness upon return. [Before and after measurements](owner-panel.json)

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

The release checks also cover the first redraw after lowering the Display slider to 32 and the reader Light slider to 20. Repeated stationary contact samples must produce zero redraws until release, followed by one update. A separate Resume test verifies that input during the busy notice cannot navigate away from the restored passage. [Physical USB results](qualification.json)

The extended offline run `b6caa9dfda8038deb62f8a3f` passed all 14 menu transitions with 2,017 lamp readings and a longest gap of 13.417 ms. The first draw after each slider release held the new selection. The run restored the saved passage after sleep, checked eleven reading positions, and woke from the ten-minute timeout with the radio off. The final owner profile retained level 46. [Offline device verdict](qualification.json)

The first private run, `623a0d64a37e788fdd5352f4`, passed the lamp checks, catalog requests, ten Wi-Fi reconnects and browser upload. Its overall verdict was **FAIL**. The acquired test book had the same SHA-256 and saved position `(1, 0)` across reboot. The page-body fingerprint was `90074b8b` before reboot and `fd78ab3b` afterward. The host rejected the difference. Four earlier private runs and a desktop render using the exact book and the pinned FreeType 2.14.3 reproduced `fd78ab3b`. This device run retained fingerprints only for these two frames, so the pixels responsible for the difference could not be identified from its log. The raw report is `reports/ui-v1-frontlight/device/623a0d64a37e788fdd5352f4.json` in the outer workspace.

## Reproduce the qualification

The app SHA-256 is `7e4aaf2b593d11a26b7af63f192dee899a164903b6fce0503dfeef694e9ff086`. It was built from firmware commit `76eceb0` with ESP-IDF 5.5.4 and the original `INKPLATE_6PLUS` target. The pinned vendor revision is `7eed505`. CMake applies the original-board power changes to a build-local copy. The image, ELF, SDK configuration and partition map are archived at `firmware/.phase1/images/7e4aaf2b593d11a2/` in the outer workspace.

Use the registered board and backup arguments from the previous handoff with this archive. Run `--test-only --offline-only --extended --interaction-checks --publisher-font --idle-sample --idle-timers` for the offline gate. The private acquisition run uses `--test-only --reconnects --interaction-checks` and the private station and temporary HTTPS fixture. Logs and framebuffer captures are under `reports/ui-v1-frontlight/device/`. [USB setup and command](../2026-12-03-reader-feedback/README.md#repeat-the-hardware-qualification)

For visual acceptance, leave the lamp at 46, open All Settings, choose Power, go Back, and open Display. Watch the illuminated margin during those changes. The bench measures the lamp’s electrical setting. This on-glass check covers perceived brightness.
