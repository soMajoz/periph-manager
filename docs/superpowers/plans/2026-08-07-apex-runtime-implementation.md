# Apex runtime isolation and event-driven HID Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans (recommended) to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax.

**Goal:** Separate Apex from the Rust PMFW UI and runtime, port the reference input actions to an autonomous ESP32 state machine, and remove profile/persistence freezes from the desktop path.

**Architecture:** The desktop sends only edge events and confirmed parameter updates. ESP32-S3 owns the selected context, Apex action state machines, Rust runtime state, and persistence scheduling. RP2040 keeps the existing MI_00/MI_01 contracts and adds a bounded keyboard output queue for synthesized action reports. Rust and Apex state are separate in memory and in game-scoped controller archives.

**Tech Stack:** Rust 2021 + egui, existing PM1 event transport, ESP-IDF C++, TinyUSB/C11 RP2040 firmware, LittleFS/NVS, Cargo integration tests, CMake, and `idf.py`.

## Global Constraints

- ESP32-S3 remains the only authority for active context, runtime action state, and `RUNNING/PAUSED`.
- The new PM1 path uses numeric context/field IDs; it does not serialize `RUST`, `APEX`, `macro`, or `recoil` strings. Legacy commands remain accepted for compatibility but are not emitted by the new desktop path.
- Preserve VID/PID, serial generation including the fixed `4B` suffix, MI_00 mouse reports, MI_01 usage/report sizes, and the existing hidden-channel selector.
- Do not copy host-side random loops or Windows cursor inspection from `C:\Users\gagar\Downloads\67\6767` into firmware.
- Apex must not load `ProfileEngine`, Rust weapon modules, Rust sensitivity fields, or Rust Kinematic Tremor.
- Kinematic Tremor changes are Rust-only and opt-in; the Rust baseline remains the ordinary smooth PMFW trajectory.
- Hot parameter writes never trigger a full archive write. Full archives are reserved for structural changes and use transactional inactive A/B slots.
- Physical mouse input, PM1 replies, and event delivery must not wait on flash I/O or archive serialization.
- Live state and logs remain in memory on the desktop; no new local persistence is introduced.
- Optional RP2040 keyboard/gamepad reports may be dropped under pressure, but PM1 data and physical mouse reports may not be corrupted or starved.

---

### Task 1: Lock neutral context, Apex settings, and archive contracts

**Files:**
- Create: `src/apex_state.rs`
- Modify: `src/game_context.rs`, `src/app_state.rs`, `src/device_state.rs`, `src/lib.rs`
- Create: `tests/test_apex_state_contract.rs`
- Modify: `tests/test_game_context_ui.rs`

**Interfaces:**
- `GameId` remains the UI enum, but add `ProtocolContext::{Primary, Secondary}` with `wire_id() -> u8` and `parse_wire_id(&str) -> Option<Self>`.
- Add `ApexSettings`, `ApexResolution`, and `ApexUiMode` with serde defaults and `sanitize()`.
- Add `DeviceArchiveV2`/`GameArchivePayload` helpers that decode v1 archives as Rust and reject a mismatched context payload before restore.

- [ ] **Step 1: Write failing tests for neutral IDs and independent defaults**

```rust
#[test]
fn protocol_context_is_numeric_and_not_game_named() {
    assert_eq!(ProtocolContext::Secondary.wire_id(), 1);
    assert_eq!(ProtocolContext::parse_wire_id("1"), Some(ProtocolContext::Secondary));
    assert!(ProtocolContext::parse_wire_id("APEX").is_none());
}

#[test]
fn apex_defaults_do_not_construct_a_rust_profile_or_tremor() {
    let settings = ApexSettings::default();
    assert_eq!(settings.resolution, ApexResolution::R1920x1080);
    assert!(!settings.jitter_enabled);
    assert_eq!(settings.x1_bind, "Mouse 4");
    assert_eq!(settings.x2_bind, "Mouse 5");
}

#[test]
fn legacy_archive_is_migrated_to_primary_context_only() {
    let legacy = serde_json::json!({"format_version":1,"created_at_utc":"2026-08-07T00:00:00Z","control_state":{},"macro_vault":{"index_pvault":null,"pack_files":[]}});
    let archive = DeviceArchiveV2::decode(&serde_json::to_vec(&legacy).unwrap()).unwrap();
    assert_eq!(archive.context, ProtocolContext::Primary);
    assert!(archive.apex_settings.is_none());
}
```

