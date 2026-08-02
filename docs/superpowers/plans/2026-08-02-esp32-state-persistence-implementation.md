# ESP32-S3 State Persistence Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (\`- [ ]\`) syntax for tracking.

**Goal:** Let Peripheral Manager explicitly save and restore its complete portable state through an ESP32-S3 controller without risking a usable previous export on an interrupted transfer.

**Architecture:** A desktop \`device_state\` module creates and validates a versioned JSON archive containing the control state, SARA source, and opaque encrypted Macro Vault files. A background sync worker sends that archive through an acknowledged Base64 serial protocol. The ESP32 stores it in an inactive LittleFS slot, verifies CRC-32, and switches a Preferences metadata pointer only after validation.

**Tech Stack:** Rust 2021, eframe/egui, serde JSON, \`crc32fast\`, Base64, serialport; Arduino ESP32-S3 core, LittleFS, Preferences, USB HID.

## Global Constraints

- Keep \`M\`, \`P\`, and \`R\` serial command behavior byte-for-byte compatible with the current firmware.
- Keep LocalAppData as the non-destructive working cache; save to ESP occurs only from an explicit user action.
- Export exactly the control state, SARA source, Macro Vault index, and every encrypted file under \`MacroVault/packs\`.
- Store no machine-specific source path in the portable archive.
- Validate every restored archive path as a relative path under the designated application data directory.
- Refuse an export before sending data when the ESP reports insufficient room for the new archive and the active archive.
- Do not flash, erase, or repartition a physical board until desktop and firmware builds pass.
- Do not stage \`.claude/\`, \`target/\`, or \`.superdesign/\`.

---

## File Structure

| File | Responsibility |
| --- | --- |
| \`src/device_state.rs\` | Archive model, CRC, validation, and atomic LocalAppData restoration. |
| \`src/macro_vault.rs\` | Export/import encrypted vault files as opaque validated entries. |
| \`src/app_state.rs\` | Shared application-data root and sanitized state persistence helpers. |
| \`src/port_bus.rs\` | PM1 capabilities, request/reply transport, chunked upload/download. |
| \`src/device_sync.rs\` | Background export/restore task and result channel. |
| \`src/main.rs\` | Connection-card controls, confirmation, worker polling, safe UI reload. |
| \`Cargo.toml\`, \`Cargo.lock\` | Adds \`crc32fast\`. |
| \`C:\\Users\\gagar\\.gemini\\antigravity\\scratch\\sakurabot\\firmware\\ESP32S3_Corsair_Recoil\\ESP32S3_Corsair_Recoil.ino\` | PM1 command processor and dual-slot LittleFS store. |
| \`C:\\Users\\gagar\\.gemini\\antigravity\\scratch\\sakurabot\\sakurabot\\arduino_flasher.py\` | ESP32-S3 filesystem-capable FQBN. |

### Task 1: Build and validate the portable archive

**Files:**
- Create: \`src/device_state.rs\`
- Modify: \`src/app_state.rs\`
- Modify: \`src/macro_vault.rs\`
- Modify: \`src/main.rs\`
- Modify: \`Cargo.toml\`, \`Cargo.lock\`

**Interfaces:**
- Consumes: \`SavedControlState\`, imported SARA source path, and local Macro Vault entries.
- Produces: \`DeviceArchive::from_local(&SavedControlState) -> Result<Vec<u8>, DeviceStateError>\` and \`DeviceArchive::restore_to_local(&[u8]) -> Result<RestoredState, DeviceStateError>\`.

- [ ] **Step 1: Write failing unit tests**

```rust
#[test]
fn archive_restores_state_sara_and_opaque_vault_files() {
    let bytes = DeviceArchive::from_parts(state(), Some(("profile.lua", b"return {}")), vault_entries()).unwrap();
    let restored = DeviceArchive::decode(&bytes).unwrap();
    assert_eq!(restored.control_state.selected_weapon.as_deref(), Some("AK47"));
    assert_eq!(restored.sara_script.unwrap().contents, b"return {}");
    assert_eq!(restored.macro_vault.pack_files[0].contents, vec![1, 2, 3]);
}

