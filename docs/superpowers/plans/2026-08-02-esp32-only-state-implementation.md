# ESP32-Only State Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox syntax for tracking.

**Goal:** Persist the complete Peripheral Manager state only on the ESP32-S3, automatically restore it at connection, and automatically export every remembered change.

**Architecture:** The desktop app owns one in-memory session plus a temporary runtime directory that is deleted at exit. DeviceArchive serializes control state, presets, SARA source, and encrypted Macro Vault files. DeviceSyncController performs automatic PM1 restore/first-upload/revision-based export on a worker thread. The ESP firmware maintains a CRC-checked inactive LittleFS slot before activating it through Preferences.

**Tech Stack:** Rust 2021, eframe/egui, serde JSON, base64, crc32fast, serialport; Arduino ESP32 core 3.3.11, LittleFS, Preferences, USB HID.

## Global Constraints

- No state is read from or written to LocalAppData, including settings, presets, imported SARA, or Macro Vault data.
- The ESP archive is the only durable state source.
- A device with a valid archive restores before local session data is considered synchronized.
- A device with no archive receives the current in-memory session automatically.
- Existing M, P, and R firmware behavior remains unchanged.
- Only project-local firmware at firmware/ESP32S3_Corsair_Recoil is modified and committed.
- Automatic transfers use a background worker and never block the eframe UI.
- The project is built with the ESP32-S3 FQBN esp32:esp32:esp32s3:FlashSize=4M,PartitionScheme=noota_3g,USBMode=hwcdc.
- Do not flash a board until desktop and firmware builds pass.

---

## File Structure

| File | Responsibility |
| --- | --- |
| src/runtime_storage.rs | Unique temporary session root and cleanup. |
| src/app_state.rs | In-memory-only SavedControlState and sanitization. |
| src/presets.rs | In-memory preset collection and archive snapshot replacement. |
| src/macro_vault.rs | Temporary Macro Vault files plus archive export and replace. |
| src/device_state.rs | Versioned archive, CRC, path checks, and temporary restore. |
| src/port_bus.rs | PM1 request/reply framing and chunked archive transfer. |
| src/device_sync.rs | Connection restore, first-upload, revision queue, worker results. |
| src/main.rs | Lifecycle integration, connection status, automatic change scheduling. |
| firmware/ESP32S3_Corsair_Recoil/ESP32S3_Corsair_Recoil.ino | LittleFS dual-slot PM1 persistence. |

### Task 1: Remove persistent desktop storage

**Files:**
- Create: src/runtime_storage.rs
- Modify: src/app_state.rs
- Modify: src/presets.rs
- Modify: src/macro_vault.rs
- Modify: src/main.rs

**Interfaces:**
- Produces RuntimeStorage::initialize() -> Result<PathBuf, String>, RuntimeStorage::root() -> PathBuf, and RuntimeStorage::cleanup().
- Produces PresetStore::snapshot() -> BTreeMap<String, MacroPreset> and PresetStore::replace(BTreeMap<String, MacroPreset>).

- [ ] **Step 1: Write failing no-local-storage tests**

```rust
#[test]
fn saved_control_load_ignores_a_preexisting_localappdata_file() {
    let state = SavedControlState::load();
    assert_eq!(state.selected_weapon, None);
}

#[test]
fn preset_store_keeps_data_in_memory_without_creating_presets_json() {
    PresetStore::replace(BTreeMap::new());
    PresetStore::save(MacroPreset { name: "Test".to_string(), ..Default::default() }).unwrap();
    assert!(PresetStore::get("Test").is_some());
}
```

- [ ] **Step 2: Run tests to verify they fail**

Run: cargo test app_state::tests presets::tests -- --nocapture

Expected: the control test observes data from the existing file or the preset API lacks replace and snapshot.

- [ ] **Step 3: Implement temporary runtime storage and memory-only stores**

```rust
pub fn initialize() -> Result<PathBuf, String> {
    let root = std::env::temp_dir().join(format!("PeripheralManager-{}", std::process::id()));
    if root.exists() { std::fs::remove_dir_all(&root).map_err(|error| error.to_string())?; }
    std::fs::create_dir_all(&root).map_err(|error| error.to_string())?;
    Ok(root)
}
```

Call initialize before any Macro Vault or restored SARA access. SavedControlState::load returns Default and save only sanitizes successfully. PresetStore uses a process-local Mutex<BTreeMap<String, MacroPreset>> rather than a file. MacroVault root uses RuntimeStorage::root().join("MacroVault"). Ensure dashboard Drop calls RuntimeStorage::cleanup. Existing Macro Vault parser behavior remains unchanged because it receives a real temporary directory.

- [ ] **Step 4: Run focused tests**

Run: cargo test app_state::tests presets::tests macro_vault::tests -- --nocapture

Expected: PASS; no test creates or reads a PeripheralManager LocalAppData directory.

- [ ] **Step 5: Commit**

```powershell
git add src/runtime_storage.rs src/app_state.rs src/presets.rs src/macro_vault.rs src/main.rs
git commit -m "feat: keep manager state only in runtime memory"
```