- [ ] **Step 2: Run the focused tests and verify RED**

Run: `cargo test --test test_apex_state_contract -- --nocapture`

Expected: FAIL because the neutral context, Apex settings, and archive-v2 types do not exist.

- [ ] **Step 3: Implement the isolated state model**

Create `ApexSettings` with these exact fields:

```rust
pub struct ApexSettings {
    pub resolution: ApexResolution,
    pub e_action_enabled: bool,
    pub sequence_enabled: bool,
    pub jitter_enabled: bool,
    pub armor_enabled: bool,
    pub superglide_enabled: bool,
    pub quick_rope_enabled: bool,
    pub mantle_ui: ApexUiMode,
    pub x1_bind: String,
    pub x2_bind: String,
    pub caps_bind: String,
    pub scroll_bind: String,
    pub shift_bind: String,
    pub e_bind: String,
    pub space_bind: String,
    pub w_bind: String,
    pub wheel_up_bind: String,
    pub armor_idle_ms: u32,
}
```

Use defaults from the reference (`Mouse 4`, `Mouse 5`, `Caps Lock`, `Scroll Lock`, `Left Shift`, `E`, `Space`, `W`, `Wheel Up`), clamp `armor_idle_ms` to `1..=1000`, and reject unsupported resolution/UI values. Keep this struct independent of `ControlSettings` and `WeaponSettings`.

Add `DeviceArchiveV2` with `context: ProtocolContext`, optional `control_state` for primary context, optional `apex_settings` for secondary context, and the existing vault/preset payloads. `decode()` must accept v1 as primary, require exactly one matching payload for v2, and never silently copy primary state into secondary state.

- [ ] **Step 4: Run the focused tests and verify GREEN**

Run: `cargo test --test test_apex_state_contract -- --nocapture`

Expected: PASS, including v1 migration and independent default values.

- [ ] **Step 5: Commit the data contract**

```powershell
git add src/apex_state.rs src/game_context.rs src/app_state.rs src/device_state.rs src/lib.rs tests/test_apex_state_contract.rs tests/test_game_context_ui.rs
git commit -m "feat: add isolated Apex state and neutral context contract"
```

### Task 2: Implement neutral PM1 context and event frames

**Files:**
- Modify: `src/controller_events.rs`, `src/port_bus.rs`, `src/game_context.rs`
- Modify: `firmware/esp32s3_controller/main/state_protocol.hpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Create: `tests/test_neutral_context_frames.rs`

**Interfaces:**
- `BusInterface::set_active_context(ProtocolContext) -> Result<(), String>` emits `SET CTX <id>`.
- `BusInterface::set_context_parameter(field_id: u16, value: &str) -> Result<(), String>` emits `S c<ctx>.f<field> <value>`.
- `ControllerEvent` gains `context: Option<ProtocolContext>` and neutral numeric parameter IDs while retaining legacy parsing for old frames.
- Define `ApexRuntimeEvent { cursor, context, phase, jitter, armor_armed, keys_released }` and expose it as `ControllerEvent::ApexRuntime`.
- Add `ControllerEvent::context(&self) -> Option<ProtocolContext>`,
  `format_context_command(ProtocolContext) -> String`, and
  `parse_parameter_key(&str) -> Result<(ProtocolContext, u16), String>`.

- [ ] **Step 1: Write failing parser and formatter tests**

```rust
#[test]
fn neutral_context_frames_round_trip_without_game_names() {
    assert_eq!(format_context_command(ProtocolContext::Secondary), "SET CTX 1");
    let event = parse_event_line("PM1 EVENT boot=8 seq=4 type=runtime mode=change ctx=1 enabled=1 streaming=0 active_b64=U0FS crouch=0 k_crouch=0 k_ads=0").unwrap();
    assert_eq!(event.context(), Some(ProtocolContext::Secondary));
}