#[test]
fn archive_rejects_vault_path_traversal() {
    let bytes = DeviceArchive::from_parts(state(), None, vec![entry("../outside.pmacro")]).unwrap();
    assert!(DeviceArchive::decode(&bytes).is_err());
}
```

- [ ] **Step 2: Run tests to verify they fail**

Run: \`cargo test device_state::tests -- --nocapture\`

Expected: compile failure because the \`device_state\` module and archive types do not exist.

- [ ] **Step 3: Implement the archive model**

Add \`crc32fast = "1.4"\` to \`Cargo.toml\`. Create this public archive boundary:

```rust
pub const DEVICE_ARCHIVE_VERSION: u32 = 1;

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct DeviceArchive {
    pub format_version: u32,
    pub created_at_utc: String,
    pub control_state: SavedControlState,
    pub sara_script: Option<ArchiveFile>,
    pub macro_vault: VaultArchive,
}

pub fn crc32(bytes: &[u8]) -> u32 {
    crc32fast::hash(bytes)
}
```

Expose \`SavedControlState::storage_root()\`. Add \`MacroVault::export_entries()\` and \`MacroVault::replace_entries()\`; copy \`index.pvault\` and every \`packs/**\` byte unchanged, reject non-relative entries and replace via a temporary directory plus backup. Encode byte fields through Base64 serde helpers. Restore a SARA file under \`storage_root()/ImportedSara/\` using the existing ASCII filename allowlist, and point restored \`sara_script_path\` there.

- [ ] **Step 4: Run focused archive tests**

Run: \`cargo test device_state::tests macro_vault::tests -- --nocapture\`

Expected: PASS for full round trip, invalid schema, corrupted JSON, unsafe path, and missing optional SARA source.

- [ ] **Step 5: Commit**

```powershell
git add Cargo.toml Cargo.lock src/app_state.rs src/macro_vault.rs src/device_state.rs
git commit -m "feat: archive complete manager state"
```

### Task 2: Add a testable PM1 controller protocol

**Files:**
- Modify: \`src/port_bus.rs\`
- Modify: \`src/main.rs\`

**Interfaces:**
- Consumes: a connected \`BusInterface\` and archive bytes from Task 1.
- Produces: \`device_capabilities()\`, \`save_device_archive(&[u8])\`, and \`load_device_archive()\`.

- [ ] **Step 1: Write failing protocol tests**

```rust
#[test]
fn parses_capabilities_with_exact_capacity_and_active_archive() {
    assert_eq!(parse_pm1_caps("PM1 CAPS 1048576 524288 2048 42"), Ok(DeviceCapabilities {
        total_bytes: 1_048_576, free_bytes: 524_288, active_length: 2_048, active_crc32: 42,
    }));
}

#[test]
fn rejects_export_when_new_and_active_archives_cannot_coexist() {
    assert!(check_capacity(900, DeviceCapabilities { free_bytes: 1_000, active_length: 200, ..caps() }).is_err());
}
```

- [ ] **Step 2: Run tests to verify they fail**

Run: \`cargo test port_bus::tests -- --nocapture\`

Expected: compile failure because PM1 types and capacity checking do not exist.

- [ ] **Step 3: Implement request/reply framing**

```rust
const PM1_CHUNK_RAW_BYTES: usize = 180;

