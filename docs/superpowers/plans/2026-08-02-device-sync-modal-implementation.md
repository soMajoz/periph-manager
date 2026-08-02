# Device Synchronization Modal Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Keep the dashboard responsive while controller state synchronizes or SARA Lua imports, with centered blocking progress modals only for those long operations.

**Architecture:** The synchronization worker publishes a small thread-safe `SyncProgress` snapshot while it transfers the PM1 archive. The dashboard reads only that snapshot and a cached connection flag during rendering; it never waits on the serial mutex. A foreground egui modal disables dashboard controls while it shows phases, real byte progress, success, or error.

**Tech Stack:** Rust, eframe/egui 0.28, parking_lot, serialport, ESP32 PM1 transport.

## Global Constraints

- Keep ESP32 as the only persistent state source; do not reintroduce LocalAppData storage.
- Preserve the PM1 protocol and the existing transactional A/B archive behavior.
- Do not hold `SharedBus` while the UI queries connection state.
- A success view closes automatically; an error view requires an explicit close action.
- Automatic exports from ordinary configuration edits remain non-blocking and do not open a modal.

---

### Task 1: Progress state model

**Files:**
- Modify: `src/device_sync.rs`
- Test: `src/device_sync.rs`

**Interfaces:**
- Produces `SyncStage`, `SyncProgress`, `DeviceSyncController::progress()`, and `DeviceSyncController::blocks_interaction()`.
- `SyncProgress` contains `stage: SyncStage`, `completed_bytes: usize`, and `total_bytes: Option<usize>`.

- [x] **Step 1: Write the failing tests**

```rust
#[test]
fn progress_snapshot_reports_byte_fraction_after_a_transfer_begins() {
    let progress = SyncProgress::transfer(SyncStage::Saving, 180, 540);
    assert_eq!(progress.fraction(), Some(1.0 / 3.0));
}

#[test]
fn sync_stage_blocks_dashboard_until_success_delay_has_elapsed() {
    assert!(SyncStage::Saving.blocks_dashboard());
    assert!(!SyncStage::Idle.blocks_dashboard());
}
```

- [x] **Step 2: Run the targeted tests and verify RED**

Run: `cargo test device_sync::tests -- --nocapture`

Expected: compilation failure because `SyncProgress` and `SyncStage` do not exist.

- [x] **Step 3: Implement the minimal progress model**

```rust
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SyncStage { Idle, Checking, Restoring, Preparing, Saving, Restored, Saved, Error }

#[derive(Clone, Debug)]
pub struct SyncProgress { pub stage: SyncStage, pub completed_bytes: usize, pub total_bytes: Option<usize>, pub message: String }

impl SyncProgress {
    pub fn fraction(&self) -> Option<f32> { self.total_bytes.map(|total| self.completed_bytes as f32 / total.max(1) as f32) }
}
```

Store the snapshot in `Arc<parking_lot::Mutex<SyncProgress>>`. Update it before every controller phase and when the worker completes.

- [x] **Step 4: Run the targeted tests and verify GREEN**

Run: `cargo test device_sync::tests -- --nocapture`

Expected: all device-sync tests pass.

- [x] **Step 5: Commit**

```powershell
git add src/device_sync.rs
git commit -m "feat: report controller sync progress"
```

### Task 2: PM1 byte-progress callbacks

**Files:**
- Modify: `src/port_bus.rs`
- Modify: `src/device_sync.rs`
- Test: `src/port_bus.rs`

**Interfaces:**
- Produces `BusInterface::save_device_archive_with_progress` and `BusInterface::load_device_archive_with_progress`.
- Both accept `FnMut(usize, usize)` and call it with completed and total archive bytes.

- [x] **Step 1: Write the failing test**

```rust
#[test]
fn archive_progress_clamps_completed_bytes_to_the_announced_total() {
    assert_eq!(clamp_transfer_progress(600, 540), (540, 540));
}
```

- [x] **Step 2: Run the targeted tests and verify RED**

Run: `cargo test port_bus::tests -- --nocapture`

Expected: compilation failure because `clamp_transfer_progress` does not exist.

- [x] **Step 3: Implement callback-capable transport methods**

```rust
pub fn save_device_archive_with_progress<F: FnMut(usize, usize)>(&mut self, bytes: &[u8], mut progress: F) -> Result<DeviceCapabilities, String> {
    progress(0, bytes.len());
    // send W, each D chunk, E; invoke progress after each accepted chunk
}
```

Keep `save_device_archive` and `load_device_archive` as no-op callback wrappers. Use the progress variants in sync-worker branches to publish exact read/write byte counts.

- [x] **Step 4: Run the targeted tests and verify GREEN**

Run: `cargo test port_bus::tests device_sync::tests -- --nocapture`

Expected: all transport and synchronization tests pass.

- [x] **Step 5: Commit**

```powershell
git add src/port_bus.rs src/device_sync.rs
git commit -m "feat: expose PM1 transfer progress"
```

### Task 3: Responsive modal dashboard

**Files:**
- Modify: `src/main.rs`
- Test: `src/main.rs`

**Interfaces:**
- Consumes `DeviceSyncController::progress()` and `blocks_interaction()`.
- Adds `TelebotDashboard::connected` and `TelebotDashboard::render_device_sync_modal`.

- [x] **Step 1: Write the failing tests**

```rust
#[test]
fn modal_copy_uses_the_restore_phase_and_byte_count() {
    let progress = SyncProgress::transfer(SyncStage::Restoring, 180, 540);
    assert_eq!(sync_modal_title(&progress), "RESTORING CONTROLLER STATE");
    assert_eq!(sync_modal_detail(&progress), "180 B / 540 B");
}

#[test]
fn idle_progress_does_not_block_dashboard_interaction() {
    assert!(!SyncProgress::idle().blocks_interaction());
}
```

- [x] **Step 2: Run the targeted tests and verify RED**

Run: `cargo test profile_grid_tests -- --nocapture`

Expected: compilation failure because the modal-copy helpers do not exist.

- [x] **Step 3: Implement cached connection and foreground modal**

```rust
let dashboard_enabled = !self.device_sync.blocks_interaction();
ui.add_enabled_ui(dashboard_enabled, |ui| { /* dashboard */ });
self.render_device_sync_modal(ctx);
```

Set `self.connected` only after attach, detach, or a transport failure. Render a dimmed foreground area with `egui::ProgressBar` for known byte progress and an animated indeterminate value while checking/preparing. Make this modal active only for connect-triggered synchronization. Add the same worker/modal behavior to `LOAD SARA .LUA FILE`. Keep success visible for 900 ms and keep errors visible until `CLOSE` is clicked. Do not block automatic exports caused by ordinary configuration edits.

- [x] **Step 4: Run the targeted tests and verify GREEN**

Run: `cargo test -- --nocapture`

Expected: full suite passes.

- [x] **Step 5: Build and manually verify COM11**

Run: `cargo build --release`

Then open the dashboard, connect COM11, confirm the modal stays animated through restore/save and closes on success.

- [x] **Step 6: Commit**

```powershell
git add src/main.rs src/device_sync.rs src/port_bus.rs
git commit -m "feat: show controller sync modal"
```