#[test]
fn neutral_parameter_frames_reject_named_game_keys() {
    assert!(parse_parameter_key("c1.f07").is_ok());
    assert!(parse_parameter_key("apex_jitter").is_err());
}
```

- [ ] **Step 2: Run the tests and verify RED**

Run: `cargo test --test test_neutral_context_frames -- --nocapture`

Expected: FAIL because current events use `game=RUST/APEX` and the bus has no numeric context commands.

- [ ] **Step 3: Implement the neutral wire schema**

Extend runtime, metadata, and parameter event formatting/parsing with `ctx=<0|1>` and numeric `c<ctx>.f<field>` keys. Keep `SET ACTIVE_GAME` and named legacy parameter parsing behind compatibility functions only. Update ESP32 `apply_context_value()` to accept `CTX 0|1`, map it internally to the existing game-scoped storage, and emit only `ctx=` in new events. Reject unknown context/field IDs before touching NVS or runtime state.

- [ ] **Step 4: Run focused protocol tests**

Run: `cargo test --test test_neutral_context_frames controller_events -- --nocapture`

Expected: PASS, including old event fixtures and new neutral frames.

- [ ] **Step 5: Commit the protocol layer**

```powershell
git add src/controller_events.rs src/port_bus.rs src/game_context.rs firmware/esp32s3_controller/main/state_protocol.hpp firmware/esp32s3_controller/main/state_protocol.cpp tests/test_neutral_context_frames.rs
git commit -m "feat(protocol): add numeric context and field identifiers"
```

### Task 3: Separate game-scoped persistence and remove profile-switch blocking

**Files:**
- Modify: `src/device_state.rs`, `src/device_sync.rs`, `src/port_bus.rs`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Create: `tests/test_persistence_nonblocking.rs`

**Interfaces:**
- `DeviceSyncController::queue_hot_parameter(context, field_id, value)` coalesces by key.
- `DeviceSyncController::mark_archive_changed(context)` schedules one structural upload.
- `BusInterface::save_game_archive(context, bytes)` and `load_game_archive(context)` use the existing inactive A/B slot.
- `DeviceSyncController::pending_hot_parameter_count() -> usize` and
  `pending_archive_context() -> Option<ProtocolContext>` expose in-memory queue
  state for diagnostics and tests.

- [ ] **Step 1: Add failing non-blocking and coalescing tests**

```rust
#[test]
fn profile_clicks_do_not_schedule_full_archives() {
    let mut sync = DeviceSyncController::new();
    sync.queue_hot_parameter(ProtocolContext::Primary, 7, "THOMPSON");
    sync.queue_hot_parameter(ProtocolContext::Primary, 7, "AK47");
    assert_eq!(sync.pending_hot_parameter_count(), 1);
    assert!(!sync.archive_needs_upload());
}