pub fn save_device_archive(&mut self, bytes: &[u8]) -> Result<DeviceCapabilities, BusError> {
    let crc = crc32(bytes);
    let caps = self.device_capabilities()?;
    check_capacity(bytes.len() as u64, caps)?;
    self.expect_line(&format!("W {} {crc}", bytes.len()), "PM1 READY")?;
    for chunk in bytes.chunks(PM1_CHUNK_RAW_BYTES) {
        self.expect_line(&format!("D {}", BASE64_STANDARD.encode(chunk)), "PM1 NEXT")?;
    }
    self.expect_exact(&self.request_line("E")?, &format!("PM1 SAVED {} {crc}", bytes.len()))?;
    Ok(caps)
}
```

Use finite per-line timeouts, a 512-byte receive limit, CR/LF normalization, and named errors for unexpected replies, device errors, timeouts, and invalid Base64. Preserve the movement path unchanged. \`G\` reads a header, \`D\` lines, and \`PM1 END\`; validates total length and CRC before returning bytes.

- [ ] **Step 4: Run all desktop tests**

Run: \`cargo test -- --nocapture\`

Expected: PASS including device error, capacity equality, download CRC mismatch, and malformed Base64 tests.

- [ ] **Step 5: Commit**

```powershell
git add src/port_bus.rs src/main.rs
git commit -m "feat: add ESP32 state transfer protocol"
```

### Task 3: Integrate responsive save and restore controls

**Files:**
- Create: \`src/device_sync.rs\`
- Modify: \`src/main.rs\`

**Interfaces:**
- Consumes: \`SharedBus\`, \`DeviceArchive\`, and protocol methods from Tasks 1–2.
- Produces: \`DeviceSyncResult::{Exported, Restored, Failed}\` and \`PeripheralManager::apply_restored_state\`.

- [ ] **Step 1: Write a failing result test**

```rust
#[test]
fn restore_result_preserves_state_until_main_thread_applies_it() {
    let result = DeviceSyncResult::Restored(restored_state());
    assert!(matches!(result, DeviceSyncResult::Restored(_)));
}
```

- [ ] **Step 2: Run it to verify failure**

Run: \`cargo test device_sync::tests -- --nocapture\`

Expected: compile failure because \`device_sync\` is not registered.

- [ ] **Step 3: Implement the worker and controls**

```rust
pub enum DeviceSyncResult {
    Exported { bytes: usize, free_bytes: u64 },
    Restored(RestoredState),
    Failed(String),
}
```

Run the serial transfer on a named worker thread; publish its result through \`std::sync::mpsc\`. Disable both controls during the job. Render **SAVE TO ESP** and **RESTORE FROM ESP** only when connected in **DEVICE CONNECTION**. Require a second click labelled **CONFIRM RESTORE FROM ESP** before replacing the local working cache. Keep save green and use the existing muted destructive confirmation treatment for restore.

When a restore succeeds, replace \`saved_control\`, reload restored SARA through \`SaraScriptEngine::load_from_file\`, resynchronize profile binds, restore the selected weapon, refresh Macro Vault selection, and show a result message. Do not change UI state or LocalAppData when validation/reload fails.

- [ ] **Step 4: Run build verification**

Run: \`cargo test -- --nocapture; cargo build\`

Expected: all tests pass and the debug executable builds with no new warnings.

- [ ] **Step 5: Commit**

```powershell
git add src/device_sync.rs src/main.rs
git commit -m "feat: add explicit ESP state sync controls"
```

### Task 4: Implement transactional LittleFS storage in the ESP32-S3 firmware

**Files:**
- Modify: \`C:\\Users\\gagar\\.gemini\\antigravity\\scratch\\sakurabot\\firmware\\ESP32S3_Corsair_Recoil\\ESP32S3_Corsair_Recoil.ino\`
- Modify: \`C:\\Users\\gagar\\.gemini\\antigravity\\scratch\\sakurabot\\sakurabot\\arduino_flasher.py\`

**Interfaces:**
- Consumes: PM1 commands from Task 2.
- Produces: \`PM1 CAPS\`, \`PM1 READY\`, \`PM1 NEXT\`, \`PM1 SAVED\`, download lines, and \`PM1 ERROR\`.

- [ ] **Step 1: Establish a serial-monitor acceptance matrix**

```text
Q                              => PM1 CAPS total free 0 0
W 3 352441C2 / D YWJj / E      => PM1 SAVED 3 352441C2
G                              => PM1 DATA 3 352441C2 / D YWJj / PM1 END
W 3 0 / D YWJj / E             => PM1 ERROR CRC mismatch
M 1 -1 / P / R                 => existing movement, OK_SAKURA_V2, OK
```

- [ ] **Step 2: Compile the current sketch before edits**

Run the flasher's \`compile_firmware("esp32s3")\` method only; do not upload.

Expected: existing firmware compiles, or resolve the toolchain problem before changing firmware behavior.

- [ ] **Step 3: Implement PM1 firmware state**

```cpp
enum UploadState { IDLE, RECEIVING };
static UploadState uploadState = IDLE;
static File uploadFile;
static uint32_t uploadExpectedLength = 0;
static uint32_t uploadExpectedCrc = 0;
static uint32_t uploadReceived = 0;

