# Delta Device-State Synchronization Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Stop full controller-archive uploads for hot parameter edits while preserving durable ESP32 state and correct reconnect behavior.

**Architecture:** The desktop will classify mutations as hot key/value updates or archive-owned changes. Hot updates are coalesced by key and sent through `S`; structural data continues through the debounced `W/D…/E` archive transaction. On reconnect, the archive is restored first and the controller's `L` parameter map overrides it, preserving hot edits made after the last archive snapshot.

**Tech Stack:** Rust/egui desktop, serde JSON archive, existing PM1 COM/HID transport, ESP32-S3 C++ state protocol, Rust unit/integration tests.

## Global Constraints

- ESP32-S3 remains the only live-state authority.
- Existing `S`, `L`, `W/D/E`, event, COM, and hidden-HID compatibility must remain available.
- No local live-state files are introduced; console and pending queues stay in memory.
- No NVS or LittleFS erase is allowed during migration.
- Hidden HID No-Touch tests must remain green.

---

### Task 1: Add stable archive identity and no-op comparison

**Files:**
- Modify: `src/device_state.rs`
- Test: `src/device_state.rs` unit tests

**Interfaces:**
- Produces `pub fn archive_identity(bytes: &[u8]) -> Result<u32, String>` for sync code.
- Produces `DeviceArchive::from_parts_without_timestamp(...)` only if needed by the identity implementation; the wire archive format remains unchanged.

- [ ] **Step 1: Write failing identity tests**

Add tests that build the same `DeviceArchive` twice with different `created_at_utc` values and assert equal identity, then change a control field and assert a different identity. Also assert malformed bytes return an error.

- [ ] **Step 2: Run the focused tests**

Run: `cargo test device_state::tests::archive_identity -- --nocapture`

Expected: FAIL because `archive_identity` does not exist.

- [ ] **Step 3: Implement canonical identity**

Decode the archive, clone it into a canonical value with `created_at_utc` set to an empty string, serialize it with serde, and return `crc32` of those bytes. Keep `from_parts` timestamped for audit metadata; only identity comparison ignores the timestamp.

- [ ] **Step 4: Run the focused tests**

Run: `cargo test device_state::tests::archive_identity -- --nocapture`

Expected: PASS.

- [ ] **Step 5: Commit the isolated archive change**

```bash
git add src/device_state.rs
git commit -m "feat(sync): add stable archive identity comparison"
```

### Task 2: Add hot-parameter parsing and transport no-op protection

**Files:**
- Modify: `src/port_bus.rs`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Test: `src/port_bus.rs` parser tests and firmware host-independent tests where available

**Interfaces:**
- Produces `BusInterface::load_hot_parameters() -> Result<BTreeMap<String, String>, String>` for reconnect merge.
- Keeps `BusInterface::set_hot_parameter(&str, &str)` unchanged for existing callers.

- [ ] **Step 1: Write failing Rust parser tests**

Cover `PM1 PARAMS n`, `key value` lines, `PM1 PARAMS END`, values containing spaces, duplicate keys (last value wins), and malformed count/end markers.

- [ ] **Step 2: Run parser tests to verify failure**

Run: `cargo test port_bus::tests::parse_hot_parameters -- --nocapture`

Expected: FAIL because the parser/API is absent.

- [ ] **Step 3: Implement `load_hot_parameters`**

Send `L`, read until `PM1 PARAMS END`, reject unexpected PM1 errors, and parse each line at the first whitespace boundary into a `BTreeMap`. Preserve spaces in the value.

- [ ] **Step 4: Add firmware same-value suppression**

In `set_hot_param`, read the existing mapped NVS string before writing. If it equals the requested value, emit `PM1 PARAM_OK key` without `nvs_set_str`, `nvs_commit`, runtime apply, or parameter/runtime event. This prevents repeated identical writes and duplicate event traffic.

- [ ] **Step 5: Run focused tests and formatting**

Run: `cargo test port_bus::tests::parse_hot_parameters -- --nocapture` and `cargo fmt --all -- --check`.