#[test]
fn newer_revision_supersedes_an_inflight_archive() {
    let mut sync = DeviceSyncController::new();
    sync.mark_archive_changed(ProtocolContext::Secondary);
    sync.mark_archive_changed(ProtocolContext::Secondary);
    assert_eq!(sync.pending_archive_context(), Some(ProtocolContext::Secondary));
}
```

- [ ] **Step 2: Run and verify RED**

Run: `cargo test --test test_persistence_nonblocking -- --nocapture`

Expected: FAIL because current profile selection and hot updates share the archive synchronization path.

- [ ] **Step 3: Implement revisioned hot/archive workers**

Split `DeviceSyncController` revisions into `hot_revision` and `archive_revision`. Profile selection sends one neutral hot field and waits for `PARAM_OK`/runtime event; it never serializes `DeviceArchive`. Structural changes debounce for 300 ms and upload only the latest archive. If an archive worker is active, a newer revision cancels/supersedes it rather than serializing intermediate states.

On ESP32, keep flash commits in the persistence task. `set_hot_param()` updates the in-memory cache and schedules a deferred commit; the mouse task only observes atomics/snapshots. Archive upload continues to inactive A/B paths and flips NVS metadata only after CRC/schema validation.

- [ ] **Step 4: Verify the focused sync suite**

Run: `cargo test --test test_persistence_nonblocking device_sync -- --nocapture`

Expected: PASS, including profile coalescing, archive identity checks, and stale snapshot rejection.

- [ ] **Step 5: Commit persistence changes**

```powershell
git add src/device_state.rs src/device_sync.rs src/port_bus.rs firmware/esp32s3_controller/main/state_protocol.cpp tests/test_persistence_nonblocking.rs
git commit -m "fix(sync): coalesce hot updates without blocking physical input"
```

### Task 4: Build the autonomous Apex action state machine

**Files:**
- Create: `firmware/esp32s3_controller/main/apex_runtime.hpp`
- Create: `firmware/esp32s3_controller/main/apex_runtime.cpp`
- Modify: `firmware/esp32s3_controller/main/CMakeLists.txt`, `firmware/esp32s3_controller/main/main.cpp`, `firmware/esp32s3_controller/main/state_protocol.cpp`
- Create: `tests/test_apex_runtime_contract.rs`
- Create: `firmware/esp32s3_controller/test/apex_runtime_vectors.json`

**Interfaces:**
- `ApexRuntimeSnapshot` is a fixed-size POD with `phase`, `jitter_active`,
  `armor_armed`, `lmb`, `rmb`, `shift`, `e`, `space`, `w`, and
  `keys_released` fields.
- `apex_runtime_reset()`
- `apex_runtime_apply_parameter(uint16_t field_id, const char *value)`
- `apex_runtime_on_mouse_report(uint8_t buttons, int32_t dx, int32_t dy, int8_t wheel)`
- `apex_runtime_on_keyboard_binding(uint16_t bind_id, bool pressed)`
- `apex_runtime_take_mouse_delta(int16_t *x, int16_t *y)`
- `apex_runtime_take_keyboard_report(uint8_t report[8])`
- `apex_runtime_take_runtime_change(ApexRuntimeSnapshot *snapshot)`

- [ ] **Step 1: Write failing vector/source-contract tests**

```rust
#[test]
fn apex_runtime_has_no_random_or_rust_profile_dependency() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp").unwrap_or_default();
    assert!(!source.contains("esp_random"));
    assert!(!source.contains("rand("));
    assert!(!source.contains("profile_runtime_"));
}