bool finalizeUpload() {
  uploadFile.close();
  if (uploadReceived != uploadExpectedLength || crc32File(inactivePath()) != uploadExpectedCrc) {
    LittleFS.remove(inactivePath());
    sendError("CRC", "archive validation failed");
    return false;
  }
  preferences.putString("active", inactiveSlotName());
  preferences.putULong("length", uploadReceived);
  preferences.putULong("crc", uploadExpectedCrc);
  return true;
}
```

Mount LittleFS in \`setup\`, open Preferences namespace \`periphmgr\`, use \`/pm-state-a.json\` and \`/pm-state-b.json\`, and keep the active slot until inactive data is fully validated. Increase the line buffer for PM1 and explicitly reject oversize lines. Decode Base64 into fixed bounded storage; never allocate from claimed data length. Implement standard CRC-32 locally. Preserve existing \`M\`, \`P\`, and \`R\` branches exactly.

Update the flasher to use the filesystem-capable \`PartitionScheme\` published by the installed Arduino core and retain \`USBMode=hwcdc\`. Do not upload in this step.

- [ ] **Step 4: Build modified firmware**

Run: \`arduino-cli compile --fqbn esp32:esp32:esp32s3:FlashSize=4M,PartitionScheme=noota_3g,USBMode=hwcdc C:\\Users\\gagar\\.gemini\\antigravity\\scratch\\sakurabot\\firmware\\ESP32S3_Corsair_Recoil\`

Expected: ESP32-S3 build succeeds with LittleFS and Preferences.

- [ ] **Step 5: Run the acceptance matrix on hardware**

Send the Step 1 commands at 115200 baud, then interrupt an upload and use \`G\` to prove the previous active archive survives.

Expected: PM1 response correctness, CRC rejection, and unchanged \`M\`, \`P\`, \`R\` behavior.

- [ ] **Step 6: Commit firmware and flasher in SakuraBot's local Git repository**

```powershell
$sakuraRoot = "C:\\Users\\gagar\\.gemini\\antigravity\\scratch\\sakurabot"
if (-not (Test-Path (Join-Path $sakuraRoot ".git"))) {
    git -C $sakuraRoot init
    git -C $sakuraRoot config user.name "gagar"
    git -C $sakuraRoot config user.email "gagar@local"
}
git -C $sakuraRoot add -- firmware/ESP32S3_Corsair_Recoil/ESP32S3_Corsair_Recoil.ino sakurabot/arduino_flasher.py
git -C $sakuraRoot commit -m "feat: persist manager exports on ESP32"
```

### Task 5: Full verification and physical flashing

**Files:**
- Modify: \`docs/superpowers/plans/2026-08-02-esp32-state-persistence-implementation.md\` (check off completed steps only)

**Interfaces:**
- Consumes: built desktop executable, firmware, and an unambiguous connected ESP32-S3 port.
- Produces: commits in the local Peripheral Manager and SakuraBot repositories plus a flashed ESP32-S3 verified through save and restore.

- [ ] **Step 1: Run final desktop verification**

Run: \`cargo fmt --check; cargo test -- --nocapture; cargo build --release\`

Expected: formatting clean, tests pass, and release build completes.

- [ ] **Step 2: Inspect the exact connected ESP32-S3 port read-only**

Run: \`python -c "from serial.tools import list_ports; [print(p.device, p.vid, p.pid, p.description) for p in list_ports.comports()]"\`

Expected: one unambiguous ESP32-S3/CH343/CP2102/USB-JTAG port. Stop instead of choosing if more than one is plausible.

- [ ] **Step 3: Flash only the verified port**

Run: \`$espPort = (python -c \"from serial.tools import list_ports; p=[x.device for x in list_ports.comports() if x.vid in (0x1A86, 0x10C4, 0x303A)]; print(p[0] if len(p) == 1 else '')\"); if (-not $espPort) { throw 'Exactly one ESP32-S3 serial port must be connected.' }; arduino-cli upload -p $espPort --fqbn esp32:esp32:esp32s3:FlashSize=4M,PartitionScheme=noota_3g,USBMode=hwcdc C:\\Users\\gagar\\.gemini\\antigravity\\scratch\\sakurabot\\firmware\\ESP32S3_Corsair_Recoil\`

Expected: upload succeeds and the USB CDC interface reconnects.

- [ ] **Step 4: Verify the flashed controller and desktop save/restore**

Send \`Q\`, \`P\`, and \`R\`; use the desktop app to save a test state, change one safe local setting, restore from ESP, and confirm the exported value returns.

Expected: PM1 capability response, unchanged legacy responses, and successful end-to-end restore.

- [ ] **Step 5: Commit verified plan status**

```powershell
git add docs/superpowers/plans/2026-08-02-esp32-state-persistence-implementation.md
git commit -m "docs: record ESP persistence verification"
```