Expected: PASS and no formatting changes required.

- [ ] **Step 6: Commit transport/parser changes**

```bash
git add src/port_bus.rs firmware/esp32s3_controller/main/state_protocol.cpp
git commit -m "feat(sync): read hot parameters and suppress duplicate writes"
```

### Task 3: Replace one dirty revision with hot queue plus archive revision

**Files:**
- Modify: `src/device_sync.rs`
- Test: `src/device_sync.rs` unit tests

**Interfaces:**
- Adds `pub struct HotParameterChange { pub key: String, pub value: String }`.
- Adds `DeviceSyncController::queue_hot_parameter(key, value, connected)`.
- Adds `DeviceSyncController::mark_archive_changed(connected)`.
- Adds `DeviceSyncController::flush_hot_parameters(bus, connected)`.
- Retains `mark_changed` as a compatibility wrapper that calls `mark_archive_changed` until all UI call sites are migrated.

- [ ] **Step 1: Write failing queue tests**

Test that repeated values for one key coalesce to the last value, different keys remain ordered, an unchanged value is ignored, archive dirtiness is independent of hot dirtiness, and a profile-selection sequence leaves only the final `active_weapon` value.

- [ ] **Step 2: Run queue tests to verify failure**

Run: `cargo test device_sync::tests::hot_parameter_queue -- --nocapture`

Expected: FAIL because the queue and methods are absent.

- [ ] **Step 3: Implement queue state**

Add an insertion-ordered `BTreeMap`/`IndexMap`-equivalent using the standard library (`Vec` plus key lookup is acceptable for the small parameter set), a `pending_hot` collection, and a separate archive revision/pending export deadline. Do not add a dependency solely for ordering.

- [ ] **Step 4: Implement serialized hot writer**

When no archive worker/profile worker owns the bus, drain a snapshot of the hot queue in one worker. Send each `S key value`, stop on the first error, and reinsert unsent entries at the front. Completion requires `PARAM_OK`; the existing event reader handles the authoritative parameter/runtime event.

- [ ] **Step 5: Preserve rapid profile semantics**

Route `request_profile_activation` through the same `active_weapon` hot queue. Keep its existing last-selection cancellation behavior, but do not mark archive dirty for selection alone.

- [ ] **Step 6: Run queue tests**

Run: `cargo test device_sync::tests::hot_parameter_queue -- --nocapture`.

Expected: PASS.

- [ ] **Step 7: Commit sync-controller changes**

```bash
git add src/device_sync.rs
git commit -m "feat(sync): coalesce hot parameter updates separately from archives"
```

### Task 4: Merge controller hot state during reconnect and avoid redundant full upload

**Files:**
- Modify: `src/device_sync.rs`
- Modify: `src/device_state.rs` only if a small conversion helper is required
- Test: `src/device_sync.rs` unit/integration tests

**Interfaces:**
- Uses `BusInterface::load_hot_parameters` and `archive_identity`.
- Keeps `DeviceSyncResult::Restored` and `Uploaded` externally compatible.

- [ ] **Step 1: Write failing reconnect tests**

Add a pure merge test where archive sensitivity is `1.0`, hot map sensitivity is `1.5`, and the restored state becomes `1.5`; verify missing hot keys retain archive values. Add a test that equal canonical archive identity skips `W/D/E` scheduling.

- [ ] **Step 2: Run focused tests to verify failure**

Run: `cargo test device_sync::tests::reconnect_merges_hot_parameters -- --nocapture`

Expected: FAIL because merge and identity gating are absent.

- [ ] **Step 3: Implement hot-map merge**

After `DeviceArchive::restore_to_runtime`, load `L`, apply only recognized keys to the restored `SavedControlState`, sanitize once, and use the merged state for UI restore. Do not write archive values back over the controller hot map.

- [ ] **Step 4: Gate archive export by identity**

Before starting `W`, serialize the current archive, compute `archive_identity`, and compare it with the active controller CRC from the latest capabilities when valid. If equal, mark the archive revision complete locally and skip the transfer. If capabilities are unavailable or legacy, retain the existing upload path.

