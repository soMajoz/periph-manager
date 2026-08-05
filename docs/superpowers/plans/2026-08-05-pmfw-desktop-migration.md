# PMFW Desktop Migration and System Hygiene Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task with verification checkpoints.

**Goal:** Make PMFW the only desktop/Android/ESP32 profile model, remove the abandoned SARA/Lua subsystem, and verify the reported system-hygiene guarantees.

**Architecture:** The desktop will decode the same binary PMFW format already consumed by Android and ESP32. The controller remains authoritative: connection loads PMFW and hot parameters from ESP32, while UI edits are sent through PM1 and persisted in the controller archive. The old SARA runtime, Lua import flow, and SARA archive files are removed rather than hidden.

**Tech Stack:** Rust 2021, egui/eframe, hidapi, serialport, serde/CRC32; ESP32-S3 C++; RP2040 TinyUSB/CMake; Kotlin Android parser as the compatibility reference.

## Global Constraints

- PMFW header/version/CRC/profile layout must match `android/.../ProfileFirmware.kt` and `firmware/esp32s3_controller/main/profile_runtime.cpp`.
- ESP32 remains the source of truth for active PMFW and runtime state.
- `T1_SMG` is never selectable.
- SARA/Lua code is removed from active desktop source and release artifacts; no no-op placeholder remains.
- No physical device may be opened with a write-capable handle unless the bridge filter has accepted the generated No-Touch serial and the RP2040 bridge usage.
- Preserve report ID `0x11`, 20-byte MI_01 HID transport and transactional handle release.
- Do not flash hardware automatically.
- Do not reset or discard unrelated edits in the existing shared working tree.

---

### Task 1: Establish a reproducible baseline and PMFW fixtures

**Files:**
- Create: `tests/profile_firmware.rs`
- Modify: `Cargo.toml` only if the parser needs an already-used dependency exposed to the library target

**Interfaces:**
- Produces deterministic PMFW bytes in test-only helpers containing two profiles, one custom profile capability set, and one known profile.
- Records fresh baseline commands and test counts in the implementation log; do not rely on the previous agent's “70/70” claim.

- [ ] **Step 1: Run the current baseline**

Run:

```powershell
cargo test --all-targets -- --nocapture
cmake --build firmware/rp2040_mouse_bridge/build --parallel 4
```

Record the exit codes, test count, firmware target count, and current release strings before changing production code.

- [ ] **Step 2: Write failing PMFW parser tests**

The tests must assert that a valid package exposes profile ID, label, `semi_auto`, capabilities, timing, and every `(x, y)` point; malformed magic, unsupported version, length mismatch, CRC mismatch, duplicate IDs, and trailing bytes must return a descriptive error.

```rust
#[test]
fn parses_header_profiles_capabilities_timing_and_points() {
    let firmware = ProfileFirmware::parse(&minimal_pmfw()).unwrap();
    assert_eq!(firmware.version, 2);
    assert_eq!(firmware.profiles[0].id, "AK47");
    assert_eq!(firmware.profiles[0].points[0], VectorPoint { x: -1.5, y: 12.0 });
}

#[test]
fn rejects_crc_and_trailing_bytes_before_exposing_profiles() {
    assert!(ProfileFirmware::parse(&invalid_crc_pmfw()).is_err());
}
```

- [ ] **Step 3: Run only the new tests and confirm the expected missing-parser failure**

Run: `cargo test --test profile_firmware -- --nocapture`  
Expected: FAIL because `ProfileFirmware` and the test-only package builders do not exist yet.

- [ ] **Step 4: Create the binary fixtures with test-only helpers**

Keep fixture generation in the test module so no production encoder is added. Build the exact 16-byte little-endian header and profile payload used by Android/ESP32, then flip one payload byte for the invalid CRC case.

- [ ] **Step 5: Re-run the baseline tests**

Run: `cargo test --all-targets -- --nocapture`  
Expected: Existing tests remain at baseline while the new parser tests are still red.

---

### Task 2: Add the Rust PMFW decoder and dynamic trajectory catalog

**Files:**
- Create: `src/profile_firmware.rs`
- Modify: `src/main.rs`
- Modify: `src/vector_profiles.rs`
- Modify: `src/event_dispatcher.rs`
- Test: `tests/profile_firmware.rs`

