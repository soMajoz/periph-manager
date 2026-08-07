# Composite Input and Game Context Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task with review checkpoints. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add isolated keyboard and joystick HID interfaces, make ESP32-S3 authoritative for Mouse/Joystick mode and the selected `RUST`/`APEX` game, and expose the game selector and input-mode setting in the desktop application without breaking the hidden PM1 channel.

**Architecture:** Keep RP2040 MI_00 mouse and MI_01 PM1 unchanged, append MI_02 keyboard and MI_03 gamepad with independent queues, and route reports from ESP32 through the existing UART/PM1 path. Add game-scoped controller state and transactional A/B PMFW/archive storage on ESP32, then consume it through the desktop event session; the UI only renders confirmed controller state.

**Tech Stack:** Rust 2021 + egui desktop client, C11 TinyUSB RP2040 firmware, C++ ESP-IDF ESP32-S3 firmware, LittleFS/NVS, existing PM1 text/event protocol, Cargo tests, CMake, and `idf.py`.

## Global Constraints

- Preserve VID/PID, product string, generated serial format and `4B` suffix.
- Preserve MI_00 mouse report, MI_01 usage `0xFF00/0x0002`, report IDs, 20-byte transport, and interrupt IN/OUT endpoints.
- ESP32-S3 is the only authority for `active_game`, `input_mode`, active profile, and runtime state.
- First-release game list is exactly `RUST` and `APEX`; Apex is a dropdown context, not a second navigation tab.
- Keyboard enumerates but emits only all-zero reports in this release.
- Live state and console records remain in memory; no desktop files are introduced.
- Do not copy the host-side random worker from `C:\Users\gagar\Downloads\67\6767` into firmware.
- Every code task starts with a failing test and ends with a focused verification command.

---

### Task 1: Lock the cross-layer contracts with failing tests

**Files:**
- Create: `tests/test_composite_input_contract.rs`
- Create: `src/game_context.rs`
- Modify: `src/lib.rs`
- Test: `tests/test_composite_input_contract.rs`

**Interfaces:**
- Produce `GameId::{Rust,Apex}`, `InputMode::{Mouse,Joystick}`, `GameContextSnapshot`, and parsers/formatters used by the transport and UI.
- Produce source-contract assertions for RP2040 interface order, unchanged PM1 markers, and ESP32 command/event tokens.

- [ ] **Step 1: Write failing domain and source-contract tests**

```rust
#[test]
fn game_and_input_tokens_are_canonical() {
    assert_eq!(GameId::parse("RUST"), Some(GameId::Rust));
    assert_eq!(GameId::parse("APEX"), Some(GameId::Apex));
    assert_eq!(InputMode::parse("JOYSTICK"), Some(InputMode::Joystick));
    assert_eq!(InputMode::Mouse.as_wire(), "MOUSE");
}

#[test]
fn rp2040_keeps_pm1_before_new_interfaces() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.h").unwrap();
    assert!(source.contains("ITF_NUM_MOUSE = 0"));
    assert!(source.contains("ITF_NUM_VENDOR = 1"));
    assert!(source.contains("ITF_NUM_KEYBOARD = 2"));
    assert!(source.contains("ITF_NUM_GAMEPAD = 3"));
    assert!(source.contains("EPNUM_VENDOR_OUT 0x02"));
    assert!(source.contains("EPNUM_VENDOR_IN 0x82"));
}

#[test]
fn controller_commands_are_explicit() {
    assert_eq!(format!("SET ACTIVE_GAME {}", GameId::Apex.as_wire()), "SET ACTIVE_GAME APEX");
    assert_eq!(format!("SET INPUT_MODE {}", InputMode::Joystick.as_wire()), "SET INPUT_MODE JOYSTICK");
}
```

- [ ] **Step 2: Run the focused tests and verify the expected RED state**

Run: `cargo test --test test_composite_input_contract -- --nocapture`

Expected: FAIL because the game context types and new descriptor markers do not yet exist.