- [ ] **Step 5: Test reconnect and full suite**

Run: `cargo test device_sync::tests::reconnect_merges_hot_parameters -- --nocapture` and `cargo test --all-targets -- --nocapture`.

Expected: PASS; no existing test regressions.

- [ ] **Step 6: Commit reconnect behavior**

```bash
git add src/device_sync.rs src/device_state.rs
git commit -m "fix(sync): restore hot controller state over archive snapshots"
```

### Task 5: Classify desktop UI mutations

**Files:**
- Modify: `src/main.rs`
- Modify: `src/device_sync.rs` call sites if a helper is needed
- Test: `src/main.rs` focused dashboard tests

**Interfaces:**
- `persist_control_state` becomes archive-only for vault/preset/structural mutations.
- Adds a helper such as `persist_hot_control_state` that sanitizes, synchronizes the local event dispatcher, and queues only the changed hot key/value pairs.

- [ ] **Step 1: Write failing dashboard tests**

Add tests proving active-profile selection, sensitivity change, bind change, and module toggle enqueue hot updates without archive dirtiness; vault import, preset save/delete, profile rename/order changes mark archive dirty.

- [ ] **Step 2: Run focused dashboard tests to verify failure**

Run: `cargo test main::runtime_status_tests::mutation_classification -- --nocapture`

Expected: FAIL because current `persist_control_state` marks every mutation as archive-dirty.

- [ ] **Step 3: Implement explicit mutation helpers**

Use before/after snapshots for controls and the selected weapon to emit only changed keys from `hot_parameters_for_control_state`. Keep profile order/names/vault/presets on `mark_archive_changed`. Active profile calls only `queue_hot_parameter("active_weapon", profile, connected)`.

- [ ] **Step 4: Start hot flushing from the existing sync poll**

Call `flush_hot_parameters` before `begin_pending_export`; never start an archive worker when only the hot queue is dirty. Keep UI status non-modal for hot writes.

- [ ] **Step 5: Run focused and full Rust tests**

Run: `cargo test main::runtime_status_tests::mutation_classification -- --nocapture` and `cargo test --all-targets -- --nocapture`.

Expected: PASS.

- [ ] **Step 6: Commit UI classification**

```bash
git add src/main.rs src/device_sync.rs
git commit -m "fix(ui): route hot edits to delta parameter sync"
```

### Task 6: Firmware and release verification

**Files:**
- Modify only if compiler/test output identifies a concrete issue in `firmware/esp32s3_controller/main/state_protocol.cpp` or related headers.
- Test: existing hidden HID/COM integration suites and new sync tests.

- [ ] **Step 1: Build firmware**

Run: `idf.py build` from `firmware/esp32s3_controller` and `cmake --build firmware/rp2040_mouse_bridge`.

Expected: both builds succeed without new warnings.

- [ ] **Step 2: Run host verification**

Run: `cargo test --all-targets -- --nocapture`.

Expected: all non-ignored tests pass; hidden No-Touch tests remain unchanged.

- [ ] **Step 3: Run connected hidden-bridge checks when hardware is available**

Run: `cargo test hidden_bridge_answers_caps_after_runtime_event -- --ignored --nocapture`, `cargo test hidden_bridge_switches_and_reports_active_profiles -- --ignored --nocapture`, and `cargo test hidden_bridge_can_complete_an_archive_round_trip -- --ignored --nocapture`.

Expected: PASS, with hot-only edits showing no archive transfer in the in-memory console log.

- [ ] **Step 4: Build a release binary**

Run: `cargo build --release --target-dir target-release-delta`.

Expected: `target-release-delta/release/periph_manager.exe` is produced; no local state files are created by the sync implementation.

- [ ] **Step 5: Commit only implementation files**

```bash
git status --short
git add src/device_state.rs src/port_bus.rs src/device_sync.rs src/main.rs firmware/esp32s3_controller/main/state_protocol.cpp
git commit -m "feat(sync): eliminate redundant full archive rewrites"
```