**Interfaces:**
- `ProfileFirmware::parse(bytes: &[u8]) -> Result<ProfileFirmware, String>`
- `ProfileFirmware::profile(&self, id: &str) -> Option<&FirmwareProfile>`
- `FirmwareProfile { id, label, semi_auto, capabilities, shot_period_ms, attack_ms, points }`
- `ProfileCatalog::replace(firmware: Option<Arc<ProfileFirmware>>)` and `ProfileCatalog::fetch_trajectory(profile_id: &str) -> Vec<VectorOffset>`

- [ ] **Step 1: Implement only the minimal decoder required by the red tests**

Use little-endian reads, checked cursor arithmetic, ASCII name validation, finite positive timing validation, duplicate-ID detection, exact payload exhaustion, and `crc32fast::hash(payload)`. Limit profiles/names/points/shots to the same safe bounds as Android and ESP32.

- [ ] **Step 2: Run parser tests to green**

Run: `cargo test --test profile_firmware -- --nocapture`  
Expected: all parser tests pass.

- [ ] **Step 3: Add dynamic trajectory tests before replacing the static catalog**

Test that a parsed profile returns the PMFW points converted to `VectorOffset`, that `Standby` returns an empty vector, and that an unknown profile cannot silently fall back to the old Alpha/Beta/Gamma hard-coded sequences.

- [ ] **Step 4: Replace hard-coded `ProfileCatalog` trajectories with the validated PMFW snapshot**

Keep `DevicePreset` only as a compatibility enum for existing preset storage; map a selected PMFW profile ID to the runtime trajectory. Store the current `Arc<ProfileFirmware>` behind the existing process state and make the event loop read an immutable snapshot for each firing sequence.

- [ ] **Step 5: Run parser, catalog, and event-dispatcher tests**

Run: `cargo test --lib profile_firmware vector_profiles event_dispatcher -- --nocapture`  
Expected: all new and existing relevant tests pass, with no static weapon trajectory used when PMFW is available.

---

### Task 3: Implement desktop PM1 PMFW download/upload

**Files:**
- Modify: `src/port_bus.rs`
- Modify: `src/device_sync.rs`
- Create: `tests/test_pmfw_transport.rs`

**Interfaces:**
- `BusInterface::load_profile_firmware_with_progress(...) -> Result<Option<Vec<u8>>, String>` for PM1 `F` followed by `F <base64>` lines and `PM1 FWEND`.
- `BusInterface::save_profile_firmware_with_progress(bytes, progress) -> Result<(), String>` for PM1 `U`/`X`/`Y`.
- Both methods validate declared length, Base64 chunks, CRC32, and PMFW parser output before returning or committing.

- [ ] **Step 1: Extract a small line-transport seam and write protocol tests**

Introduce a private `LineTransport` trait implemented by the existing HID/serial adapter and a test script adapter. Cover `FW_EMPTY`, valid multi-chunk `FWDATA`/`F`/`FWEND`, bad length, bad CRC, malformed Base64, controller rejection of `U`, and successful `FW_SAVED`. The test must assert no `S`/archive mutation happens when PMFW validation fails.

- [ ] **Step 2: Run the transport tests and verify they fail for missing methods**

Run: `cargo test --test test_pmfw_transport -- --nocapture`  
Expected: compile failure naming the missing PMFW methods or test harness adapter.

- [ ] **Step 3: Implement the methods by mirroring Android's `Pm1Client` framing**

Reuse `PM1_CHUNK_RAW_BYTES`, `BASE64_STANDARD`, `request_line`, `read_response_line`, and existing HID/serial routing. Keep the HID report ID and 20-byte MI_01 framing unchanged.

- [ ] **Step 4: Run transport tests to green**

Run: `cargo test --test test_pmfw_transport -- --nocapture`  
Expected: all protocol tests pass, including failure paths.

- [ ] **Step 5: Add controller-sync integration**

On connection, request PMFW before building the profile catalog. If no PMFW exists, show an explicit firmware-required state and do not invent SARA or static weapon profiles. On upload, parse first, transfer second, then refresh the catalog from the controller response.

---