- [ ] **Step 3: Implement the minimal Rust domain types**

Implement in `src/game_context.rs`:

```rust
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum GameId { Rust, Apex }

impl GameId {
    pub fn as_wire(self) -> &'static str { /* RUST or APEX */ }
    pub fn parse(value: &str) -> Option<Self> { /* case-insensitive */ }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum InputMode { Mouse, Joystick }

impl InputMode {
    pub fn as_wire(self) -> &'static str { /* MOUSE or JOYSTICK */ }
    pub fn parse(value: &str) -> Option<Self> { /* case-insensitive */ }
}
```

Export the module from `src/lib.rs` and keep parsing strict: unknown games or modes return `None`.

- [ ] **Step 4: Run the focused tests and verify GREEN**

Run: `cargo test --test test_composite_input_contract -- --nocapture`

Expected: the domain assertions pass, while the full contract test remains RED until Task 2 adds the four-interface header markers.

- [ ] **Step 5: Commit the contract layer**

```powershell
git add src/game_context.rs src/lib.rs tests/test_composite_input_contract.rs
git commit -m "test: lock composite input and game context contracts"
```

### Task 2: Add MI_02 keyboard and MI_03 gamepad descriptors without touching PM1

**Files:**
- Modify: `firmware/rp2040_mouse_bridge/src/usb_descriptors.h`
- Modify: `firmware/rp2040_mouse_bridge/src/usb_descriptors.c`
- Modify: `firmware/rp2040_mouse_bridge/src/main.c`
- Modify: `firmware/rp2040_mouse_bridge/src/aux_interfaces.c`
- Test: `tests/test_composite_input_contract.rs`

**Interfaces:**
- Produce `ITF_NUM_KEYBOARD`, `ITF_NUM_GAMEPAD`, `EPNUM_KEYBOARD`, `EPNUM_GAMEPAD`, and report send helpers.
- Preserve `tud_hid_descriptor_report_cb(ITF_NUM_VENDOR)` and the existing vendor report descriptor unchanged.

- [ ] **Step 1: Extend the failing contract tests for descriptor and endpoint invariants**

```rust
#[test]
fn new_interfaces_have_unique_interrupt_in_endpoints() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.h").unwrap();
    for endpoint in ["EPNUM_MOUSE 0x81", "EPNUM_VENDOR_IN 0x82", "EPNUM_KEYBOARD 0x83", "EPNUM_GAMEPAD 0x84"] {
        assert!(source.contains(endpoint), "missing {endpoint}");
    }
}
```

- [ ] **Step 2: Run the test and verify RED**

Run: `cargo test --test test_composite_input_contract new_interfaces_have_unique_interrupt_in_endpoints -- --nocapture`

Expected: FAIL because keyboard/gamepad constants are absent.

- [ ] **Step 3: Implement the four-interface descriptor**

Keep MI_00 and MI_01 bytes and endpoint addresses unchanged. Add standard TinyUSB keyboard and generic gamepad report descriptors, append their `TUD_HID_DESCRIPTOR` records, update `ITF_NUM_TOTAL` to 4, and use `0x83`/`0x84` IN endpoints. Do not reuse `0x82` or `0x02`.

Add bounded report queues in `main.c`/`aux_interfaces.c`:

```c
bool bridge_queue_keyboard_report(const uint8_t report[8]);
bool bridge_queue_gamepad_report(const uint8_t *report, uint16_t length);
void bridge_drain_optional_hid_reports(void);
```

The callbacks copy reports into queues and return immediately. Empty keyboard reports are emitted only during enumeration/idle initialization; no key event is synthesized.

- [ ] **Step 4: Build the RP2040 firmware and verify the descriptor**

Run:

```powershell
cmake --build firmware/rp2040_mouse_bridge/build
```

Expected: exit 0 with `-std=c11 -Wall -Wextra -Werror`. Confirm the generated UF2 exists at `firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2`.

- [ ] **Step 5: Run contract and hygiene tests**

