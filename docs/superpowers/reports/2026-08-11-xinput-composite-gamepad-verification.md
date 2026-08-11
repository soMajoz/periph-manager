# Permanent XInput Composite Verification

Date: 2026-08-11 21:47:39 +03:00

Base revision: `41f2b81` plus the Task 14 hardware-recovery diff

Host: Windows, native MSVC 19.44 for portable tests, ESP-IDF 5.5.5, Pico SDK, Android Gradle

## Automated release gate

| Gate | Result | Evidence |
|---|---:|---|
| Portable common clean build | PASS | 94 build steps, warnings are errors |
| Portable common tests | PASS | 26/26; `xinput_integration` includes 3,600,000 1 ms ticks |
| Rust all targets | PASS | 349 passed, 0 failed, 26 ignored hardware-only invocations |
| Desktop release build | PASS | optimized release binary produced |
| RP2040 clean build | PASS | 106 build steps, UF2 produced |
| ESP32-S3 fullclean build | PASS | ESP-IDF 5.5.5, production logging disabled at compile time, app partition 40% free |
| Android clean unit tests | PASS | 65 passed, 0 failed, 0 skipped |
| Android lintDebug | PASS | no lint failure |
| Android assembleDebug | PASS | debug APK produced |
| Source hygiene and `git diff --check` | PASS | no active superseded gamepad or local capture implementation |

The executable two-chip simulation links the production
`gamepad_runtime.cpp`, D5 encoder/parser/mailbox, mapping engine,
`xinput_output.c`, and XInput serializer. It covers mapping changes while held,
Mouse/Joystick transitions, individual HID disconnects, ESP and RP reset,
16-bit sequence wrap, bad CRC, reordered bytes, 100 ms stale neutralization,
neutral barriers, failed-send retry, and interleaved A5/B5/PM1 accounting.

The deterministic stress run supplies 1000 Hz mouse changes for 3,600,000
ticks while also exercising keyboard chords, generated jitter, capture load,
mapping mutations, direct/BLE event load, console load, XInput OUT load,
periodic HID disconnects, mode changes, one link gap, and send retries. It
requires mailbox depth at most two, strictly increasing mapping revisions,
exact retry frames, exactly one stale neutral for the injected gap, and a
final all-neutral report.

## Verified artifacts

| Artifact | Bytes | SHA-256 |
|---|---:|---|
| `target/release/periph_manager.exe` | 6,667,776 | `46bfb60393a5a4f0594cede6b3acaa76168b4aa4fbf68922496d8197be7af278` |
| `firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2` | 83,456 | `e1137f53a360ef149cae284093024bdc96892a0d12d3cd55f2a0c009718b0c3e` |
| `firmware/esp32s3_controller/build/esp32s3_controller.bin` | 627,536 | `579949a159f57858e44c0951cb21d16433ecdebad7c21ab4eeb61df0c946c118` |
| `android/app/build/outputs/apk/debug/app-debug.apk` | 1,497,219 | `7d19e50c64429648d8af36bee9628e9d44e4423a0c5e9444f8143b1aeef8d2f4` |

## Hygiene proof

Active implementation scans are clean for:

- `TUD_HID_REPORT_DESC_GAMEPAD`
- `CFG_TUD_HID_EP_BUFSIZE_GAMEPAD`
- `bridge_queue_gamepad_report`
- `joystick_axis_from_delta`
- generic `ITF_NUM_GAMEPAD`
- PadForge code/assets
- desktop `GetAsyncKeyState`, `SetWindowsHookEx`, and
  `RegisterRawInputDevices` capture
- Android gamepad `SharedPreferences` authority

`assets/gamepad` contains exactly one artwork family: 21 licensed Xbox 360
source files under `assets/gamepad/xbox360`; there are no generic or mock
controller assets beside it.

## Hardware acceptance

Hardware acceptance is in progress. The following measurements were taken on
the production ESP32-S3/RP2040 pair with the powered four-port hub, Corsair
Sabre Pro, and Bloody Naraka (`09DA:79C6`) attached.

| Hardware gate | Result | Measured evidence |
|---|---:|---|
| COM11 identity and ESP flash | PASS | CH343 `VID_1A86&PID_55D3`, ESP32-S3 MAC `68:ee:8f:50:01:98`; every flashed segment verified by esptool |
| RP2040 BOOTSEL flash | PASS | source/destination UF2 SHA-256 `e1137f53a360ef149cae284093024bdc96892a0d12d3cd55f2a0c009718b0c3e` |
| Permanent Windows composite | PASS | one production parent serial `1578325AA64B`; MI_00 mouse, MI_01 PM1, MI_02 keyboard, MI_03 Xbox 360 all `OK` |
| ESP application cold boot | PASS | one reset, no panic/assert/stack overflow; `ready=1`, reset reason 1 |
| Powered hub cold enumeration | PASS | pre-PHY line state `D+=1,D-=0`; hub addr 1, no recovery retry, no enumeration failure |
| Physical HID selection | PASS | Bloody addr 2 boot+NKRO keyboard sources; its auxiliary mouse ignored; Sabre Pro `1B1C:1B79` addr 3 interface 0 selected with five buttons |
| ESP-to-RP dedicated HID link | PASS | `hid_tx_ready=1`, `hid_link_ready=1`; no queue drops or transfer errors |
| Hidden PM1 diagnostics | PASS | complete 1000+ byte `USBH STATUS` reassembled through RP2040 HID Feature channel after the cold boot |
| Physical mouse movement path | PASS | 539 Sabre Pro reports after the final cold boot, queue high-water 1, zero drops/transfer errors |
| Physical keyboard/lock LEDs | PASS | 70 Bloody reports (28 boot + 42 NKRO) and 10/10 LED updates, zero drops/transfer errors |
| Exhaustive bindings, XInput OUT, Apex jitter, desktop direct/USB, Android BLE | PENDING | not claimed by this recovery run |
| One-hour 1000 Hz physical soak | PENDING | not run; no final release claim yet |

Two independent startup defects were reproduced and fixed during this gate.
First, runtime log-level mutation created ESP-IDF's dynamic tag mutex before
storage restore and the controller rebooted in `state_protocol_init`; logging
is now disabled at compile time. Second, the pre-PHY D+/D- diagnostic called
`gpio_reset_pin()`, which enables pull-ups on both output-capable pins. That
left an invalid line state before the DWC PHY could observe the already-powered
hub. The probe now releases both pads with input/output and pulls disabled.
The main task stack was also raised from 3584 to 8192 bytes because the measured
controller-owned LittleFS hot-parameter restore overflowed the old stack.
