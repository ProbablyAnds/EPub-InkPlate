# RibbitReader hands-on repair handoff

The owner’s original blue Inkplate 6PLUS appeared to return to Library on Resume. The lamp cycled and brightness drags repeatedly refreshed the panel.

## Installed image and device result

The original blue Inkplate 6PLUS is running `3.1.1-rrui-I6P-20261203-2346Z`. The USB bench verified the installed application, completed the offline and private qualification, restored the owner's Library and reading context, then observed its input dispatcher for 60 seconds. The saved brightness at the beginning and end was 0. [Device results and source hashes](qualification.json) · [Wait window captured on the device](busy-wait.png)

| Trace this build | Value |
| --- | --- |
| Firmware source checkout | `a36db25f127d068652822e4c030a2e97afd72ee6` |
| Private USB runner and expected missing-receipt response | `b262a45` |
| Installed app SHA-256 | `c650f482f07a06284255dd535884f47a54f0711cd738544ea078804ea5c9ca3e` |
| Exact ELF SHA-256 | `49d580df5eb5945bf314caef4e5c93f8e2460cfd237a5fd73c1d2548798c737b` |
| Extended offline USB run | `d056fe10e7ede1d110ac70a7` |
| Private acquisition USB run | `e4fb37296e3e4cfc75b21577` |
| Archived release within the outer workspace | `firmware/candidates/ui-v1/3.1.1-rrui-I6P-20261203-2346Z/` |

This build used ESP-IDF 5.5.4, target `INKPLATE_6PLUS`, application version prefix `3.1.1-rrui` and the stock factory app slot at `0x10000`. The exact app, ELF, sdkconfig, partition table, source archive and tool-generated build descriptors are in the outer workspace at `firmware/.phase1/images/c650f482f07a0628/`. The source manifest records the pinned driver and hashes. A fresh build has its own timestamp.

The installed image was first flashed and verified during the integrated attempt. The release measurements then came from two `--test-only` runs on those bytes. The offline run selected `--offline-only --extended --interaction-checks --idle-sample --publisher-font --idle-timers`. The final private run selected `--reconnects --interaction-checks --review-log` and verified the ordinary owner dispatcher before opening the passive USB listener. The extended and private verdicts each have their own report and checksum.

The hardware dropped all 18 injected input reports during each of Full Refresh, switch to grayscale and switch to mono. Cold Resume kept the seventh spine item at offset 3819. Only the initiating tap and the deliberate tap after the burst took effect. All three light sliders made zero display updates while dragging and one after release. On transitions from 55 to 32 and 63 to 20 the lamp stayed at level 12 for 1605 ms and 1601 ms respectively, then returned to the new selection.

After a deliberate grayscale allocation failure, the reader kept the previous mode and completed four successive mode changes. In the extended offline run, six panel power-ups reported a latched VCOM fault. Each time the firmware confirmed all panel rails were healthy before drawing. The eleven tested books retained their second-page positions. The bench also verified publisher-font recovery, a 600-second inactivity timeout, and cold and warm updates of the owner's Library at brightness 0, 55 and 63.

Private qualification passed 17 catalog checks and ten Wi-Fi reconnects. The reader reopened its downloaded EPUB at the saved passage after a reset. On the first configured interface, the browser paired once, added a separate test EPUB and retrieved its saved receipt twice. The preceding integrated attempt had timed out during the browser exchange after five successful panel recoveries. Both verdicts are included in the device results.

## What changed and why

| Symptom and recorded evidence | Firmware change | Regression evidence |
| --- | --- | --- |
| All three 1948Z Resume attempts reached Book. A queued tap returned to Library about 0.5 seconds later. | “Changes are in progress, please wait” covers slow actions. Contacts begun while busy and their releases are consumed. The next fresh tap works once. | Independent ELAN bursts during Full Refresh, display-mode change and cold Resume of a 67-item book at spine 6, offset 3819. |
| A composed page can fail to reach the panel. | Resume verifies the edition and source position. Only a completed waveform advances recency or position. Back preserves the journal. Retry uses the saved passage. Explicit start-over retains bookmarks. | GTK suppresses three page updates on each of two paths, dedicated Resume and automatic wake. It verifies Back, Retry, failed page turns and journal contents. |
| Four brightness drags generated 14 moves. Repainting took about 0.5 seconds in mono and 1.45 seconds in grayscale. | Drawer, Display and in-book Light preview the lamp during movement. A changed release saves and repaints once. Jitter and late releases are filtered. | Host and device probes measure update counts, lamp levels, saved settings and fresh input. |
| Fourteen of 17 power-on resets followed full-refresh entry by about 50 ms. The real Library coped at steady level 32 and reset at 40. Instantaneous supply voltage remains unmeasured. | Stable levels 0–32 stay steady. For selected levels 33–63 and a rapid change from high to low, the firmware verifies lamp enable and DAC, settles at a level of at most 12 for 1.6 seconds before panel power-up, then ramps back to the selection. Off stays off. These levels qualify this board and supply. | Owner-mode probes check cold and warm waveforms, power-good, lamp DAC, saved settings, reading context and 60 seconds of dispatcher stability. |