Run: `cargo test --test test_composite_input_contract -- --nocapture`

Expected: PASS, including unchanged MI_01 markers and unique endpoints.

- [ ] **Step 6: Commit the RP2040 interface addition**

```powershell
git add firmware/rp2040_mouse_bridge/src/usb_descriptors.h firmware/rp2040_mouse_bridge/src/usb_descriptors.c firmware/rp2040_mouse_bridge/src/main.c firmware/rp2040_mouse_bridge/src/aux_interfaces.c tests/test_composite_input_contract.rs
git commit -m "feat(firmware): add isolated keyboard and gamepad HID interfaces"
```

### Task 3: Add ESP32 game/mode state and event protocol

**Files:**
- Modify: `firmware/esp32s3_controller/main/state_protocol.hpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Modify: `firmware/esp32s3_controller/main/main.cpp`
- Test: `tests/test_controller_event_frames.rs`

**Interfaces:**
- Produce `state_protocol_set_active_game(GameId)`, `state_protocol_set_input_mode(InputMode)`, and event fields `game=`/`input=`.
- Consume existing runtime/profile selection functions and the existing event journal.

- [ ] **Step 1: Add failing parser tests for authoritative event frames**

```rust
#[test]
fn runtime_event_carries_game_and_input_mode() {
    let event = ControllerEvent::parse("PM1 EVENT boot=7 seq=9 type=runtime mode=change game=apex input=joystick enabled=1 streaming=0 active_b64=U0FS crouch=0 k_crouch=0 k_ads=0").unwrap();
    assert_eq!(event.game, Some(GameId::Apex));
    assert_eq!(event.input_mode, Some(InputMode::Joystick));
}
```

- [ ] **Step 2: Run the parser test and verify RED**

Run: `cargo test --test test_controller_event_frames -- --nocapture`

Expected: FAIL because event fields and parser support are absent.

- [ ] **Step 3: Implement ESP32 state keys and command handling**

Add validated wire values `rust`/`apex` and `mouse`/`joystick` to the controller state. Handle only the exact commands `SET ACTIVE_GAME RUST|APEX` and `SET INPUT_MODE MOUSE|JOYSTICK`; reject other values with `PM1 ERROR ARGUMENT` and an `error` event. Store requested changes in the existing serialized command path so profile writes and game changes cannot race.

Extend the coalesced runtime event line with `game=` and `input=` and emit one event after the state is committed. Existing clients may ignore the added fields; new clients must require them for a successful game/mode transition.

- [ ] **Step 4: Implement keyboard/gamepad routing in the ESP32-to-RP2040 path**

In `main.cpp`, keep physical mouse decoding unchanged. Translate movement to MI_00 when `input_mode == mouse`; translate the same bounded movement into signed gamepad axes when `input_mode == joystick`. Keep button state in the gamepad report, and leave keyboard reports zeroed. Queue reports through the RP2040 transport instead of writing from the HID callback.

- [ ] **Step 5: Build ESP32 and run event-frame tests**

Run:

```powershell
$env:IDF_PYTHON_ENV_PATH='C:\Users\gagar\.espressif\python_env\idf5.3_py3.10_env'
$env:Path='C:\Users\gagar\.espressif\tools\ninja\1.11.1;'+$env:Path
& 'C:\Espressif\esp-idf-v5.3\tools\idf.py' build
cargo test --test test_controller_event_frames -- --nocapture
```

Expected: both commands exit 0; event tests prove game/mode fields survive parsing.

- [ ] **Step 6: Commit the ESP32 protocol/routing layer**

```powershell
git add firmware/esp32s3_controller/main/state_protocol.hpp firmware/esp32s3_controller/main/state_protocol.cpp firmware/esp32s3_controller/main/main.cpp tests/test_controller_event_frames.rs
git commit -m "feat(protocol): add authoritative game and input mode events"
```

### Task 4: Namespace ESP32 archives and PMFW packages by game

**Files:**
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.hpp`
- Test: `tests/test_game_scoped_storage.rs`

