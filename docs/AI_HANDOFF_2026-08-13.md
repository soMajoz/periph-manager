# Project handoff — Peripheral Manager

Updated: 2026-08-13 (Europe/Moscow)  
Workspace: `E:\PycharmProjects\periph_manager`  
Branch: `master`  
Firmware/code baseline before this handoff document:
`479faf21da1e7da1c49d1e2bc6d4fd5a1ffd36c2`

## Start here

This is an existing two-chip USB peripheral bridge plus desktop and Android
control applications. Do not redesign it from scratch. Inspect the current
code and tests before changing behavior.

At handoff time all tracked files are clean. The repository contains an
untracked `.superpowers/` directory that belongs to previous/local work. Do
not add, remove, clean, or modify it unless the user explicitly asks.

The user previously requested working directly on `master` and committing
completed changes there. Confirm this expectation again if branch policy
matters to the receiving environment.

## Product goal and invariants

The physical mouse and keyboard connect to a USB hub hosted by the ESP32-S3.
The ESP32-S3 owns all authoritative configuration and runtime state. Desktop
and Android are remote controllers: after connection they read the chip state,
send mutations, and wait for controller confirmation. Neither client is an
authority.

Hard invariants:

- Physical HID processing has the highest scheduling priority.
- Ordinary mouse and keyboard use must not freeze during settings changes,
  BLE traffic, console output, storage, or profile switching.
- Hot parameters apply in RAM immediately after validation; persistence is
  coalesced in the background.
- Full archive/profile import and complete restore are the only intentionally
  exclusive operations.
- Do not use Windows keyboard hooks, Raw Input, interception drivers, Android
  accessibility capture, or other host-side input capture. Physical binds are
  learned by the ESP32-S3 from the attached devices.
- The live physical path must not perform flash writes, sleeps, blocking USB
  operations, unbounded allocation, or wait on the control application.
- Disconnect/reset/stale-link paths must release all buttons and keys.
- Wire commands and fields use the project's neutral/opaque correspondence
  table. Do not introduce semantic game/action names into the wire protocol.
- Do not leave obsolete implementations or dead compatibility paths after a
  migration is complete.

## Hardware

### Boards

- ESP32-S3: YD-ESP32-S3 board, CH343 direct serial bridge. Flash port is
  normally `COM11`, USB identity `VID_1A86&PID_55D3`.
- RP2040: small RP2040 board presenting the downstream composite USB device
  to Windows.
- The ESP32-S3 MAC seen by esptool is `68:ee:8f:50:01:98`.

### Fixed inter-chip wiring

Control link, 1 Mbps:

```text
ESP GPIO17 TX -> RP GP0 RX
ESP GPIO18 RX <- RP GP1 TX
```

Dedicated physical-HID/gamepad link, 1 Mbps with flow control:

```text
ESP GPIO16 TX  -> RP GP5 RX
ESP GPIO15 RX  <- RP GP4 TX
ESP GPIO14 RTS -> RP GP6 CTS
ESP GPIO13 CTS <- RP GP7 RTS
ESP GND        <-> RP GND
```

Do not silently move these pins. Both UART links are intentional and have
different responsibilities.

### Hub and physical peripherals

Current permanent target devices on the ESP host hub:

- mouse: Corsair Sabre Pro, `VID_1B1C:PID_1B79`;
- keyboard: Bloody Naraka Bladepoint Edition, `VID_09DA:PID_79C6`.

The Bloody keyboard is composite and historically exposed keyboard, mouse,
and auxiliary HID interfaces. Corsair also exposes a keyboard-like auxiliary
interface for extra buttons. The host therefore supports multiple keyboard
sources and merges their state.

Spare devices connected directly to the PC while testing are a Sven keyboard
and Logitech G502 Hero. Do not confuse the real G502 with the RP2040: the
RP2040's mouse USB identity/descriptors intentionally mimic a G502 Hero.

The original cheap hub was replaced with a newer working hub. The user has
already seen mouse and keyboard input through the bridge. Historical hub and
power details are documented in `docs/usb-hub-hardware-test.md`; revalidate
the actual electrical topology before advising any VBUS rewiring. There has
been a prior failed RP2040/power cable and Windows over-current warning.