### Task 2: Complete the ESP archive

**Files:**
- Modify: src/device_state.rs
- Modify: src/macro_vault.rs
- Modify: src/presets.rs
- Modify: Cargo.toml
- Modify: Cargo.lock

**Interfaces:**
- Produces DeviceArchive::from_session(&SavedControlState) -> Result<Vec<u8>, String>.
- Produces DeviceArchive::restore_to_runtime(&[u8]) -> Result<RestoredState, String>.
- RestoredState contains control_state, sara_path, and presets.

- [ ] **Step 1: Write failing archive tests**

```rust
#[test]
fn archive_round_trip_preserves_presets_sara_and_encrypted_pack_bytes() {
    let bytes = DeviceArchive::from_parts(state(), Some(script()), vault(), BTreeMap::from([("A".to_string(), preset())])).unwrap();
    let restored = DeviceArchive::decode(&bytes).unwrap();
    assert_eq!(restored.presets["A"].name, "A");
    assert_eq!(restored.sara_script.unwrap().contents, b"qwnvnw473={}");
    assert_eq!(restored.macro_vault.pack_files[0].contents, vec![1, 2, 3]);
}

#[test]
fn archive_rejects_a_macro_path_that_escapes_the_runtime_root() {
    let bytes = DeviceArchive::from_parts(state(), None, vault_file("../outside.pmacro"), BTreeMap::new()).unwrap();
    assert!(DeviceArchive::decode(&bytes).is_err());
}
```

- [ ] **Step 2: Run tests to verify they fail**

Run: cargo test device_state::tests -- --nocapture

Expected: failure because presets are absent from DeviceArchive or restored state.

- [ ] **Step 3: Implement archive v1 completely**

Include sanitized SavedControlState, optional raw SARA bytes, opaque VaultArchive, and PresetStore snapshot. Store bytes using Base64 serde adapters. Set source paths to None before serialization. Validate schema version, every archive macro path, and safe SARA filename before any runtime write. Restore Macro Vault and SARA only below RuntimeStorage::root, replace presets in memory, and return the sanitized state. Use crc32fast::hash for transfer checksums.

- [ ] **Step 4: Run focused archive tests**

Run: cargo test device_state::tests macro_vault::tests presets::tests -- --nocapture

Expected: PASS for round trip, unknown version, corrupt JSON, unsafe path, missing optional script, and presets.

- [ ] **Step 5: Commit**

```powershell
git add Cargo.toml Cargo.lock src/device_state.rs src/macro_vault.rs src/presets.rs
git commit -m "feat: archive complete ESP-only session state"
```

### Task 3: Implement and test PM1 serial transfer

**Files:**
- Modify: src/port_bus.rs
- Modify: src/device_state.rs

**Interfaces:**
- Produces DeviceCapabilities { total_bytes, free_bytes, active_length, active_crc32 }.
- Produces BusInterface::device_capabilities(), save_device_archive(), and load_device_archive().

- [ ] **Step 1: Write failing PM1 parser tests**

```rust
#[test]
fn capabilities_marks_a_device_without_an_active_archive() {
    let caps = parse_pm1_caps("PM1 CAPS 3145728 3145728 0 0").unwrap();
    assert_eq!(caps.active_length, 0);
}

#[test]
fn capacity_requires_room_for_active_and_pending_archives() {
    assert!(check_capacity(900, caps_with(1_000, 200)).is_err());
}
```

- [ ] **Step 2: Run tests to verify they fail**

Run: cargo test port_bus::tests -- --nocapture

Expected: compile failure because PM1 capability types and parsing are missing.

- [ ] **Step 3: Implement PM1 client**

Use Q for capabilities, W length CRC to begin, D Base64 chunks of 180 raw bytes, E to validate and activate, and G to download a validated archive. Limit response lines to 512 bytes and use finite read timeouts. Verify the received archive length and CRC. Keep transmit_packet and dispatch_vector behavior unchanged.

- [ ] **Step 4: Run protocol tests**

Run: cargo test port_bus::tests -- --nocapture

Expected: PASS for empty device, active device, malformed response, device error, insufficient capacity, invalid Base64, and CRC mismatch.

- [ ] **Step 5: Commit**

```powershell
git add src/port_bus.rs src/device_state.rs
git commit -m "feat: add PM1 archive transfer client"
```

### Task 4: Automate connection restore and every remembered change

**Files:**
- Create: src/device_sync.rs
- Modify: src/main.rs
- Modify: src/device_state.rs

**Interfaces:**
- Produces DeviceSyncController::on_connected(), mark_changed(), poll(), and status().
- Produces DeviceSyncResult::{Restored, Uploaded, EmptyDeviceUploaded, Failed}.

- [ ] **Step 1: Write failing revision-controller tests**

```rust
#[test]
fn active_device_requests_restore_before_export() {
    let action = choose_connection_action(caps_with(1_000, 100));
    assert_eq!(action, ConnectionAction::Restore);
}

#[test]
fn change_during_upload_requires_one_newer_export() {
    let mut sync = RevisionState::new();
    sync.mark_changed();
    let started = sync.begin_upload();
    sync.mark_changed();
    sync.complete_upload(started);
    assert!(sync.needs_upload());
}
```