**Interfaces:**
- Produce `active_archive(GameId)`, `active_firmware(GameId)`, and upload helpers that select the inactive A/B slot for the selected game.
- Preserve legacy Rust paths through a one-time migration that treats existing files as Rust data only.

- [ ] **Step 1: Write failing storage-contract tests**

```rust
#[test]
fn game_paths_are_independent_and_transactional() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp").unwrap();
    assert!(source.contains("profile-fw-rust-a.pmfw"));
    assert!(source.contains("profile-fw-apex-a.pmfw"));
    assert!(source.contains("fw_active_rust"));
    assert!(source.contains("fw_active_apex"));
}
```

- [ ] **Step 2: Run the test and verify RED**

Run: `cargo test --test test_game_scoped_storage -- --nocapture`

Expected: FAIL because the current implementation has one global A/B firmware pair.

- [ ] **Step 3: Implement namespaced path and metadata helpers**

Replace global firmware path selection with helpers taking `GameId`. Use four PMFW paths and four archive paths from the specification. Store active slot, length, CRC, and version under `fw_active_rust`/`fw_active_apex` and equivalent archive keys. On boot, migrate the existing global Rust pair into the Rust namespace without deleting a valid package; initialize Apex as empty.

- [ ] **Step 4: Make upload/read/switch operations game-aware**

Every `U`, firmware chunk, `Z`, `F`, `L`, and `G` operation resolves the selected game before opening a file. Validate length, CRC, PMFW parsing, and available LittleFS space before flipping the selected game's active slot. `SET ACTIVE_GAME` only changes the NVS game key and loads the selected package into runtime memory.

- [ ] **Step 5: Run storage tests and ESP32 build**

Run:

```powershell
cargo test --test test_game_scoped_storage -- --nocapture
& 'C:\Espressif\esp-idf-v5.3\tools\idf.py' build
```

Expected: PASS and a successful firmware build.

- [ ] **Step 6: Commit game-scoped storage**

```powershell
git add firmware/esp32s3_controller/main/state_protocol.cpp firmware/esp32s3_controller/main/state_protocol.hpp tests/test_game_scoped_storage.rs
git commit -m "feat(storage): isolate Rust and Apex controller packages"
```

### Task 5: Make the Rust desktop transport consume game/mode events

**Files:**
- Modify: `src/controller_events.rs`
- Modify: `src/port_bus.rs`
- Modify: `src/device_sync.rs`
- Modify: `src/app_state.rs`
- Test: `tests/test_controller_event_frames.rs`

**Interfaces:**
- Consume `GameId` and `InputMode` from `src/game_context.rs`.
- Produce `BusInterface::set_active_game(GameId)`, `BusInterface::set_input_mode(InputMode)`, and event-driven `DeviceSnapshot` fields.

- [ ] **Step 1: Extend failing event tests for ACK and rejection behavior**

```rust
#[test]
fn game_change_waits_for_controller_ack_and_runtime_event() {
    let ack = "PM1 PARAM_OK active_game APEX";
    let runtime = ControllerEvent::parse("PM1 EVENT boot=2 seq=4 type=runtime mode=change game=apex input=mouse enabled=1 streaming=0 active_b64=TU03 crouch=0 k_crouch=0 k_ads=0").unwrap();
    assert!(ack.contains("APEX"));
    assert_eq!(runtime.game, Some(GameId::Apex));
}
```

- [ ] **Step 2: Run the test and verify RED**

Run: `cargo test --test test_controller_event_frames -- --nocapture`

Expected: FAIL because the event model has no game/mode fields and the bus has no commands.

- [ ] **Step 3: Extend event and snapshot models**

Add optional `game: Option<GameId>` and `input_mode: Option<InputMode>` to `ControllerEvent` and the authoritative device snapshot. Parse them strictly from runtime/metadata events; a malformed value becomes a transport error and triggers resynchronization.

- [ ] **Step 4: Add serialized bus commands and waiters**

