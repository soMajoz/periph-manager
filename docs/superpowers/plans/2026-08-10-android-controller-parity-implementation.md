# Android Controller Parity Implementation Plan

**Goal:** Bring the Android controller app to the current desktop feature set while keeping ESP32-S3 as the only persistent source of truth and using the same opaque PM1 commands over USB or bonded BLE.

**Architecture:** `DeviceRepository` owns one transport-independent PM1 session and publishes only controller-confirmed snapshots. Rapid context/input/profile requests are coalesced and intermediate confirmations never repaint stale UI. Controller archives are decoded into an in-memory Android session for presets and method packs; every structural edit is written back transactionally to the chip. Android-specific connection preferences may remain local, but gameplay data may not.

**Constraints:** Physical HID remains higher priority than configuration traffic. Do not add OS keyboard hooks, Raw Input, Wi-Fi, named wire commands, or a second persistent gameplay authority. Delete superseded local preset code after migration.

### Task 1: Confirmed context and input selection

- Add a small transport-independent confirmed-selection state machine with unit tests.
- Coalesce rapid Rust/Apex and mouse/joystick selections to the final request.
- Accept UI state only after matching metadata/runtime confirmation from ESP32-S3.
- Suppress stale intermediate events and recover from missing confirmation by reading the authoritative runtime snapshot.
- Extend the in-memory BLE/PM1 contract with delayed and out-of-order confirmations.

### Task 2: Controller archive codec and session model

- Port DeviceArchive v1/v2 decoding, validation, path-safety checks, and deterministic encoding to Kotlin.
- Load the active controller archive during synchronization without replaying it over hot state.
- Model Rust state, Apex settings, presets, and encrypted method-pack files in memory.
- Reject malformed/mismatched archives before exposing or uploading them.

### Task 3: Controller-owned presets and method packs

- Replace the single SharedPreferences `Mobile preset` with the archive preset collection.
- Add list, create/update, apply, rename, and delete operations using the desktop preset schema.
- Add SAF import/export and list/delete operations for method packs while preserving the desktop encrypted vault format.
- Upload one newest archive revision after structural edits; never persist a duplicate gameplay copy on the phone.
- Delete `LocalStore` and all obsolete actions/UI paths.

### Task 4: Remaining Rust and firmware parity

- Add controller-backed profile rename/order and duplicate-bind validation.
- Make profile activation send the active profile plus its complete module state as one coalesced operation.
- Show the complete PMFW catalog and expose transfer progress/blocking state.
- Keep all hot changes immediate and background all archive/profile persistence.

### Task 5: Verification and cleanup

- Run Android clean unit tests, APK assembly, and lint; full Rust and native firmware tests; ESP-IDF build.
- Install on the bonded phone when ADB is reachable and exercise both USB and BLE against COM11 hardware.
- Verify Apex/Rust switching, physical bind capture, PC-plus-phone convergence, presets, method packs, interrupted transfers, and HID stress.
- Remove unused migration code and confirm the active Android/firmware tree contains no Wi-Fi transport.
- Commit each independently verified task directly to `master` as requested.