- [ ] **Step 2: Run tests to verify they fail**

Run: cargo test device_sync::tests -- --nocapture

Expected: compile failure because the synchronization controller does not exist.

- [ ] **Step 3: Implement background synchronization**

Use a worker channel that owns the SharedBus mutex only while an operation runs. After attach succeeds, worker calls device_capabilities: active archive means load and restore; empty archive means build current in-memory archive and upload. On every remembered action, persist_control_state must mark a new revision rather than write a state file. Route successful SARA import, macro import/delete, and preset create/delete through mark_changed. Debounce rapid control edits for 300 ms. If a newer revision appears while upload is active, enqueue one later archive. Apply restore results on the eframe thread: replace state, reload SARA, synchronize EventDispatcher binds and catalog, refresh selected pack and preset UI.

- [ ] **Step 4: Add connection-state UI and run all desktop tests**

Render the non-interactive device-state line in Device Connection. Do not add save or restore buttons. Show offline changes when disconnected and a firmware-update requirement when Q is unsupported.

Run: cargo test -- --nocapture; cargo build

Expected: all tests pass and UI build has no new warnings.

- [ ] **Step 5: Commit**

```powershell
git add src/device_sync.rs src/device_state.rs src/main.rs
git commit -m "feat: auto-sync remembered state with ESP"
```

### Task 5: Add ESP32-S3 transactional persistence

**Files:**
- Modify: firmware/ESP32S3_Corsair_Recoil/ESP32S3_Corsair_Recoil.ino

**Interfaces:**
- Consumes PM1 commands Q, W, D, E, and G.
- Produces PM1 CAPS, READY, NEXT, SAVED, DATA, END, and ERROR responses.

- [ ] **Step 1: Write hardware acceptance cases before code**

```text
Q                                => PM1 CAPS total free 0 0
W 3 352441C2, D YWJj, E          => PM1 SAVED 3 352441C2
G                                => PM1 DATA 3 352441C2, D YWJj, PM1 END
W 3 0, D YWJj, E                 => PM1 ERROR CRC
M 1 -1, P, R                     => existing movement, OK_SAKURA_V2, OK
```

- [ ] **Step 2: Compile the current project-local firmware**

Run: arduino-cli compile --fqbn esp32:esp32:esp32s3:FlashSize=4M,PartitionScheme=noota_3g,USBMode=hwcdc firmware/ESP32S3_Corsair_Recoil

Expected: baseline compiles before firmware behavior changes.

- [ ] **Step 3: Implement LittleFS and PM1**

Mount LittleFS in setup, use Preferences namespace periphmgr, use pm-state-a.json and pm-state-b.json, and use an inactive slot for every upload. Increase command input capacity for PM1 chunks, decode Base64 into a bounded buffer, calculate standard CRC-32, and reject bad length, checksum, overflow, or out-of-sequence transfer. Update Preferences only after the inactive file validates. G sends only the active validated slot. Retain M, P, and R code branches.

- [ ] **Step 4: Compile modified firmware**

Run: arduino-cli compile --fqbn esp32:esp32:esp32s3:FlashSize=4M,PartitionScheme=noota_3g,USBMode=hwcdc firmware/ESP32S3_Corsair_Recoil

Expected: successful ESP32-S3 build with LittleFS and Preferences.

- [ ] **Step 5: Commit**

```powershell
git add firmware/ESP32S3_Corsair_Recoil/ESP32S3_Corsair_Recoil.ino
git commit -m "feat: persist automatic manager sync on ESP32"
```

### Task 6: Verify and flash

**Files:**
- Modify: docs/superpowers/plans/2026-08-02-esp32-only-state-implementation.md

- [ ] **Step 1: Run final desktop verification**

Run: cargo fmt --check; cargo test -- --nocapture; cargo build --release

Expected: formatter clean, all tests pass, and release executable builds.

- [ ] **Step 2: Inspect connected serial ports read-only**

Run: python -c "from serial.tools import list_ports; [print(p.device, p.vid, p.pid, p.description) for p in list_ports.comports()]"

Expected: exactly one ESP32-S3-compatible port. Stop if a port cannot be identified unambiguously.

- [ ] **Step 3: Upload the verified project-local firmware**

Run: arduino-cli upload -p $espPort --fqbn esp32:esp32:esp32s3:FlashSize=4M,PartitionScheme=noota_3g,USBMode=hwcdc firmware/ESP32S3_Corsair_Recoil

Expected: upload success and controller reconnection.

- [ ] **Step 4: Verify device behavior**

Send Q, P, and R through serial. Connect the desktop app to confirm first-upload or restore. Change a bind and verify a later reconnect restores it.

Expected: PM1 synchronization works, prior active slot survives a deliberately aborted later upload, and legacy commands respond unchanged.

- [ ] **Step 5: Commit checked plan status**

```powershell
git add docs/superpowers/plans/2026-08-02-esp32-only-state-implementation.md
git commit -m "docs: record ESP-only sync verification"
```