#[test]
fn apex_actions_are_edge_driven() {
    let vectors = std::fs::read_to_string("firmware/esp32s3_controller/test/apex_runtime_vectors.json").unwrap();
    assert!(vectors.contains("caps_press_once"));
    assert!(vectors.contains("release_all"));
    assert!(vectors.contains("armor_requires_idle"));
}
```

- [ ] **Step 2: Run and verify RED**

Run: `cargo test --test test_apex_runtime_contract -- --nocapture`

Expected: FAIL because the Apex runtime files and vectors do not exist.

- [ ] **Step 3: Implement bounded state machines**

Store only fixed-size state: current binds, edge bits, trigger phase, next due timestamp, deterministic phase counters, inactivity timer, and pending output reports. Implement the reference mappings exactly: X1 repeated E action; X2 Space/LShift/W sequence; wheel-up SG; Shift+E quick rope; CapsLock toggle; ScrollLock armor arm; armor on E release with resolution/inactivity gates. Every release path emits zeroed keyboard state and clears the phase. No dynamic allocation, `vTaskDelay`, flash write, or transport call may occur in an input callback.

Use a bounded deterministic cadence table instead of random delays. Jitter is a separate bounded movement overlay and must not call Rust Kinematic Tremor. Reject unsupported resolution/UI values through `apex_runtime_apply_parameter()` without mutating the previous value.

- [ ] **Step 4: Add host-vector coverage and build the component**

Run: `idf.py build` from `firmware/esp32s3_controller`.

Expected: PASS with the new component compiled and no warnings promoted to errors. Review the vector file against the exact press/release timeline before proceeding.

- [ ] **Step 5: Commit the Apex runtime**

```powershell
git add firmware/esp32s3_controller/main/apex_runtime.hpp firmware/esp32s3_controller/main/apex_runtime.cpp firmware/esp32s3_controller/main/CMakeLists.txt firmware/esp32s3_controller/main/main.cpp firmware/esp32s3_controller/main/state_protocol.cpp firmware/esp32s3_controller/test/apex_runtime_vectors.json tests/test_apex_runtime_contract.rs
git commit -m "feat(firmware): add autonomous Apex action runtime"
```

### Task 5: Add RP2040 keyboard output without touching MI_00/MI_01

**Files:**
- Modify: `firmware/rp2040_mouse_bridge/src/main.c`, `firmware/rp2040_mouse_bridge/src/aux_interfaces.c`, `firmware/rp2040_mouse_bridge/src/aux_interfaces.h`
- Modify: `firmware/esp32s3_controller/main/main.cpp`
- Modify: `tests/test_composite_input_contract.rs`
- Create: `tests/test_keyboard_packet_contract.rs`

**Interfaces:**
- `bridge_queue_keyboard_report(const uint8_t report[8]) -> bool`
- `bridge_take_keyboard_report(uint8_t report[8]) -> bool`
- ESP32 `send_keyboard_packet(const uint8_t report[8])`

- [ ] **Step 1: Write failing packet/queue tests**

```rust
#[test]
fn keyboard_packet_has_a_distinct_start_and_crc_path() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c").unwrap();
    assert!(source.contains("KEYBOARD_PACKET_START"));
    assert!(source.contains("bridge_queue_keyboard_report"));
    assert!(source.contains("ring_flush(&mi01_rx_ring)"));
}

#[test]
fn optional_keyboard_output_cannot_precede_pm1_response() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    assert!(source.contains("rp_responses"));
    assert!(source.contains("keyboard_reports"));
}
```

- [ ] **Step 2: Run and verify RED**

Run: `cargo test --test test_keyboard_packet_contract -- --nocapture`

Expected: FAIL because no keyboard UART packet family exists.

- [ ] **Step 3: Implement the isolated packet and queue**

Add a fixed-size keyboard packet with start byte, length, sequence, eight-byte boot report, and CRC. Parse it independently from the 13-byte mouse packet and `0x5A` PM1 link. Queue it through `aux_interfaces.c`; on reset/unmount flush it and send all-zero once. Keep MI_00/MI_01 descriptor bytes, endpoints, and ring buffers unchanged.

In ESP32 response scheduling, optional keyboard output is emitted only after command/event queues have an available slot. A queue-full condition increments an in-memory diagnostic counter and never blocks the mouse task.

- [ ] **Step 4: Build and run interface regressions**

Run:

```powershell
cmake --build firmware/rp2040_mouse_bridge/build
cargo test --test test_composite_input_contract -- --nocapture
cargo test --test test_keyboard_packet_contract -- --nocapture
```

Expected: PASS; MI_01 contract and hidden-channel tests remain unchanged.

- [ ] **Step 5: Commit the RP2040 path**

```powershell
git add firmware/rp2040_mouse_bridge/src/main.c firmware/rp2040_mouse_bridge/src/aux_interfaces.c firmware/rp2040_mouse_bridge/src/aux_interfaces.h firmware/esp32s3_controller/main/main.cpp tests/test_composite_input_contract.rs tests/test_keyboard_packet_contract.rs
git commit -m "feat(firmware): add isolated keyboard output packet queue"
```

### Task 6: Route edge events and authoritative runtime snapshots

**Files:**
- Modify: `src/device_sync.rs`, `src/port_bus.rs`, `src/main.rs`, `src/controller_events.rs`
- Modify: `firmware/esp32s3_controller/main/main.cpp`, `firmware/esp32s3_controller/main/state_protocol.cpp`
- Create: `tests/test_edge_event_routing.rs`

**Interfaces:**
- `EdgeState::transition(bind_id, pressed) -> Option<bool>`
- `DeviceSyncController::send_key_edge(bind_id, pressed)`
- `ControllerEvent::ApexRuntime(ApexRuntimeEvent)`

- [ ] **Step 1: Add failing edge/authority tests**

```rust
#[test]
fn repeated_key_reports_are_collapsed_to_edges() {
    let mut state = EdgeState::default();
    assert_eq!(state.transition(7, true), Some(true));
    assert_eq!(state.transition(7, true), None);
    assert_eq!(state.transition(7, false), Some(false));
}