ESP startup recovery currently waits 4 seconds for expected HID targets, then
turns the root port off for 3 seconds and retries up to three times. Relevant
constants are in `firmware/esp32s3_controller/main/main.cpp` near
`USB_STARTUP_ENUMERATION_TIMEOUT_MS` and
`USB_STARTUP_ROOT_PORT_OFF_MS`. This longer OFF time was empirically necessary
for the Bloody/hub combination.

## Firmware topology

### ESP32-S3

Project: `firmware/esp32s3_controller`

Important files:

- `main/main.cpp`: USB-host lifecycle, HID callbacks, high-priority routing,
  startup recovery, scheduling, status.
- `main/state_protocol.cpp/.hpp`: controller-owned PM1 state, commands,
  events, archive/profile transactions and route ownership.
- `main/gamepad_runtime.cpp/.hpp`: physical keyboard/mouse mapping into the
  canonical Xbox state and composition with generated layers.
- `main/apex_runtime.cpp/.hpp`: deadline-driven Apex actions and the current
  generated output experiment.
- `main/profile_runtime.cpp/.hpp`: Rust/profile runtime.
- `main/gamepad_store.cpp/.hpp`: controller-owned mapping persistence.
- `main/ble_transport.cpp/.hpp`: encrypted/bonded BLE PM1 transport.
- `components/espressif__usb_host_hid`: locally pinned HID host component.

Pinned build stack:

- ESP-IDF 5.5.5;
- `espressif/usb_host_hid` 1.2.0;
- `espressif/usb` 1.5.0;
- one-level external hub support enabled in `sdkconfig.defaults`.

The HID host has independent mouse and keyboard device/source handling. It
must ignore unsupported/vendor-only interfaces without aborting hotplug.
Hotplug paths must not use fatal `ESP_ERROR_CHECK` behavior.

### RP2040

Project: `firmware/rp2040_mouse_bridge`

Important files:

- `src/main.c`: bridge loop and UART consumption;
- `src/usb_descriptors.c`: permanent composite USB identity;
- `src/aux_interfaces.c`: hidden PM1 and keyboard functions;
- `src/xinput_descriptors.c`, `src/xinput_device.c`: Xbox 360-compatible
  XInput function;
- `src/xinput_output.c`: newest-complete-state mailbox and stale neutral;
- `src/mouse_protocol.c`: G502-compatible mouse framing.

The RP2040 permanently enumerates the mouse, hidden PM1, boot keyboard, and
XInput functions. Switching Mouse/Joystick or Rust/Apex must not detach USB or
change descriptors. RP owns no settings or mappings; it validates complete
frames, exposes the latest state, and forces neutral on stale transport.

Do not change G502 descriptor identity casually. The identity is deliberate,
and the latest gamepad changes do not require an RP2040 rebuild or flash.

### Shared native code and tests

Project: `firmware/common`

This contains shared protocol/state/mapping code and 28 native test targets.
Use the existing Visual Studio CMake build directory
`firmware/common/build-jitter-verify` on this workstation. A Ninja/MSVC build
directory once lost the standard include paths and then `ctest` ran stale
binaries; always require a successful rebuild before trusting test output.

Known-good commands:

```powershell
cmake --build firmware/common/build-jitter-verify --config Debug
ctest --test-dir firmware/common/build-jitter-verify -C Debug --output-on-failure
```

At handoff, the complete native suite passed `28/28`.

## Inter-chip and USB behavior

- A5/B5 carry physical mouse/keyboard state on the dedicated link.
- D5 carries a fixed-size, versioned complete canonical gamepad state with
  sequence/integrity validation.
- RP uses a newest-complete-state mailbox rather than an unbounded queue.
- Release/safety-neutral edges must never be lost.
- Physical input is above PM1 settings/events/console in scheduling priority.
- XInput endpoint is serviced at USB frame cadence; the RP publishes neutral
  if the inter-chip gamepad stream is stale.

The approved permanent XInput design and verification are in:

- `docs/superpowers/specs/2026-08-11-xinput-composite-gamepad-design.md`
- `docs/superpowers/reports/2026-08-11-xinput-composite-gamepad-verification.md`

## Desktop application

Rust/egui project at repository root (`Cargo.toml`, package version 2.1.0).

Key areas:

- `src/main.rs`: primary dashboard and navigation;
- `src/port_bus.rs`: direct COM/hidden-channel bus and confirmed operations;
- `src/device_sync.rs`: coalesced parameter/profile synchronization;
- `src/controller_events.rs`: event parsing and sequence handling;
- `src/gamepad_binder.rs`, `src/gamepad_geometry.rs`: full-screen Xbox mapping
  modal and canonical geometry;
- `src/apex_state.rs`: Apex UI/runtime state;
- `src/console_log.rs`: bounded session console;
- `src/device_state.rs`: controller archive schema;
- `src/bot_service.rs`: Telegram functionality. The user explicitly said not
  to delete Telegram code.

Desktop reliability was previously repaired so game/context changes wait for
authoritative controller confirmation rather than visually oscillating or
continuing after `did not answer`. Do not reintroduce polling races or
optimistic UI state.

Build/test:

```powershell
cargo test
cargo build --release
```

Some existing unused/dead-code warnings are present. Do not confuse warnings
with a failed build, but also do not add new dead paths.

## Android application

Project: `android`, package `com.periphmanager.android`, min SDK 23, target 35.

Important files:

- `MainActivity.kt`: transport selection and top-level actions;
- `state/DeviceRepository.kt`: chip-owned session model and confirmed writes;
- `transport/Pm1Client.kt`, `Pm1Duplex.kt`: shared PM1 client/duplex;
- `transport/UsbCh343Transport.kt`: USB serial CH343 path, 115200 8-N-1;
- `transport/BlePm1Transport.kt` and `AndroidBleGattSession.kt`: BLE path;
- `ui/DashboardView.kt`: custom-drawn adaptive UI including Apex, settings,
  console, profiles and gamepad binder;
- `ui/GamepadBinderView.kt` and shared assets: Xbox mapping modal.

BLE is implemented and paired/connected successfully during hardware work.
The user accepted a small perceptible BLE latency for now. The phone stores
only transport preference and bonded controller identity; device settings
remain controller-owned. Only the bonded owner is accepted outside an
explicit pairing window. The pairing window is opened by the board's BOOT
interaction as implemented in current firmware.

Build/install:

```powershell
cd android
.\gradlew.bat :app:testDebugUnitTest :app:assembleDebug
adb install -r app\build\outputs\apk\debug\app-debug.apk
```

ADB-over-Wi-Fi was configured during development but should not be assumed
alive after a phone/network reboot. Use the currently attached authorized ADB
device to re-enable it if needed.

## Current gamepad behavior

Working or substantially improved before handoff:

- permanent XInput composite enumeration;
- full controller buttons and sticks;
- mouse-to-right-stick camera translation;
- held W no longer expires after roughly half a second;
- horizontal/vertical inversion corrected during prior iterations;
- Tab inventory layer with independent mouse-button-to-gamepad mapping;
- multiple physical sources may bind to one gamepad target;
- Android and desktop mapping modal;
- physical input remains present while generated layers are composed;
- a full-stack test covers
  `Shift+W+Ctrl+Space -> W+A -> W+D` through ESP D5 and RP XInput.

Latest commit `479faf2` changed digital left-stick composition to preserve full
independent W+A/W+D axes instead of circularly reducing both to about 70.7%.
The native end-to-end test passes, but the user had not yet reported a new
in-game result after this exact commit at handoff time.

## Current rejected jitter experiment

`479faf2` also contains an eight-direction, paired micro-rosette in
`apex_runtime.cpp`:

- amplitude 3072 on cardinal axes;
- diagonal component 2172;
- 2 ms dwell per phase;
- every direction is followed by its exact inverse;
- the generated mathematical position returns to zero every 4 ms.

The user tested it and reported that it does not meaningfully reduce recoil
and sometimes does not visually hold center. Treat it as a rejected
experiment, not a successful implementation.

The user supplied:

- YouTube `https://www.youtube.com/watch?v=5x_bk5JU9Eo`;
- an UnknownCheats thread;
- Steam config URI `steam://controllerconfig/1172470/3359520974`;
- downloaded file `C:\Users\gagar\Downloads\controllerconfig.vdf`, SHA-256
  `9C91A07F659ED9ADDC00797F1EECF10B0FFEA54BD958E24D72BB6B3B271A0EDC`.

Static inspection of that VDF established that its `jitter` preset is not a
pure right-stick algorithm. While keeping XInput RT it schedules repeated
Steam `MOUSE_POSITION` commands at `(40,-40)`, `(-40,-40)`, `(-40,40)`,
`(40,40)` and `(0,40)` with different repeat rates. Its mode-shift movement
also emits keyboard W/A/S/D rather than pure analog XInput. Therefore its
effect cannot be reproduced by copying a right-stick radius/frequency.

Safety/product-policy boundary: EA's official 2026 anti-cheat update states
that third-party hardware which automates actions, modifies recoil, alters
input behavior, or simulates unintended control schemes for advantage is
cheating. Do not implement or optimize automatic recoil suppression or an
anti-cheat bypass. Safe continuation includes faithful physical mouse-to-stick
translation, latency/linearity fixes, ordinary mapping, diagonals, inventory
controls, diagnostics that do not inject generated aim movement, and removal
or disabling of the rejected generated jitter path.

Official reference:
`https://www.ea.com/en/games/apex-legends/apex-legends/news/breach-anti-cheat-update`

## Current firmware on hardware

ESP32-S3 was built from and flashed with commit `479faf2` through `COM11`.
Esptool identified the ESP32-S3, wrote all four flash regions, verified their
hashes, and performed hard reset. The built image identifies itself as
`479faf2`.

Known-good ESP build/flash commands:

```powershell
& 'C:\Espressif\esp-idf-v5.5.5-clean\export.ps1'
cd E:\PycharmProjects\periph_manager\firmware\esp32s3_controller
idf.py build
idf.py -p COM11 flash
```

Do not open COM11 merely to observe logs without understanding CH343 DTR/RTS:
opening the port can reset the board. Verify the actual port via
`[System.IO.Ports.SerialPort]::GetPortNames()` because CIM did not always list
COM11 even when .NET and esptool could use it.

The RP2040 did not need reflashing for commit `479faf2`; its currently deployed
permanent XInput composite firmware predates only the ESP runtime changes.
If an RP change is made, build with the configured Pico SDK and copy
`firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2` while the board is
in BOOTSEL. Do not alter the device identity as a troubleshooting guess.

## Verification expectations

For firmware work, minimum gates are:

1. Add an executable regression test that fails on the observed defect.
2. Rebuild the exact test binary; do not accept stale ctest output.
3. Run all 28 native tests.
4. Run relevant Rust contract/integration tests.
5. Build the ESP-IDF target with the pinned 5.5.5 environment.
6. Flash only when the correct board/port is confirmed.
7. Verify esptool hashes and reset result.
8. Ask the user for the smallest meaningful in-game/manual test; do not claim
   hardware/game success from source-order tests alone.

For USB/hotplug work additionally test both devices already attached at boot,
both connection orders, individual port switches, hub unplug/replug, held
key/button disconnect, 100 cycles where practical, and a sustained 1000 Hz
mouse run while changing hot settings. No stuck state, resets, transfer errors,
or physical-input drops are acceptable.

## Immediate recommended continuation

1. Confirm whether `479faf2` fixed the user's airborne W+A/W+D behavior in the
   real game. If not, capture the exact XInput reports during the sequence and
   compare ordinary diagonal walking versus airborne transition; do not infer
   another normalization bug without evidence.
2. Decide with the user whether to remove/disable the rejected generated
   gamepad jitter UI/runtime path. Do not silently leave a known-bad feature
   advertised as working.
3. Continue tuning only the faithful physical mouse-to-right-stick translator:
   small-motion preservation, latency, monotonic response, frame cadence and
   saturation, with deterministic tests and no generated recoil correction.
4. Preserve desktop/Android parity and controller-confirmed state for every
   new mapping/tuning field.