### Task 4: Make PC profile/module UI PMFW-driven

**Files:**
- Modify: `src/main.rs`
- Modify: `src/app_state.rs`
- Modify: `src/event_dispatcher.rs`
- Modify: `src/device_sync.rs`
- Modify: `src/cli_console.rs`
- Test: `tests/profile_firmware.rs`, `src/app_state.rs` tests

**Interfaces:**
- Shared `ModuleAvailability` mapping from PMFW capability bits, with the existing explicit built-in compatibility matrix taking precedence for known weapon IDs.
- Profile UI consumes `Vec<FirmwareProfile>` and never `SaraScriptEngine::weapon_names()`.

- [ ] **Step 1: Add failing UI/state tests**

Test that the catalog is empty before a validated PMFW arrives, that `T1_SMG` is filtered, that unsupported sight/muzzle/module fields are not rendered and persisted values are reset to `None`/false, and that custom profile capabilities are respected.

- [ ] **Step 2: Run the new tests to confirm they fail against SARA-backed startup**

Run: `cargo test --all-targets -- --nocapture`  
Expected: failures show SARA weapon names are still the profile source.

- [ ] **Step 3: Replace startup/catalog wiring**

Remove `sara`, `sara_weapon`, `sara_status`, and SARA-only startup messages. Keep `selected_weapon` as a PMFW profile ID and load its label from the validated package. Synchronize EventDispatcher with PMFW IDs only.

- [ ] **Step 4: Replace module rendering with PMFW capabilities and shared known matrix**

Render only available sight/muzzle choices; render boolean controls only when the capability bit/matrix allows them. When a profile changes or new PMFW arrives, sanitize the selected values before marking state changed.

- [ ] **Step 5: Re-run UI/state tests**

Run: `cargo test --all-targets -- --nocapture`  
Expected: profile selection, module filtering, bind normalization, and existing non-SARA tests pass.

---

### Task 5: Remove SARA from archives, CLI, UI, and source

**Files:**
- Delete: `src/sara_engine.rs`
- Modify: `src/device_state.rs`
- Modify: `src/app_state.rs`
- Modify: `src/main.rs`
- Modify: `src/cli_console.rs`
- Modify: `Cargo.toml` if Lua-only dependencies become unused
- Modify: SARA-specific tests/docs that describe active behavior

**Interfaces:**
- `DeviceArchive` contains control state, macro vault, presets, and optional PMFW metadata only if required; it never stores a Lua/SARA file.
- Legacy JSON archives with unknown `sara_script` fields remain readable and discard those fields without writing `ImportedSara` files.

- [ ] **Step 1: Write failing migration tests**

Test that decoding a legacy archive containing `sara_script` succeeds, the decoded runtime has no SARA path, no temporary Lua file is written, and re-encoding omits `sara_script`. Test that the old CLI SARA command is rejected as unknown rather than loading Lua.

- [ ] **Step 2: Run the migration tests and verify they fail against current archive restoration**

Run: `cargo test device_state cli_console -- --nocapture`  
Expected: current tests demonstrate that `ImportedSara` restoration and SARA CLI still exist.

- [ ] **Step 3: Remove SARA serialization/restoration and migrate old state**

Delete `ArchiveFile`/`sara_script` handling where it is SARA-specific, retain generic macro-vault archive files, and let Serde ignore the legacy unknown field. Remove `sara_script_path` from `SavedControlState` and update sanitization/default tests.

- [ ] **Step 4: Remove SARA UI/import worker/modal and Lua CLI**

Delete the SARA page, navigation entry, import worker, modal, status strings, and `validate_sara` command. Do not replace them with disabled placeholders; the profile/firmware page becomes the PMFW entry point.

- [ ] **Step 5: Run the migration tests and source scan**

Run:

```powershell
cargo test --all-targets -- --nocapture
rg -n "SARA|sara_|SaraScriptEngine|profile\.lua|ImportedSara" src tests Cargo.toml
```

Expected: tests pass; the source scan returns no active desktop implementation references. Historical design documents may mention SARA but are not compiled.

---

### Task 6: Re-verify kinematic engine and handle hygiene