#[test]
fn pause_state_is_applied_only_from_controller_runtime_event() {
    let mut dashboard = dashboard_without_local_runtime_authority();
    dashboard.apply_event(runtime_event(false));
    assert!(!dashboard.controller_runtime_enabled());
    assert!(!dashboard.local_toggle_was_called());
}
```

- [ ] **Step 2: Run and verify RED**

Run: `cargo test --test test_edge_event_routing -- --nocapture`

Expected: FAIL because the current keyboard path can repeat held-key commands and the UI has no Apex runtime event type.

- [ ] **Step 3: Implement edge routing and runtime events**

Deduplicate host keyboard input by bind ID before sending `K`. Extend the event parser with neutral context and Apex runtime fields: action phase, toggle bits, button/key edges, and release-all state. ESP32 emits a runtime event after every authoritative pause/profile/action transition; the host never synthesizes a second local state.

Route physical mouse reports through both Rust and Apex runtime only according to the confirmed context. When switching context, reset the inactive runtime and publish one snapshot after the selected archive/package is loaded.

- [ ] **Step 4: Run focused tests**

Run: `cargo test --test test_edge_event_routing -- --nocapture`

Expected: PASS with no periodic `T` calls in the normal event loop.

- [ ] **Step 5: Commit edge routing**

```powershell
git add src/device_sync.rs src/port_bus.rs src/main.rs src/controller_events.rs firmware/esp32s3_controller/main/main.cpp firmware/esp32s3_controller/main/state_protocol.cpp tests/test_edge_event_routing.rs
git commit -m "fix(events): route keyboard edges and controller-owned runtime state"
```

### Task 7: Replace the Apex UI copy with an isolated page

**Files:**
- Modify: `src/main.rs`, `src/game_context.rs`, `src/apex_state.rs`, `src/app_state.rs`
- Create: `tests/test_apex_ui_isolation.rs`

**Interfaces:**
- `TelebotDashboard::render_apex_page(&mut egui::Ui)`
- `TelebotDashboard::render_apex_actions(&mut egui::Ui)`
- `TelebotDashboard::render_apex_live_state(&mut egui::Ui)`
- `TelebotDashboard::request_apex_parameter(field_id, value)`

- [ ] **Step 1: Write failing UI isolation tests**

```rust
#[test]
fn apex_page_does_not_mount_rust_profile_controls() {
    let source = std::fs::read_to_string("src/main.rs").unwrap();
    let apex_body = source.split("fn render_apex_page").nth(1).unwrap_or("");
    assert!(!apex_body.contains("render_profiles"));
    assert!(!apex_body.contains("render_weapon_modules"));
}