Implement:

```rust
pub fn set_active_game(&mut self, game: GameId) -> Result<(), String>;
pub fn set_input_mode(&mut self, mode: InputMode) -> Result<(), String>;
pub fn authoritative_snapshot(&mut self) -> Result<DeviceSnapshot, String>;
```

Each sends one PM1 command, waits for `PARAM_OK`, then waits for the matching event cursor/value. Do not issue periodic `T`; use `T` only after a sequence gap or legacy capability detection. A rejected command leaves the previous snapshot untouched.

- [ ] **Step 5: Coalesce rapid game changes and update runtime sync**

Use the same latest-value queue used for profile writes: while a game transition is in flight, retain only the latest requested game and apply it after the matching event arrives. Remove any local profile/game authority and keep UI state as a mirror of the controller snapshot.

- [ ] **Step 6: Run all Rust tests**

Run: `cargo test --all-targets -- --nocapture`

Expected: all existing tests plus the new event/command tests pass with no regular polling assertions failing.

- [ ] **Step 7: Commit desktop transport state**

```powershell
git add src/controller_events.rs src/port_bus.rs src/device_sync.rs src/app_state.rs tests/test_controller_event_frames.rs
git commit -m "feat(desktop): synchronize game and input mode from PM1 events"
```

### Task 6: Add the single-game-dropdown UI and Settings input selector

**Files:**
- Modify: `src/main.rs`
- Modify: `src/app_state.rs`
- Modify: `src/device_sync.rs`
- Test: `tests/test_game_context_ui.rs`

**Interfaces:**
- Consume `DeviceSnapshot.game` and `DeviceSnapshot.input_mode` from Task 5.
- Produce a single Rust control page whose game selector supports only `RUST` and `APEX`, plus a general Settings page with Mouse/Joystick.

- [ ] **Step 1: Write failing UI-state tests**

```rust
#[test]
fn game_menu_contains_only_the_two_supported_games() {
    assert_eq!(supported_games(), &[GameId::Rust, GameId::Apex]);
}

#[test]
fn control_page_label_is_rust_and_apex_is_not_a_navigation_page() {
    let labels = navigation_labels();
    assert!(labels.contains(&"RUST"));
    assert!(!labels.contains(&"APEX"));
}
```

- [ ] **Step 2: Run the tests and verify RED**

Run: `cargo test --test test_game_context_ui -- --nocapture`

Expected: FAIL because navigation and game selector still use the old Control-only model.

- [ ] **Step 3: Rename navigation and add the game dropdown**

Rename the visible `CONTROL` label to `RUST`; do not create an Apex enum/page. Add a compact arrow dropdown in the Rust page header with `RUST` and `APEX`. On selection call `set_active_game`, show a pending state, and replace the displayed profile/modules only after the controller event confirms the requested game.

- [ ] **Step 4: Add Settings input-mode controls**

Add a general `SETTINGS` page or settings panel with Mouse/Joystick radio buttons. Button state is derived from `DeviceSnapshot.input_mode`; clicking sends `set_input_mode` and does not mutate the displayed value optimistically. Show a disabled keyboard status row marked `ENUMERATED / IDLE`.

- [ ] **Step 5: Render game-scoped profiles and diagnostics**

Pass the selected game snapshot into profile library, active modules, firmware controls, and console logs. Add in-memory log records for `ACTIVE_GAME`, `INPUT_MODE`, ACK, rejection, and resync. Keep the existing scroll behavior and avoid writing files.

- [ ] **Step 6: Run UI and full Rust tests**

Run:

```powershell
cargo test --test test_game_context_ui -- --nocapture
cargo test --all-targets -- --nocapture
```

Expected: PASS with no existing profile/module regressions.

- [ ] **Step 7: Commit the desktop UI**

```powershell
git add src/main.rs src/app_state.rs src/device_sync.rs tests/test_game_context_ui.rs
git commit -m "feat(ui): add game context dropdown and input mode settings"
```