**Files:**
- Inspect/modify only if a failing test proves a regression: `src/sara_engine.rs` is expected to be deleted; the replacement kinematic code belongs in the PMFW runtime path.
- Modify: `firmware/esp32s3_controller/main/profile_runtime.cpp` only when verification identifies missing damping/tremor behavior.
- Modify: `src/port_bus.rs`, `src/device_sync.rs`, `firmware/rp2040_mouse_bridge/src/serial_generator.c` only when the new regression tests fail.
- Create: `tests/test_system_hygiene.rs`

**Interfaces:**
- Deterministic kinematic helper has no `rand::thread_rng()` or generic white-noise path.
- Bridge serial remains within `157832%04X4B` and uses FNV-1a avalanche mixing.
- Rejected physical HID devices are filtered before `open_device`/write.
- Released bus handles reattach on demand without losing the remembered device path.

- [ ] **Step 1: Add regression tests before touching hygiene code**

Assert source-level absence of random-jitter calls in active host/ESP32 runtime files, deterministic output for identical kinematic inputs, serial namespace/format, and No-Touch filtering order using the existing fake HID enumeration tests.

- [ ] **Step 2: Run the hygiene tests and identify actual failures**

Run: `cargo test --test test_system_hygiene -- --nocapture`  
Expected: any failure points to a real missing guarantee; do not change unrelated code preemptively.

- [ ] **Step 3: Make one minimal fix per failing guarantee**

Preserve readable source; do not add binary-string obfuscation. Keep `ensure_attached`, `release_os_handle`, report ID `0x11`, and No-Touch checks intact.

- [ ] **Step 4: Re-run the hygiene tests after each fix**

Run: `cargo test --test test_system_hygiene -- --nocapture`  
Expected: green before moving to release verification.

---

### Task 7: Clean release and firmware verification

**Files:**
- Modify: `.cargo/config.toml`, `Cargo.toml`, and RP2040 CMake files only if a verification command proves a configuration gap.
- Create: `docs/superpowers/reports/2026-08-05-pmfw-migration-verification.md`

- [ ] **Step 1: Build from an isolated fresh target directory**

Run:

```powershell
cargo test --all-targets -- --nocapture
cargo build --release --target-dir target-pmfw-clean
```

Record exact test counts and the release binary path. Do not use `target-release-fixed` or an older executable.

- [ ] **Step 2: Scan the release binary for removed and required strings**

Run:

```powershell
rg -a -n "SARA|sara_|PREVIEW NOTIFICATION|PC CLEANER|Kinematic Tremor|PMFW|PROFILE FIRMWARE" target-pmfw-clean/release/periph_manager.exe
```

Expected: no SARA/old overlay strings; PMFW and current kinematic labels are present.

- [ ] **Step 3: Build RP2040 firmware with strict output capture**

Run:

```powershell
cmake --build firmware/rp2040_mouse_bridge/build --parallel 4 --verbose
```

Record all linked targets, warnings, and the fresh `.uf2` path. If the project exposes a warning-as-error configuration, verify it is active rather than assuming it.

- [ ] **Step 4: Verify No-Touch and transport suites against the fresh source**

Run the complete Rust integration suite including `test_no_touch_verification`, `test_e2e_stress`, and `test_g502_stress`; confirm no physical Logitech write handle is opened. Do not connect or flash hardware as part of this build-only step.

- [ ] **Step 5: Write the verification report**

Include commit/worktree identity, exact commands, exit codes, test/target counts, binary paths, UF2 path, SARA scan result, and any remaining uncommitted files. Explicitly distinguish “built” from “flashed”.

---

## Completion checklist

- [x] PMFW parser and dynamic trajectory tests pass.
- [ ] Desktop PM1 `F`/`U`/`X`/`Y` transfer tests pass. The production framing and validation paths are implemented; a fake line-transport harness remains a follow-up test task.
- [x] PC profile/module UI matches Android capability filtering.
- [x] Legacy SARA archives migrate without restoring Lua files.
- [x] No SARA implementation remains in active desktop source or release binary.
- [x] Kinematic, No-Touch, serial entropy, and handle hygiene tests pass.
- [x] Fresh release executable, Android APK, ESP32-S3 BIN, and RP2040 UF2 are produced and paths recorded.