#[test]
fn apex_wire_keys_are_neutral() {
    let source = std::fs::read_to_string("src/main.rs").unwrap();
    assert!(!source.contains("S apex_"));
}
```

- [ ] **Step 2: Run and verify RED**

Run: `cargo test --test test_apex_ui_isolation -- --nocapture`

Expected: FAIL because the current game dropdown still feeds the Rust page and there is no Apex renderer.

- [ ] **Step 3: Implement separate Apex cards**

Keep the existing game dropdown in the first navigation tile. When context is secondary, render only Apex actions, bind pickers, resolution/UI mode, and live controller state. Reuse the existing bind catalog/T9 normalization and common connection/console cards, but do not mount `ProfileEngine`, Rust profile tiles, or Rust module controls. Edits wait for `PARAM_OK` and the matching runtime event; rapid edits coalesce by field ID.

- [ ] **Step 4: Verify UI and host tests**

Run:

```powershell
cargo test --test test_apex_ui_isolation -- --nocapture
cargo test --test test_game_context_ui -- --nocapture
cargo test --all-targets -- --nocapture
```

Expected: PASS; Rust remains unchanged under primary context and Apex never shows Rust PMFW controls.

- [ ] **Step 5: Commit the UI separation**

```powershell
git add src/main.rs src/game_context.rs src/apex_state.rs src/app_state.rs tests/test_apex_ui_isolation.rs
git commit -m "feat(ui): render Apex actions independently from Rust PMFW"
```

### Task 8: Correct Rust-only Kinematic Tremor and persistence timing

**Files:**
- Modify: `src/kinematic.rs`, `src/profile_engine.rs`
- Modify: `firmware/esp32s3_controller/main/profile_runtime.cpp`, `firmware/esp32s3_controller/main/profile_runtime.hpp`
- Modify: `src/main.rs`, `src/device_sync.rs`
- Create: `tests/test_rust_tremor_continuity.rs`

**Interfaces:**
- `TremorMode::{Off, RustBasic, RustAdvanced}` is accepted only by the Rust
  preview/runtime path.
- `kinematic_position(..., tremor: TremorMode) -> (f32, f32)` remains shared by
  desktop preview and ESP32 reference vectors.
- `profile_runtime_prepare_parameter(const char *key, const char *value) -> bool`
  validates an update off the mouse task, and
  `profile_runtime_commit_prepared_snapshot() -> bool` atomically swaps the
  prepared profile/config without flash I/O.

- [ ] **Step 1: Write failing continuity and isolation tests**

```rust
#[test]
fn tremor_off_matches_the_smooth_pmfw_path() {
    let engine = rust_engine();
    let baseline = engine.calculate_pattern("AK47", &ProfileOptions::default()).unwrap();
    let disabled = engine.calculate_pattern("AK47", &ProfileOptions { humanize: HumanizeMode::Off, ..Default::default() }).unwrap();
    assert_eq!(baseline, disabled);
}

