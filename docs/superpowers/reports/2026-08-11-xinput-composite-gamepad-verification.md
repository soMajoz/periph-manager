# Permanent XInput Composite Verification

Date: 2026-08-11 21:47:39 +03:00

Base revision: `069530ad08cd56734db98dbeb49cf18484c60e2a` plus the Task 13 test/report diff

Host: Windows, native MSVC 19.44 for portable tests, ESP-IDF 5.5.5, Pico SDK, Android Gradle

## Automated release gate

| Gate | Result | Evidence |
|---|---:|---|
| Portable common clean build | PASS | 94 build steps, warnings are errors |
| Portable common tests | PASS | 26/26; `xinput_integration` includes 3,600,000 1 ms ticks |
| Rust all targets | PASS | 349 passed, 0 failed, 26 ignored hardware-only invocations |
| Desktop release build | PASS | optimized release binary produced |
| RP2040 clean build | PASS | 106 build steps, UF2 produced |
| ESP32-S3 fullclean build | PASS | ESP-IDF 5.5.5, 1041 build steps, app partition 32% free |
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
| `firmware/esp32s3_controller/build/esp32s3_controller.bin` | 716,288 | `a4a7f8f5b863f0aab18bc6effa068cd3e86d7be1d8e3f3ab547bff29ae0be34f` |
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

Not run in this automated gate. Task 14 must append measured PASS/FAIL rows for
COM11/RP BOOTSEL flashing, Windows descriptor stability, every physical bind,
desktop USB/direct control, Android BLE control, restoration/failure cases,
Apex jitter, XInput OUT, and the physical one-hour soak. No final release claim
is made until those rows pass.