Touch and waiting live in `src/controllers/original_touch.cpp` and `src/helpers/reader_busy.cpp`. Resume lives in `src/controllers/book_controller.cpp` and `src/viewers/book_viewer.cpp`. Light sequencing lives in `components/inkplate_screen/src/panel_frontlight.hpp`. The outer workspace contains `reports/ui-v1-implementation/hands-on-trace.jsonl` and `reports/ui-v1-repair/repair-report.md`.

The first real Library tests used the owner's then-saved level 55. A later read found the card flag set to 1, the card value at 0 and the RTC at 0. The cause of the intervening preference change is unknown. The owner-panel test now qualifies the actual saved setting, the originally reported level 55 and maximum 63. It compares the saved preference across the run and restores the current selection.

Two subsequent landscape tests reproduced a panel power-up failure. The recorded tap selected grayscale, but the mono wait notice and the following gray waveform both timed out at 266 ms. The panel driver now allows time for the negative boost to discharge. After a failed power-up it checks shutdown and both fault registers before permitting one recovery attempt. Display keeps its current framebuffer if PSRAM growth fails and saves the new rendering mode only after its full waveform succeeds. The eleven-edition stress test later caught a latched VCOM fault with all panel rails off. Reading the status cleared the alarm and the following frame succeeded. Recovery now allows the fault time to reassert with the rails down, then requires power-good 0xfa and clear shutdown flags with the rails on. A thermal flag, recurring fault or incomplete startup rejects the frame and preserves the saved passage. [TPS65186, pages 17 and 21](https://www.ti.com/lit/ds/symlink/tps65186.pdf#page=17)

The governing contract is the owner’s `RibbitReader_UI_Specification.md`, SHA-256 `d4ed5f018109642ab547a9474ed06b9fa726e1e9f4b3b2898d8137c9a1192217`, in `RibbitReader_UI_Design_Pack_v1.0.zip`, SHA-256 `a31615ef94e0ce58928c8aaea41876dbde3240cad29d0d6f21681c9449baee96`. The outer workspace also keeps the approved plan and screen-by-screen gap analysis in `reports/ui-v1-planning/`.

## Git milestones

These firmware commits form a direct parent chain on `ribbitreader/catalog`.

| Milestone | Commit |
| --- | --- |
| Installed v1.0 source baseline | `32f24f866360fa2020f2d3a860c1a19d404de6e9` |
| Production interaction, panel and reading-position repair | `8fea344b8299030580e113b877450331c766be2b` |
| Reproducible host and device regression coverage | `6441f61c064abd1538046e0cff9e27383faf6a68` |
| Bound original-board startup and recover the ELAN after a loaded restart | `c8727fc` |
| Check the two-finger gesture leaves brightness alone outside the slider | `e202ce3` |
| Verify the physical lamp and protect a fast change from 55→32 or 63→20 | `6d95794` |
| Keep aggregate TCP, TLS and GET evidence when a private fixture fails | `8412fc3` |
| Verify the first frame, card journal and NVS cache independently before a test turns a page | `d3155e7` |
| Compare owner settings across an entire run and test saved, review and maximum levels | `15b9de7` |
| Track the repair handoff and the reference hashes for 25 host frames | `054a0c5` |
| Run offline qualification on its own and preserve the private network verdict | `6defcd6` |
| Retain the numeric input and waveform history preceding a fixture failure | `446f2f9` |
| Protect panel power-up, framebuffer growth and rendering-mode persistence | `67e7dbb` |
| Exercise allocation refusal and four consecutive physical mode changes | `8917da9` |
| Recheck standby fault status and live panel rails after a latched VCOM fault | `a4ef806` |
| Freeze the firmware handoff and its evidence trail | `a36db25` |
| Test 18 regulator scenarios, including 16 that must reject the frame | `ac318b3` |
| Verify a usable private route before pairing and use the durable receipt to resolve a lost reply | `54ef603`, `b262a45` |
| Record the independent extended offline result | `6c30fcb` |

## Repeat the GTK checks

Run from `firmware/EPub-InkPlate` with the existing compiler, GTK 3, FreeType, OpenSSL and `broadwayd`. Both builds passed 294 checks across 12 isolated processes and produced 25 byte-identical PNGs. The earlier 292-check suite reproduced the same manifest on a third run. ASan checks memory accesses with leak detection disabled for GTK globals.

```bash
frame_dir=$(mktemp -d)
manifest=$(realpath docs/qualification/2026-12-03-reader-feedback/host-frames.sha256)
python3 -m unittest test.test_flash_and_test test.test_reader_trace
python3 tools/test_original_panel_power.py
python3 tools/test_library_host.py --screenshots "$frame_dir/normal"
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 python3 tools/test_library_host.py --asan --screenshots "$frame_dir/asan"
(cd "$frame_dir/normal" && sha256sum --check "$manifest")
(cd "$frame_dir/asan" && sha256sum --check "$manifest")
```

## Repeat the hardware qualification

Run from the **outer RibbitReader workspace** with the registered board, inserted microSD and available USB port. Use the archived build from the release record, including its app, ELF, partition table and build descriptors. Supply a local mode-0600 JSON containing the test WLAN’s `ssid` and `password`, plus the workstation’s private IPv4 address. Use the interface with the private address on the reader’s test WLAN. If a second attached interface has an address on that same subnet, add a second `--lan-interface` argument. The browser checks the configured interfaces in the supplied order before pairing.

```bash
: "${RIBBIT_BUILD_DIR:?set the verified candidate build directory}"
: "${RIBBIT_STATION_PROFILE:?set the private test WLAN profile}"
: "${RIBBIT_LAN_ADDRESS:?set the private fixture IPv4 address}"
bench_python=firmware/.phase1/hostenv/bin/python
recovery_dir=$(cat firmware/.phase1/recovery-path)
recovery_hash=$(awk '$2 == "working-reader.bin" {print $1}' "$recovery_dir/SHA256SUMS")
registered_mac=$(awk '/MAC:/ {print $2; exit}' inputs/preflash-6plus-ZTNFj31W/read.log)
run_dir=$(mktemp -d reports/ui-v1-repair/device/run-XXXXXXXX)
"$bench_python" firmware/EPub-InkPlate/tools/flash_and_test.py \
  --test-only --build-dir "$RIBBIT_BUILD_DIR" --expected-mac "$registered_mac" \
  --port /dev/serial/by-id/usb-1a86_USB_Serial-if00-port0 --baud 460800 \
  --backup "$recovery_dir/working-reader.bin" --backup-sha256 "$recovery_hash" \
  --station-profile "$RIBBIT_STATION_PROFILE" --lan-bind "$RIBBIT_LAN_ADDRESS" \
  --lan-interface wlan0 --legacy-inventory "$recovery_dir/card-files.sha256" \
  --extended --reconnects --interaction-checks --publisher-font --idle-sample --idle-timers --live \
  --reports "$run_dir" --review-log "$run_dir/hands-on-trace.jsonl"
```

`--test-only` verifies installed bytes. For an authorised app-only flash, omit that flag. The runner checks board identity, partition map and backup before writing the factory app at `0x10000`. The suite includes ten real minutes of idle time. It uses synthetic books and a temporary HTTPS catalog. The owner probe exports numeric results and keeps owner pages, identifiers and credentials private. Native Tailscale remains a feasibility gate. Kavita stays private.

For an independent offline qualification, use the same verified device, backup, build, report and review-log arguments. Select `--offline-only --extended --interaction-checks --publisher-font --idle-sample --idle-timers` and omit the station, LAN and reconnect arguments. This run exercises the physical reading, panel and timer paths and records private networking as `NOT RUN`. The private test uses a separate temporary catalog and can be repeated with `--network-only --reconnects` on the same installed image.

## Final on-glass check

Resume a familiar book and recognise the saved sentence. Tap during the wait notice, lift, then tap the centre once after it clears. The controls should open once. Drag, hold and release brightness in the drawer, Display and reader Light. Check the lamp and page after release. Go Back and Resume again. Record any lost passage, edge-touch miss, distracting flash, ghosting or illegibility.