#[test]
fn tremor_has_zero_boundary_error_and_no_apex_path() {
    let samples = sample_tremor_segment();
    assert_eq!(samples.first().unwrap().offset, (0.0, 0.0));
    assert_eq!(samples.last().unwrap().offset, (0.0, 0.0));
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp").unwrap();
    assert!(!source.contains("kinematic_position"));
}
```

- [ ] **Step 2: Run and verify RED**

Run: `cargo test --test test_rust_tremor_continuity -- --nocapture`

Expected: FAIL until the bounded velocity/acceleration envelope and Rust-only routing are implemented.

- [ ] **Step 3: Implement smooth Rust-only tremor**

Replace the current fixed-amplitude sine perturbation with a deterministic bounded velocity/acceleration envelope whose offset is zero at segment boundaries. Keep tremor disabled when `HumanizeMode::Off`; do not change Apex runtime or its settings. Mirror the exact formula and phase constants in ESP32 profile runtime and keep the existing telemetry counters.

Move profile preparation and configuration writes out of the mouse task. Build the next Rust profile snapshot off-thread, validate it, then atomically swap the active index/generation. A physical report arriving during the swap must be emitted with the new or old complete snapshot, never a partially updated table.

- [ ] **Step 4: Run Rust and firmware verification**

Run:

```powershell
cargo test --test test_rust_tremor_continuity -- --nocapture
cargo test --lib profile_engine -- --nocapture
idf.py build
```

Expected: PASS; ordinary Rust trajectory remains smooth, Apex is unaffected, and the benchmark remains within the existing ESP32 tick budget.

- [ ] **Step 5: Commit the Rust runtime correction**

```powershell
git add src/kinematic.rs src/profile_engine.rs firmware/esp32s3_controller/main/profile_runtime.cpp firmware/esp32s3_controller/main/profile_runtime.hpp src/main.rs src/device_sync.rs tests/test_rust_tremor_continuity.rs
git commit -m "fix(rust): isolate tremor and make profile swaps non-blocking"
```

### Task 9: End-to-end verification and release artifacts

**Files:**
- Modify: `tests/test_no_touch_verification.rs`, `tests/test_e2e_stress.rs`, `tests/test_composite_input_contract.rs`
- Create: `tests/test_apex_end_to_end.rs`
- Create: `docs/superpowers/reports/2026-08-07-apex-runtime-verification.md`

**Interfaces:**
- Test helpers exercise neutral context selection, Apex edge events, keyboard packet delivery, Rust profile switching, and archive coalescing without physical write handles.

- [ ] **Step 1: Add failing end-to-end assertions**

```rust
#[test]
fn apex_selection_never_emits_rust_named_transport_fields() {
    let trace = run_neutral_apex_selection_trace();
    assert!(trace.iter().any(|line| line == "SET CTX 1"));
    assert!(!trace.iter().any(|line| line.contains("APEX") || line.contains("RUST")));
}

#[test]
fn profile_switch_does_not_pause_physical_input() {
    let result = run_profile_switch_with_mouse_reports(1000);
    assert_eq!(result.mouse_reports_lost, 0);
    assert_eq!(result.applied_profile, "THOMPSON");
}
```

- [ ] **Step 2: Run and verify RED**

Run: `cargo test --test test_apex_end_to_end -- --nocapture`

Expected: FAIL until all previous tasks are wired together.

- [ ] **Step 3: Implement test adapters and no-touch assertions**

Use an in-memory PM1 adapter that records TX/RX and injects controller events. Assert that the adapter never opens a write handle to physical hardware, neutral context frames are used, optional keyboard packets do not starve PM1, and no local state file is created. Keep existing hidden HID No-Touch tests unchanged.

- [ ] **Step 4: Run the full verification matrix**

Run:

```powershell
cargo test --all-targets -- --nocapture
cmake --build firmware/rp2040_mouse_bridge/build
idf.py build
git diff --check
```

Expected: all host tests pass, RP2040 produces `firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2`, ESP32 builds successfully, and the worktree contains no whitespace errors or unintended local persistence files.

- [ ] **Step 5: Commit verification and release notes**

```powershell
git add tests/test_no_touch_verification.rs tests/test_e2e_stress.rs tests/test_composite_input_contract.rs tests/test_apex_end_to_end.rs docs
git commit -m "test: verify isolated Apex runtime and non-blocking synchronization"
```

## Plan self-review

- Every approved design section is covered: context isolation (Task 1), neutral
  wire protocol (Task 2), persistence optimization (Task 3), autonomous Apex
  runtime (Task 4), RP2040 keyboard output (Task 5), authoritative event edges
  (Task 6), UI separation (Task 7), Rust-only tremor (Task 8), and end-to-end
  verification (Task 9).
- No task relies on a game name on the new PM1 wire path. Legacy parsing is
  explicitly retained only for compatibility.
- Each task starts with a focused failing test and ends with a focused command
  plus a commit.
- The plan contains no TODO/TBD placeholders and does not include Telegram
  disguise or anti-analysis work.