### Task 7: End-to-end firmware and hidden-channel verification

**Files:**
- Modify: `tests/test_g502_stress.rs`
- Modify: `tests/test_no_touch_verification.rs`
- Create: `tests/test_composite_e2e.rs`
- Generate: `firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2`
- Generate: `firmware/esp32s3_controller/build/*`

**Interfaces:**
- Consume the RP2040 and ESP32 artifacts from Tasks 2–4 and the desktop commands from Tasks 5–6.
- Produce repeatable no-touch, enumeration, game switch, and input-mode verification evidence.

- [ ] **Step 1: Add no-touch and switching integration cases**

```rust
#[test]
#[ignore = "requires connected hidden bridge"]
fn hidden_channel_switches_game_and_mode_without_opening_mouse_write_handles() {
    let mut bus = BusInterface::create_instance();
    bus.attach("RP2040_HID").unwrap();
    bus.set_active_game(GameId::Apex).unwrap();
    bus.set_input_mode(InputMode::Joystick).unwrap();
    let snapshot = bus.authoritative_snapshot().unwrap();
    assert_eq!(snapshot.game, Some(GameId::Apex));
    assert_eq!(snapshot.input_mode, Some(InputMode::Joystick));
    bus.detach();
}
```

- [ ] **Step 2: Build both firmware images**

Run:

```powershell
cmake --build firmware/rp2040_mouse_bridge/build
$env:IDF_PYTHON_ENV_PATH='C:\Users\gagar\.espressif\python_env\idf5.3_py3.10_env'
& 'C:\Espressif\esp-idf-v5.3\tools\idf.py' build
```

Expected: both exit 0; RP2040 UF2 and ESP32 app image are newer than the source changes.

- [ ] **Step 3: Run host verification**

Run: `cargo test --all-targets -- --nocapture`

Expected: all non-ignored tests pass. The ignored hardware case is run only when the hidden bridge is connected.

- [ ] **Step 4: Run the connected hidden-channel test**

Run: `cargo test hidden_channel_switches_game_and_mode_without_opening_mouse_write_handles -- --ignored --nocapture`

Expected: the controller reports `APEX`/`JOYSTICK`, reconnect returns the same authoritative snapshot, and the no-touch assertion remains green.

- [ ] **Step 5: Perform manual Windows enumeration**

Confirm the device exposes MI_00 mouse, MI_01 PM1 vendor, MI_02 keyboard, and MI_03 gamepad; confirm the desktop scanner selects only MI_01 and that the serial still ends in `4B`.

- [ ] **Step 6: Commit the verification suite and artifacts metadata**

```powershell
git add tests/test_g502_stress.rs tests/test_no_touch_verification.rs tests/test_composite_e2e.rs
git commit -m "test(integration): verify composite interfaces and game context switching"
```

### Task 8: Final release verification

**Files:**
- Review: `docs/superpowers/specs/2026-08-07-composite-input-game-context-design.md`
- Review: `docs/superpowers/plans/2026-08-07-composite-input-game-context-plan.md`
- Review: all files changed by Tasks 1–7

- [ ] **Step 1: Run formatting and static checks**

Run:

```powershell
cargo fmt --all -- --check
git diff --check
```

Expected: both exit 0.

- [ ] **Step 2: Run the complete test/build matrix**

Run:

```powershell
cargo test --all-targets -- --nocapture
cmake --build firmware/rp2040_mouse_bridge/build
$env:IDF_PYTHON_ENV_PATH='C:\Users\gagar\.espressif\python_env\idf5.3_py3.10_env'
& 'C:\Espressif\esp-idf-v5.3\tools\idf.py' build
```

Expected: all host tests pass, the RP2040 C11 build is warning-free, and ESP32 links successfully.

- [ ] **Step 3: Confirm release handoff**

Record the exact paths of the RP2040 UF2, ESP32 binaries, and desktop release executable in the final response. Do not flash either device until the user explicitly requests it after reviewing the artifacts.
